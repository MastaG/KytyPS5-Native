// A game's own FSR 3: its four jobs, read from guest memory by the game's thread that submits them.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/fsr3Description.h"
#include "graphics/picture/adapters/fsr3Memory.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/drsWatch.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/titleCheck.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)
using Gpu::At;
using Gpu::Read;

void Name(uint64_t va, char (&out)[65]) {
	uint16_t s[64] {};
	Read(va, s, sizeof(s));
	for (unsigned i = 0; i < 64; i++) {
		out[i] = s[i] != 0 && s[i] < 128 ? static_cast<char>(s[i]) : 0;
	}
	out[64] = 0;
}
} // namespace

// On the game thread, at a dispatch from the profile's verified return address (CaptureHost).
void Frames::CheckCode() {
	const bool ours = Titles::IsProfiledTitle(title_.Profile());
	if (ours) {
		choices_.Load();
		if (const auto& at = title_.Switches().diagnostics.floats_at) Titles::ProbeFloats(*at);
	}
	title_.RunsCode(ours ? Title::Code::Profiled : Title::Code::Other);
}

// The controller has shown the best its mode allows: a row that is a share of it takes its level now. The level in use from here on.
int Frames::BestSizeFound(const Titles::ResolutionTable::Best& best) {
	const auto now   = choices_.Now();
	const bool runs  = now.upscaler != Control::UpscalerKind::Game && Upscale::IsUp(upscaler_.Session().Now());
	auto       facts = choices_.Facts();
	facts.best_level = best.level;
	const auto next  = Control::AtBestLevel(now, runs, facts);
	const int  level = next ? next->level : now.level;
	if (next) {
		choices_.Change([&](Control::Choices& c) {
			c.level  = next->level;
			c.preset = next->preset;
		});
		upscaler_.BeginHistory();
	}
	const auto size = Titles::LevelSize(level);
	LogJson("{\"event\":\"render_resolution\",\"mode_best\":{\"height\":%u,\"index\":%d,\"level\":%d,\"steady\":%d},\"choice\":\"%s\","
	        "\"level\":%d,\"size\":[%u,%u],\"applied\":%d}",
	        best.lines, best.entry, best.level, best.steady ? 1 : 0, RenderResolution::Key(now.Row()).c_str(), level, size.w, size.h, next ? 1 : 0);
	return level;
}

// Game thread, once a frame of the title's own FSR 3, before it picks its render size.
void Frames::FollowGameSize() {
	const auto& title = title_.Profile();
	drs_.Before(title);
	if (const auto& at = title.render_sizes) {
		title_.Table().Frame({.sizes = reinterpret_cast<volatile uint32_t*>(at->sizes),
		                      .held  = reinterpret_cast<volatile int32_t*>(at->held),
		                      .now   = reinterpret_cast<const volatile uint32_t*>(at->now),
		                      .entry = reinterpret_cast<const volatile int32_t*>(at->entry)},
		                     choices_.Now().level, choices_.LastOutput(), [this](const auto& best) { return BestSizeFound(best); });
	}
	drs_.After(title);
}

