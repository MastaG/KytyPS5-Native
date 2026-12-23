// What the ledger's hooks do in the translator for a made-up frame of a large game: how often they go as far as the ledger, which is
// checked, and how much longer the translation takes with them, which is printed. Part of frame_ledger_hooks_tests.
#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/nativePm4.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace Libs::Graphics::NativeGpu;

namespace {
void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "FrameLedgerCostTests: failed: %s\n", what);
		std::exit(1);
	}
}
constexpr uint64_t kDisplay = 0x50000000, kDisplayBytes = 32u << 20u, kTaa = 0x1234500; // (the shader the test's upscaler takes for its TAA)
constexpr uint32_t kPasses = 300, kDraws = 14, kDispatches = 4, kWrites = 1, kHudDraws = 120;

uint32_t Pkt(uint32_t op, uint32_t body, bool compute = false) { return (3u << 30u) | ((body - 1u) << 16u) | (op << 8u) | (compute ? 2u : 0u); }
struct Frame {
	std::vector<uint32_t> w;
	void Put(std::initializer_list<uint32_t> v) { w.insert(w.end(), v); }
	void Target(uint64_t base) { // CB_COLOR0_BASE, its extension, INFO with a format
		Put({Pkt(0x69, 2), 0x318, static_cast<uint32_t>(base >> 8u)});
		Put({Pkt(0x69, 2), 0x390, static_cast<uint32_t>(base >> 40u)});
		Put({Pkt(0x69, 2), 0x31C, 9u << 2u});
	}
	void Mask(uint32_t mask) { Put({Pkt(0x69, 2), 0x08E, mask}); }
	void Draw() {
		Put({Pkt(0x76, 3), 0x00C, 1, 2});  // user data
		Put({Pkt(0x69, 2), 0x203, 7});     // and a context register that is no target's
		Put({Pkt(0x2D, 2), 6, 2});         // DRAW_INDEX_AUTO
	}
	void Dispatch(uint64_t shader) {
		Put({Pkt(0x76, 3, true), 0x20C, static_cast<uint32_t>(shader >> 8u), static_cast<uint32_t>(shader >> 40u)});
		Put({Pkt(0x15, 4, true), 8, 8, 1, 0x41});
	}
	void Write(uint64_t to) { Put({Pkt(0x37, 4), 5u << 8u, static_cast<uint32_t>(to), static_cast<uint32_t>(to >> 32u), 1}); }
	void Flip(uint32_t ctx) { Put({Pkt(0x49, 7), 0x28u | (5u << 8u), 2u << 24u, 0x70000000, 0, 0, 0, ctx}); }
};
Frame Game(uint32_t ctx) {
	Frame f;
	for (uint32_t p = 0; p < kPasses; p++) {
		f.Target(0x80000000ull + 0x1000000ull * (p % 40));
		for (uint32_t i = 0; i < kDraws; i++) f.Mask(i % 2 != 0 ? 0xfu : 0x7u), f.Draw();
		for (uint32_t i = 0; i < kDispatches; i++) f.Dispatch(0x2000000ull + 0x1000ull * ((p * 7 + i) % 200));
		for (uint32_t i = 0; i < kWrites; i++) f.Write(0x60000000ull + 64ull * p);
		if (p == kPasses / 2) f.Dispatch(kTaa);
	}
	f.Target(kDisplay + 0x10000 * 0);
	for (uint32_t i = 0; i < kHudDraws; i++) f.Mask(i % 2 != 0 ? 0xfu : 0x7u), f.Draw();
	f.Flip(ctx);
	return f;
}
struct Oracle: LabelOracle {
	bool GpuWritable(uint64_t) override { return true; }
	Plan PlanWait(const WaitCond&) override { return Plan::Split; }
};
} // namespace

