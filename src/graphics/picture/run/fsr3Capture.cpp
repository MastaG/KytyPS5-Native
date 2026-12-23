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

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/fsr3Description.h"
#include "graphics/picture/adapters/fsr3Memory.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/drsWatch.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/titleCheck.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"

namespace NativeUpscaler {

namespace {
using Picture::Gpu::At;

using Picture::Gpu::Read;
namespace RR = RenderResolution;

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
void CheckTitle() {
	const bool ours = Titles::IsProfiledTitle(g_title.Profile());
	if (ours) {
		g_choices.Load();
		if (const auto& at = g_switches.diagnostics.floats_at) Titles::ProbeFloats(*at);
	}
	g_title.RunsCode(ours ? Picture::Run::Title::Code::Profiled : Picture::Run::Title::Code::Other);
}

namespace {
// The controller has shown the best its mode allows: a row that is a share of it takes its level now. The level in use from here on.
int ModeBestFound(const Titles::ResolutionTable::Best& best) {
	const auto now   = g_choices.Now();
	const bool runs  = now.upscaler != UpscalerKind::Game && Upscale::IsUp(g_upscaler.Session().Now());
	auto       facts = g_choices.Facts();
	facts.best_level = best.level;
	const auto next  = Control::AtBestLevel(now, runs, facts);
	const int  level = next ? next->level : now.level;
	if (next) {
		g_choices.Change([&](Choices& c) {
			c.level  = next->level;
			c.preset = next->preset;
		});
		g_upscaler.BeginHistory();
	}
	const auto size = Titles::LevelSize(level);
	LogJson("{\"event\":\"render_resolution\",\"mode_best\":{\"height\":%u,\"index\":%d,\"level\":%d,\"steady\":%d},\"choice\":\"%s\","
	        "\"level\":%d,\"size\":[%u,%u],\"applied\":%d}",
	        best.lines, best.entry, best.level, best.steady ? 1 : 0, RR::Key(now.Row()).c_str(), level, size.w, size.h, next ? 1 : 0);
	return level;
}
} // namespace

// Game thread, once a frame of the title's own FSR 3, before it picks its render size.
void DrsHook() {
	static Titles::DrsDiagnostics diagnostics(g_switches.drs);
	const TitleProfile&           P = g_title.Profile();
	diagnostics.Before(P);
	if (const auto& at = P.render_sizes) {
		g_title.Table().Frame({.sizes = reinterpret_cast<volatile uint32_t*>(at->sizes),
		               .held  = reinterpret_cast<volatile int32_t*>(at->held),
		               .now   = reinterpret_cast<const volatile uint32_t*>(at->now),
		               .entry = reinterpret_cast<const volatile int32_t*>(at->entry)},
		              g_choices.Now().level, g_choices.LastOutput(), ModeBestFound);
	}
	diagnostics.After(P);
}

void CaptureHost(uint64_t pc, uint64_t host_frame, uint64_t packet) {
	if (!g_title.Profile().fsr3 || !g_title.Profile().fsr3->IsExecutorReturn(pc)) {
		return;
	}
	if (g_title.Running() == Picture::Run::Title::Code::NotChecked) {
		static std::once_flag once;
		std::call_once(once, CheckTitle);
	}
	if (!g_choices.Offered()) {
		return;
	}
	const auto& P = *g_title.Profile().fsr3;
	// The executor's frame (its RBP): the job and backend in its stack slots, the FSR3 dispatcher's frame above it.
	const auto frame = At<uint64_t>(host_frame), job = At<uint64_t>(frame + P.job_slot), pipeline = At<uint64_t>(job + 0xa0);
	if (At<uint32_t>(job) == 2 && At<uint32_t>(pipeline) == 17 && At<uint32_t>(pipeline + 4) == 0) {
		DrsHook(); // once per invocation: the prepare_inputs job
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
	std::lock_guard guard(g_mutex);
	if (pass == 0) {
		if (g_building.size() >= 32) {
			g_building.clear();
		}
		Snapshot s {};
		s.params = params;
		Picture::Fsr3Description::Bytes description;
		if (!Read(params, description.data(), description.size())) {
			return;
		}
		s.n = Picture::Fsr3Description::Numbers(description);
		for (unsigned i = 0; i < kSourceCount; i++) {
			auto& r   = s.res[i];
			r.handle  = At<uint64_t>(params + Picture::Fsr3Description::kImages[i]);
			r.present = r.handle != 0 && Read(r.handle, r.t.fields, 32);
		}
		g_building[params] = s;
	}
	auto it = g_building.find(params);
	if (it == g_building.end()) {
		return;
	}
	auto&              s          = it->second;
	constexpr unsigned kExpected[] = {0, 4, 5, 6}; // prepare_inputs, prepare_reactivity, luma_instability, accumulate
	if (s.stage >= 4 || pass != kExpected[s.stage]) {
		char why[96];
		std::snprintf(why, sizeof(why), "FSR3 pass %u where pass %u was expected (another FSR3 pass sequence)", pass,
		              s.stage < 4 ? kExpected[s.stage] : 99u);
		g_building.erase(it);
		g_title.Mismatched(why);
		return;
	}
	// Recheck the job's named bindings against the dispatch description's descriptors.
	const auto backend = At<uint64_t>(frame + P.backend_slot), table = At<uint64_t>(backend + 0x30);
	for (unsigned kind = 0; kind < 2; kind++) {
		const auto n = At<uint32_t>(job + (kind ? 0xa8 : 0xac));
		if (n > 64) {
			g_building.erase(it);
			g_title.Mismatched("binding count out of range");
			return;
		}
		for (unsigned b = 0; b < n; b++) {
			const auto record = job + (kind ? 0xcc : 0x23cc) + b * 0x8c;
			char       name[65] {};
			Name(record + 12, name);
			if (!g_upscaler.GameMemory().Located() && g_switches.game_fsr3.lend_memory && g_sequence >= 60 && g_sequence < 120) {
				const int ph = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				Gpu::Texture pt {};
				if (ph >= 0 && ph < 65536 && Read(table + static_cast<uint64_t>(ph) * 0x54, pt.fields, 32)) {
					g_fsr3_images.Bound(name, pt);
				}
			} else if (!g_upscaler.GameMemory().Located() && g_sequence >= 120 && !g_fsr3_images.Empty()) {
				g_upscaler.GameMemory().SetRanges(g_fsr3_images.Lendable());
			}
			// KYTY_NATIVE_UPSCALER_FSR3_RESOURCES=1: every resource the title's FSR3 jobs bind, once per job (where FSR3's
			// working memory lives in guest memory, and how large it is).
			const bool        log_resources = g_switches.diagnostics.fsr3_resources;
			static uint32_t   logged_passes = 0;
			if (log_resources && (logged_passes & (1u << (pass & 31u))) == 0 && g_sequence >= 120) {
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
					logged_passes |= 1u << (pass & 31u);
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
					g_building.erase(it);
					g_title.Mismatched(std::string("binding ") + name + " differs from the dispatch description");
					return;
				}
			}
		}
	}
	s.job_packets[s.stage] = packet;
	s.stage++;
	if (s.stage == 4) {
		g_choices.OutputIs(s.n.output);
		s.id     = ++g_sequence;
		s.packet = packet;
		s.shader = At<uint64_t>(shader + 16);
		g_title.Complete(s);
		if (g_pending.size() >= 32) g_pending.pop_front();
		g_pending.push_back(std::make_shared<Snapshot>(s));
		g_upscale_calls.fetch_add(1, std::memory_order_release);
		g_building.erase(it);
	}
}

} // namespace NativeUpscaler
