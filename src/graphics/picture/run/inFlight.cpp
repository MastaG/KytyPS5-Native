#include "graphics/picture/run/inFlight.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/session.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)

unsigned long long Ull(uint64_t v) {
	return v;
}

// For tools/verify_contract.py --log: decoded from the descriptors the named jobs were verified with.
void LogResources(const CapturedFrame& s) {
	std::string list;
	for (unsigned i = 0; i < kResCount; i++) {
		const auto& r = s.res[i];
		char        buf[320];
		std::snprintf(buf, sizeof(buf),
		              "%s{\"name\":\"%s\",\"present\":%s,\"gpu_va\":\"0x%llx\",\"size\":[%u,%u],\"format\":%u,\"tile\":%u,\"dcc\":%d,"
		              "\"write_compress\":%d,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}",
		              i ? "," : "", kNames[i], r.present ? "true" : "false", Ull(r.t.Base40()),
		              r.t.Width5() + 1u, r.t.Height5() + 1u, static_cast<unsigned>(r.t.Format()), static_cast<unsigned>(r.t.TileMode()),
		              r.t.MetaCompress() ? 1 : 0, r.t.WriteCompress() ? 1 : 0, r.t.fields[0], r.t.fields[1], r.t.fields[2],
		              r.t.fields[3], r.t.fields[4], r.t.fields[5], r.t.fields[6], r.t.fields[7]);
		list += buf;
	}
	LogJson("{\"event\":\"resources\",\"invocation\":%llu,\"resources\":[%s]}", Ull(s.id), list.c_str());
}
void LogGuides(const CapturedFrame& s, bool reached) {
	LogJson("{\"event\":\"framegen_boundary\",\"invocation\":%llu,\"reached\":%d,\"set\":%d,\"render\":[%u,%u],"
	        "\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"frame_ms\":%.4g,\"mv_scale\":[%.6g,%.6g],\"jitter\":[%.4g,%.4g]}",
	        Ull(s.id), reached ? 1 : 0, s.fg_set, s.dims[kDepth][0], s.dims[kDepth][1],
	        s.n.near_plane, s.n.far_plane, s.n.fov_y, s.n.frame_ms, s.n.motion_scale[0], s.n.motion_scale[1], s.n.jitter[0], s.n.jitter[1]);
}
} // namespace

InFlight::InFlight(const Title& title, const Choices& choices, Upscaler& upscaler, Guides& guides, const OwnPage& page, const Emulator& emulator,
                   std::function<Upscale::ImageUse()> images_use)
    : title_(title), choices_(choices), upscaler_(upscaler), guides_(guides), page_(page), images_use_(std::move(images_use)),
      worker_(upscaler.Session(), page.Page(),
              {.between_frames     = [this] { BetweenFrames(); },
               .way                = [this] { return WayOfFrame(); },
               .complete           = [this](Upscale::FrameNumbers& n) { Complete(n); },
               .inputs_done        = [this](const Upscale::OwedFrame& f, bool reached) { InputsDone(f, reached); },
               .served             = [this](const Upscale::OwedFrame& f, const Upscale::FrameAnswer& a) { Served(f, a); },
               .wake_held          = emulator.wake_held,
               .writer_fence       = Gpu::WriterFence,
               .graphics_waits_for = emulator.graphics_waits_for},
              upscaler.Pipelining(), title.Switches().helper.realtime), // (KYTY_HLX_RT: the helper's Vulkan route reads the same variable)
      dumps_(title.Switches().diagnostics, upscaler) {}

const CapturedFrame& InFlight::Captured(const Upscale::OwedFrame& f) {
	return *static_cast<const CapturedFrame*>(f.carried.get()); // (Owe has put it there: the one other place that knows what it is)
}
void InFlight::Owe(const std::shared_ptr<const CapturedFrame>& s) {
	auto f     = std::make_shared<Upscale::OwedFrame>();
	f->id      = s->id;
	f->numbers = s->n;
	if (s->gated) { // (only then has the start ended, whose thread writes what the images are; and only then does anybody ask for these sizes)
		const auto& out   = upscaler_.Images().region[kOutput];
		f->numbers.render = {s->dims[kColor][0], s->dims[kColor][1]};
		f->numbers.output = {std::min(s->dims[kOutput][0], out.w), std::min(s->dims[kOutput][1], out.h)}; // (the output resolution setting)
	}
	f->gated        = s->gated;
	f->compute_ring = s->compute_ring;
	f->pipelining   = s->stage != kPssrStage;
	f->late_reader  = s->stage == kPssrStage;
	f->carried      = s;
	worker_.Owe(std::move(f));
	worker_.Start();
}