void LedgerCostTests() {
	if (!Picture::LedgerOn() || Picture::LedgerStampOn()) return;
	auto& ledger = Picture::TheFlipLedger();
	ledger.AddSurface(kDisplay, kDisplayBytes), ledger.AddSurface(kDisplay + 2 * kDisplayBytes, kDisplayBytes);
	Pm4Translator t;
	Oracle        o;
	t.SetNativeLabels(&o, 0x400000fff410ull);
	t.SetFenceAddress(0x2000001000ull);
	std::vector<double> without, more; // microseconds; of pairs side by side, so that other work on the host weighs on both alike
	using Clock    = std::chrono::steady_clock;
	constexpr uint64_t kFirst = 5000; // requests
	constexpr int      kRounds = 400;
	std::array<uint64_t, static_cast<size_t>(Picture::LedgerCall::Count)> before {};
	for (size_t i = 0; i < before.size(); i++) before[i] = Picture::LedgerCalls(static_cast<Picture::LedgerCall>(i));
	for (int round = 0; round < kRounds; round++) {
		const uint64_t request = kFirst + static_cast<uint64_t>(round);
		const uint32_t ctx     = 0x08000000u | static_cast<uint32_t>(request & 0xffu);
		const Frame    f       = Game(ctx);
		ledger.Reserve(ctx, request, kDisplay);
		double took[2] = {};
		for (const bool with: {round % 2 != 0, round % 2 == 0}) {
			t.SetSource({SourcePiece {0, static_cast<uint32_t>(f.w.size()), 0x10000}});
			const auto from = Clock::now();
			if (with) {
				Picture::LedgerPart part(true);
				Check(t.Translate(f.w).ok, "translated");
				part.Accept();
			} else {
				Check(t.Translate(f.w).ok, "translated");
			}
			took[with ? 1 : 0] = std::chrono::duration<double, std::micro>(Clock::now() - from).count();
		}
		without.push_back(took[0]), more.push_back(took[1] - took[0]);
		Picture::t_ledger_passed = true;
		Picture::LedgerTake(ctx, request);
		const auto answer = Picture::LedgerCompare(request, kDisplay, 0);
		Check(std::get_if<Picture::FrameId>(&answer.shown.frame) != nullptr && !answer.shown.again, "each flip shows a frame of its own");
	}
	const auto calls = [&](Picture::LedgerCall c) { return (Picture::LedgerCalls(c) - before[static_cast<size_t>(c)]) / kRounds; };
	using enum Picture::LedgerCall;
	// 4,200 draws elsewhere, 300 other targets and 1,201 dispatches do not go there; a picture is noted once.
	Check(calls(Look) == 0, "no target elsewhere");
	Check(calls(Draw) == 1, "one note for all draws into the picture");
	Check(calls(Dispatch) == 1, "the TAA pass alone");
	Check(calls(Pass) == kPasses * kDispatches + 1, "each dispatch is kept");
	Check(calls(Write) == 0 && calls(Scan) == 0 && calls(Other) == 2, "nothing else but the flip and the part's end");
	const auto middle = [](std::vector<double>& v) {
		std::sort(v.begin(), v.end());
		return v[v.size() / 2];
	};
	std::printf("ledger, a made-up frame of %u draws, %u dispatches, %u targets: translation %.1f us without it, %.1f us more with it\n",
	            kPasses * kDraws + kHudDraws, kPasses * kDispatches + 1, kPasses + 1, middle(without), middle(more));
	{ // The native path: a frame's dispatches kept and placed, and one look back over all of them, which only a flip without a seen writer makes.
		constexpr uint32_t  kBuffers = 46, kEach = 50, kSpans = 2;
		uint32_t            ud[16] {};
		std::vector<double> kept, looked;
		ledger.ReadsPassesWith({.read = [](uint64_t, void* dst, size_t n) { return std::memset(dst, 0, n), n; }, .stores = [](uint64_t, Picture::ShaderStores* out) {
			                        out->images = 1, out->through = {{.ud = 12, .depth = 1, .off = {288, 0}}};
			                        return true;
		                        }});
		const auto us = [](Clock::time_point from) { return std::chrono::duration<double, std::micro>(Clock::now() - from).count(); };
		for (int round = 0; round < kRounds; round++) {
			const uint64_t request = kFirst + 5000 + static_cast<uint64_t>(round);
			const uint32_t ctx     = 0x08000000u | static_cast<uint32_t>(request & 0xffu);
			ledger.Reserve(ctx, request, kDisplay);
			const auto from = Clock::now();
			for (uint32_t b = 0; b < kBuffers; b++) {
				Picture::LedgerPart part(true);
				ledger.ScanBegins();
				for (uint32_t i = 0; i < kEach; i++) {
					ud[12] = 0x100000 + 0x1000 * i;
					Picture::LedgerRecord(Pass)->ScanPass(0x1000 + 0x10 * i, 0, 0x4000 + 0x100 * (i % 30), ud);
				}
				ledger.RunsAsWritten();
				if (b == 0) Picture::LedgerRecord(Dispatch)->Call(true);
				for (uint32_t s = 0; s < kSpans; s++) Picture::LedgerRecord(Scan)->Span(0x1000 + 0x10 * kEach / kSpans * s, 0x10 * kEach / kSpans);
				part.Accept();
			}
			kept.push_back(us(from));
			Picture::LedgerPart part(true);
			const auto          flip = Clock::now();
			Picture::LedgerRecord(Other)->Flip(ctx);
			looked.push_back(us(flip));
			part.Accept();
		}
		ledger.ReadsPassesWith({});
		std::printf("ledger, %u dispatches of a scanned frame: %.1f us to keep them, %.1f us to look back over the last %u of them\n", kBuffers * kEach, middle(kept),
		            middle(looked), std::min(kBuffers * kEach, Picture::PassTrail::kBack));
	}
}
