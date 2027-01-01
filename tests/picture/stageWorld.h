// What the tests of frame generation's stage (stageTests.cpp, stageCalibrationTests.cpp) run it in.
#pragma once
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/memory/order.h"
#include "picture/guideWorld.h"

#include <algorithm>
#include <string>
#include <utility>

namespace StageTests {
using namespace Picture;
using namespace Picture::FrameGen;
using PictureTests::FakeKfd;
using PictureTests::KeepLog;

constexpr Size   kOutput {3840, 2160};
constexpr Choice kFsr3 {Maker::Fsr3}, kFsr3Dynamic {Maker::Fsr3, true}, kRuntime {Maker::Mako, false, 0}, kProgram {Maker::Mako, false, 1};
constexpr int    kLooksASecond = 4;

inline double g_now = 0;

using Control::Because;
inline std::string Off(Because why) { return "off: " + Control::WhyText({why}); } // World::told
inline std::string Waits(Because why) { return "waits: " + Control::WhyText({why}); }

// The machine round the stage: what is free, whom it asks, and the presenter with one generator.
struct World {
	inline static World* the = nullptr;
	KeepLog      log;
	FakeKfd&     kfd = FakeKfd::Install();
	RoleImages   images;
	Stage::Facts facts;
	bool         control   = true;
	long         free      = 5000; // MiB without what the stage has taken
	double       stall     = 0;
	long         program   = -1; // MiB that MAKO FG's program takes; -1: what it is counted at
	int          memory_reads = 0, notices = 0;
	std::string  told; // the row of the menu that is not as asked
	Choice       chosen;
	Grant        made; // the presenter's generator
	bool         works = true, gpu_flips = true;
	int          starts = 0;
	void (*meanwhile)(World&) = nullptr; // what another thread does while the memory is read, once
	void (*while_made)(World&) = nullptr; // the same, while the guide buffer is made
	Stage        stage;

	explicit World(bool guard = true)
	    : stage({.facts = [] { return the->facts; }, .plan = Plan, .memory = [] { return the->Reads(); }, .before_guides = [] { return the->BeforeGuides(); },
	             .changed = [] { the->Told(); }, .own_thread = false},
	            images, guard) {
		the           = this;
		runtime_lines = 720;
		g_now += 1000;
		MonoSetSource([] { return g_now; });
	}
	~World() { MonoSetSource(nullptr); }

	inline static uint32_t runtime_lines = 720; // KYTY_MAKO_FG_GUIDE_LINES
	static Stage::Plan Plan(const Choice& c, Size output) {
		Stage::Plan p;
		if (c != kProgram) {
			p.guides = GuideAsk {.render = {3840, 2160}, .lines = c == kRuntime ? runtime_lines : 720, .sets = kSets, .planes = 2,
			                     .without_hud = c.maker != Maker::None ? output : Size {}};
		}
		p.generator = {.choice = c, .program = c == kProgram, .output = output, .without_hud = true};
		return p;
	}
	[[nodiscard]] static long NeedOf(const Choice& c) {
		const auto p = Plan(c, kOutput);
		auto       g = p.generator;
		if (p.guides) g.guides = LayOutGuides(*p.guides).plane;
		return static_cast<long>((GeneratorBytes(g) + kMiB - 1) / kMiB) + (p.guides ? kGuides : 0);
	}
	static constexpr long kGuides = 236; // as on the board: 235 and a bit

	[[nodiscard]] long Taken() const {
		if (made.choice == kProgram && program >= 0) return (kfd.created - kfd.freed) * kGuides + program;
		return (kfd.created - kfd.freed) * kGuides + (made.choice.maker != Maker::None ? NeedOf(made.choice) - (made.choice != kProgram ? kGuides : 0) : 0);
	}
	Memory::SystemMemory Reads() {
		memory_reads++;
		if (meanwhile != nullptr) std::exchange(meanwhile, nullptr)(*this);
		return {.available = std::max(0L, free - Taken()), .stall = stall, .gpu = 5000, .gpu_limit = 14336};
	}
	bool BeforeGuides() {
		if (while_made != nullptr) std::exchange(while_made, nullptr)(*this);
		return control;
	}
	void Told() {
		const auto  rows = Control::FrameGenShortfalls(stage.Now(), "FG", stage.Told());
		std::string now  = rows.failed ? Off(rows.failed->why.code) : rows.waits ? Waits(rows.waits->why.code) : "";
		if (now != told && !now.empty()) notices++; // (the store tells the player only what is new)
		told = std::move(now);
	}
	// A flip: the presenter does as it is allowed to, and the GPU passes it.
	void Flip() {
		const Grant g = stage.Allowed(chosen);
		if (made.choice.maker != Maker::None && made != g) {
			made = {};
			stage.LetGo();
		}
		if (g.choice.maker != Maker::None && made != g && stage.Hold(g)) {
			made = g;
			starts++;
		}
		if (made.choice.maker != Maker::None && works) stage.Worked();
		if (gpu_flips) stage.FlipPassed();
	}
	// A quarter of a second: 15 flips, frames with guides, and one look.
	void Look(int n = 1, int flips = 15) {
		for (int k = 0; k < n; k++) {
			for (int i = 0; i < flips; i++) Flip();
			(void)stage.GuidesFor(kOutput);
			g_now += 0.25;
			stage.Turn();
		}
	}
	void Choose(const Choice& c) {
		chosen = c;
		stage.Choose(c);
	}
	[[nodiscard]] bool Is(State s, Why w = Why::None) const { return stage.Now() == Machine {s, w}; }
	[[nodiscard]] bool HasNothing() const { return kfd.created == kfd.freed && made.choice.maker == Maker::None && !stage.Holds() && !stage.Runs(); }
};
} // namespace StageTests