void InFlight::BetweenFrames() {
	upscaler_.Session().StopWhenDrained(images_use_);
}
Upscale::Way InFlight::WayOfFrame() const {
	const auto mode = choices_.Mode();
	return mode == Control::Mode::Hlx                                                      ? Upscale::Way::Upscale
	       : mode == Control::Mode::Roundtrip || mode == Control::Mode::Passthrough ? Upscale::Way::Copy
	                                                                                : Upscale::Way::None;
}
void InFlight::Complete(Upscale::FrameNumbers& n) {
	if (upscaler_.TakeHistoryBegins()) n.reset = 1u; // (it stays with the frame, should that be sent a second time)
	// The Sharpening row's for this game; -1 (Game): what the title passes its own upscaler (a TAA title passes none).
	if (const int sharp = choices_.Now().sharpness; sharp >= 0) {
		n.sharpen   = sharp > 0 ? 1u : 0u;
		n.sharpness = static_cast<float>(sharp) / 10.0f;
	}
}

void InFlight::LogFrame(const CapturedFrame& s, uint8_t reset) const {
	LogJson("{\"event\":\"camera\",\"invocation\":%llu,\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"meters\":%.6g,\"sharpen\":%u,\"sharpness\":%.4g}",
	        Ull(s.id), s.n.near_plane, s.n.far_plane, s.n.fov_y, s.n.metres_per_unit, s.n.sharpen, s.n.sharpness);
	LogJson("{\"event\":\"boundary\",\"invocation\":%llu,\"mode\":\"%s\",\"render\":[%u,%u],\"output\":[%u,%u],\"jitter\":[%.6g,%.6g],"
	        "\"mv_scale\":[%.6g,%.6g],\"pre_exposure\":%.6g,\"reset\":%d,\"frame_ms\":%.4g}",
	        Ull(s.id), Control::Name(choices_.Mode()), s.n.render.w, s.n.render.h, s.n.output.w, s.n.output.h, s.n.jitter[0], s.n.jitter[1],
	        s.n.motion_scale[0], s.n.motion_scale[1], s.n.pre_exposure, reset, s.n.frame_ms);
}
void InFlight::InputsDone(const Upscale::OwedFrame& f, bool reached) {
	const CapturedFrame& s     = Captured(f);
	const bool           noted = s.id <= 4 || s.id % 600 == 0;
	if (s.fg_set >= 0) guides_.Complete(s.fg_set, reached);
	if (!s.gated) {
		if (noted) LogGuides(s, reached);
		return;
	}
	if (!reached) {
		if (s.stage == kPssrStage) upscaler_.BeginHistory(); // (a PSSR frame the helper never saw: its history restarts)
		return;
	}
	if (s.id <= 2) LogResources(s);
	dumps_.Some(s);
	if (noted) LogFrame(s, f.numbers.reset);
}

// From the GPU's two clock stamps, how long frames stood at their gates. The frame 8 back has long resumed.
void InFlight::MeasureStall(uint64_t now, float upscaler_ms) {
	if (!title_.Switches().diagnostics.stall || now <= 8) return;
	auto*          p    = reinterpret_cast<volatile uint64_t*>(page_.Page().Cpu() + Gpu::Get(Gpu::SetId::Stamps).at + ((now - 8) % Gpu::kSlots) * 16u);
	const uint64_t from = p[0], to = p[1];
	p[0] = 0;
	p[1] = 0;
	if (from == 0 || to <= from || to - from >= 100000000ull) return;
	const double ms = static_cast<double>(to - from) * 1e3 / 100e6; // 100 MHz GPU clock (BC-250)
	stall_.sum += ms;
	stall_.longest = std::max(stall_.longest, ms);
	if (++stall_.n < 300) return;
	LogJson("{\"event\":\"hlx_stall\",\"invocation\":%llu,\"stall_ms_mean\":%.3f,\"stall_ms_max\":%.3f,\"hlx_gpu_ms_last\":%.3f}",
	        Ull(now), stall_.sum / stall_.n, stall_.longest, static_cast<double>(upscaler_ms));
	stall_ = {};
}
void InFlight::Served(const Upscale::OwedFrame& f, const Upscale::FrameAnswer& a) {
	const CapturedFrame& s = Captured(f);
	if (a.end == Upscale::FrameEnd::Ok) {
		upscaler_.Served(s, a.gpu_ms);
	} else if (s.stage == kPssrStage) {
		std::fprintf(stderr, "[native PSSR] helper failed for boundary %llu (packet %llu): spatial output\n", Ull(s.id), Ull(s.source_id));
	}
	MeasureStall(s.id, a.gpu_ms);
}

} // namespace Picture::Run