void Frames::CaptureHost(uint64_t pc, uint64_t host_frame, uint64_t packet) {
	if (!title_.Profile().fsr3 || !title_.Profile().fsr3->IsExecutorReturn(pc)) {
		return;
	}
	if (title_.Running() == Title::Code::NotChecked) {
		std::call_once(code_checked_, [this] { CheckCode(); });
	}
	if (!choices_.Offered()) {
		return;
	}
	const auto& P = *title_.Profile().fsr3;
	// The executor's frame (its RBP): the job and backend in its stack slots, the FSR3 dispatcher's frame above it.
	const auto frame = At<uint64_t>(host_frame), job = At<uint64_t>(frame + P.job_slot), pipeline = At<uint64_t>(job + 0xa0);
	if (At<uint32_t>(job) == 2 && At<uint32_t>(pipeline) == 17 && At<uint32_t>(pipeline + 4) == 0) {
		FollowGameSize(); // once per invocation: the prepare_inputs job
	}
	if (At<uint32_t>(job) != 2 || At<uint32_t>(pipeline) != 17 || !P.IsDispatcherReturn(At<uint64_t>(frame + 8))) {
		return;
	}
	const auto cache = At<uint64_t>(pipeline + 8), shader = At<uint64_t>(cache + 8);
	if (shader < P.header_first || shader > P.header_last || At<uint32_t>(shader) != P.header_magic) {
		return;
	}
	const auto      params = At<uint64_t>(At<uint64_t>(frame) + P.description_slot);
	const auto      pass   = At<uint32_t>(pipeline + 4);
	std::lock_guard guard(mutex_);
	if (pass == 0) {
		if (building_.size() >= 32) {
			building_.clear();
		}
		Frame s;
		s.params = params;
		Fsr3Description::Bytes description;
		if (!Read(params, description.data(), description.size())) {
			return;
		}
		s.n = Fsr3Description::Numbers(description);
		for (unsigned i = 0; i < kSourceCount; i++) {
			auto& r   = s.res[i];
			r.handle  = At<uint64_t>(params + Fsr3Description::kImages[i]);
			r.present = r.handle != 0 && Read(r.handle, r.t.fields, 32);
		}
		building_[params] = s;
	}
	auto it = building_.find(params);
	if (it == building_.end()) {
		return;
	}
	auto&              s          = it->second;
	constexpr unsigned kExpected[] = {0, 4, 5, 6}; // prepare_inputs, prepare_reactivity, luma_instability, accumulate
	if (s.stage >= 4 || pass != kExpected[s.stage]) {
		char why[96];
		std::snprintf(why, sizeof(why), "FSR3 pass %u where pass %u was expected (another FSR3 pass sequence)", pass,
		              s.stage < 4 ? kExpected[s.stage] : 99u);
		building_.erase(it);
		title_.Mismatched(why);
		return;
	}
	// Recheck the job's named bindings against the dispatch description's descriptors.
	const auto backend = At<uint64_t>(frame + P.backend_slot), table = At<uint64_t>(backend + 0x30);
	for (unsigned kind = 0; kind < 2; kind++) {
		const auto n = At<uint32_t>(job + (kind ? 0xa8 : 0xac));
		if (n > 64) {
			building_.erase(it);
			title_.Mismatched("binding count out of range");
			return;
		}
		for (unsigned b = 0; b < n; b++) {
			const auto record = job + (kind ? 0xcc : 0x23cc) + b * 0x8c;
			char       name[65] {};
			Name(record + 12, name);
			if (!upscaler_.GameMemory().Located() && title_.Switches().game_fsr3.lend_memory && sequence_ >= 60 && sequence_ < 120) {
				const int ph = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				Gpu::Texture pt {};
				if (ph >= 0 && ph < 65536 && Read(table + static_cast<uint64_t>(ph) * 0x54, pt.fields, 32)) {
					fsr3_images_.Bound(name, pt);
				}
			} else if (!upscaler_.GameMemory().Located() && sequence_ >= 120 && !fsr3_images_.Empty()) {
				upscaler_.GameMemory().SetRanges(fsr3_images_.Lendable());
			}
			// KYTY_NATIVE_UPSCALER_FSR3_RESOURCES=1: every resource the title's FSR3 jobs bind, once per job (where FSR3's
			// working memory lives in guest memory, and how large it is).
			const bool        log_resources = title_.Switches().diagnostics.fsr3_resources;
			if (log_resources && (logged_jobs_ & (1u << (pass & 31u))) == 0 && sequence_ >= 120) {
				const int h = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				uint32_t  w8[8] {};
				uint8_t   raw[0x54] {};
				if (h >= 0 && h < 65536 && Read(table + static_cast<uint64_t>(h) * 0x54, raw, sizeof(raw))) {
					std::memcpy(w8, raw, 32);
					Gpu::Texture t {};
					std::memcpy(t.fields, w8, 32);
					std::string tail;
					for (unsigned i = 32; i < 0x54; i += 4) {
						uint32_t x;
						std::memcpy(&x, raw + i, 4);
						char hex[16];
						std::snprintf(hex, sizeof(hex), "%s%u", i == 32 ? "" : ",", x);
						tail += hex;
					}
					LogJson("{\"event\":\"fsr3_resource\",\"pass\":%u,\"kind\":\"%s\",\"name\":\"%s\",\"handle\":%d,\"base\":\"0x%llx\","
					        "\"size\":[%u,%u],\"format\":%u,\"tile\":%u,\"type\":%u,\"last_level\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u],\"rest\":[%s]}",
					        pass, kind ? "uav" : "srv", name, h, static_cast<unsigned long long>(t.Base40()), t.Width5() + 1u, t.Height5() + 1u,
					        static_cast<unsigned>(t.Format()), static_cast<unsigned>(t.TileMode()), (w8[3] >> 28u) & 0xfu, (w8[3] >> 16u) & 0xfu,
					        w8[0], w8[1], w8[2], w8[3], w8[4], w8[5], w8[6], w8[7], tail.c_str());
				}
				if (b + 1 == n && kind == 1) {
					logged_jobs_ |= 1u << (pass & 31u);
				}
			}
			if (pass == 0 && kind == 1) {
				for (unsigned i: {kDilatedMotion, kDilatedDepth}) {
					const int h = At<int32_t>(job + 0x9408 + b * 8);
					if (std::strcmp(name, kNames[i]) == 0 && h >= 0 && h < 65536 &&
					    Read(table + static_cast<uint64_t>(h) * 0x54, s.res[i].t.fields, 32)) {
						s.res[i].present = true;
						s.res[i].handle  = static_cast<uint64_t>(h);
					}
				}
			}
			for (unsigned i = 0; i < kSourceCount; i++) {
				if (!s.res[i].present || std::strcmp(name, kNames[i]) != 0) {
					continue;
				}
				const int h = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				uint32_t  words[8] {};
				if (h < 0 || h >= 65536 || !Read(table + static_cast<uint64_t>(h) * 0x54, words, 32) ||
				    std::memcmp(words, s.res[i].t.fields, 32) != 0) {
					building_.erase(it);
					title_.Mismatched(std::string("binding ") + name + " differs from the dispatch description");
					return;
				}
			}
		}
	}
	s.job_packets[s.stage] = packet;
	s.stage++;
	if (s.stage == 4) {
		choices_.OutputIs(s.n.output);
		s.id     = ++sequence_;
		s.packet = packet;
		s.shader = At<uint64_t>(shader + 16);
		title_.Complete(s);
		if (pending_.size() >= 32) pending_.pop_front();
		pending_.push_back(std::make_shared<Frame>(s));
		calls_.fetch_add(1, std::memory_order_release);
		building_.erase(it);
	}
}

} // namespace Picture::Run
