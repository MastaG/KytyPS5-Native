// The upscaler's work on made-up frames, word for word: the commands it inserts, the tables it writes, what it decides and what it
// asks for, on every route (PSSR, a game's FSR 3, its TAA in place, on a final composite and as a draw, the picture without UI, the
// test modes). A change of the source that is not meant to change behaviour reproduces tests/picture-golden/<case>.txt; one that is
// meant to rewrites them, and the difference of those files is what it changed.
//   picture_golden_tests             runs every case and compares
//   picture_golden_tests <case>...   only these
//   picture_golden_tests --write     writes the files instead of comparing (with cases: only theirs)
//   picture_golden_tests --list      the cases and what each is about
// Settings and the title's profile are read once a process, so each case runs in a process of its own with an environment of its own.
#include "PictureGoldenHarness.h"

#include <optional>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <system_error>

#include <nlohmann/json.hpp>

#include <signal.h>
#include <sys/wait.h>

#include "graphics/guest_gpu/pssr.h"
#include "graphics/picture/adapters/guideCopy.h"
#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/optionValues.h"
#include "loader/pssrUnlockFile.h"

namespace {
using namespace Golden;
using NU::UpscalerKind;

constexpr uint32_t kR8 = 1, kR16f = 13, kR32f = 22, kRg16f = 29, kR11g11b10f = 36, kRgb10a2 = 50, kRg32f = 64, kRgba16f = 71, kRgba32f = 77;
constexpr uint32_t kDepthTile = 24;
constexpr uint64_t kShaders = 0x2100000000ull, kPackets = 0x2200000000ull; // never read: hashes are known, packets are names
constexpr uint64_t kColorVa = 0x200000000ull, kDepthVa = 0x300000000ull, kMotionVa = 0x400000000ull, kOutputVa = 0x500000000ull,
                   kReactiveVa = 0x600000000ull, kCompositionVa = 0x610000000ull, kExposureVa = 0x620000000ull, kHistoryVa = 0x700000000ull,
                   kDilatedMotionVa = 0x710000000ull, kDilatedDepthVa = 0x720000000ull, kSceneVa = 0x730000000ull, kUiVa = 0x740000000ull,
                   kDisplayVa = 0x750000000ull;

uint64_t Packet(uint64_t frame, unsigned job = 0) { return kPackets + frame * 0x1000u + job * 0x40u; }
uint64_t Shader(unsigned n, uint64_t hash) {
	const uint64_t at = kShaders + n * 0x100u;
	g_shader_hash[at] = hash;
	return at;
}
std::string FrameName(uint64_t n, const char* what) { return "frame " + std::to_string(n) + ": " + what; }

// The sample offsets of a frame, in render pixels (exact in binary).
constexpr float kJitter[4][2] = {{0.25f, -0.125f}, {-0.375f, 0.25f}, {0.125f, 0.375f}, {-0.25f, -0.375f}};

// The frames until the route counts as checked. The last one may ask for the start and is left to the caller.
template <class F>
uint64_t WarmUp(F frame) {
	uint64_t n = 1;
	Unrecorded([&] {
		for (; n < 60; n++) {
			if (frame(n)) Die("frame %llu was taken before the check has passed", static_cast<unsigned long long>(n));
			NextFrame();
		}
	});
	if (Inside::Verified()) Die("the check has passed before frame 60");
	return n;
}
// What the frame that passed the check has asked for.
void Starts() {
	if (Inside::GuidesState() == 1) GuidesStart();
	if (Inside::HelperState() == 1) HelperStarts();
}

void Choose(const char* what, UpscalerKind upscaler, int output_h = 0) {
	Step(std::string("the player chooses: ") + what, [&] {
		NU::ApplySettings({.upscaler = upscaler, .output_h = output_h});
	});
}

void MenuLooks() { // what the player is told, on the menu's page and as notices
	Step("the menu looks", [] {
		NU::FallbackTick();
		Line("  the menu's line: %s", NU::Status().c_str());
		for (const auto& f: Picture::Control::RunningFallbacks().All()) {
			Line("  %s: %s, runs %s: %s", f.row.c_str(), f.asked.c_str(), f.running.empty() ? StateKey(f.state) : f.running.c_str(), f.why.c_str());
		}
	});
	Advance(1000);
}

// ---- A game's own FSR 3: its four jobs, as its executor hands them over ----
struct Fsr3Game {
	uint32_t render_w = 2560, render_h = 1440;
	Texture  images[9]; // (in the order of kNames)
	std::vector<uint32_t> passes {0, 4, 5, 6};
	unsigned              differs  = 9;    // the image that is bound with another descriptor than the description's; 9: none
	bool                  readable = true; // the description

	static constexpr const char* kNames[9]   = {"r_input_color_jittered", "r_input_depth", "r_input_motion_vectors", "r_input_exposure", "r_reactive_mask",
	                                            "r_transparency_and_composition_mask", "rw_upscaled_output", "rw_dilated_motion_vectors", "rw_dilated_depth"};
	static constexpr uint32_t    kHandles[7] = {8, 0xb8, 0x168, 0x218, 0x2c8, 0x378, 0x638}; // of the images, in the description

	Fsr3Game() {
		const auto& p = Inside::Profile();
		MapFixed(p.base, 0x5500000);
		for (const auto& c: p.fingerprint) std::memcpy(reinterpret_cast<void*>(c.va), &c.value, c.bytes);
		for (uint32_t l = 0; l < 16; l++) {
			Poke<uint32_t>(p.render_sizes->sizes + l * 8u, 3840 - 128 * l);
			Poke<uint32_t>(p.render_sizes->sizes + l * 8u + 4u, 2160 - 72 * l);
		}
		Poke<int32_t>(p.render_sizes->held, -1);
		Inputs(3840, 2160);
		images[3] = Tex(1, 1, kRg32f, kExposureVa, 1);
		images[6] = Tex(3840, 2160, kRgba16f, kOutputVa);
		images[7] = Tex(3840, 2160, kRg16f, kDilatedMotionVa);
		images[8] = Tex(3840, 2160, kR32f, kDilatedDepthVa);

		host                      = Block(0x100);
		const uint64_t frame      = Block(0x1000) + 0x800;
		const uint64_t dispatcher = Block(0xa000) + 0x9c00;
		const uint64_t backend    = Block(0x100);
		job                       = Block(0xa000);
		pipeline                  = Block(0x100);
		params                    = Block(0x800);
		table                     = Block(0x1000);
		code                      = Shader(1, 0x1111111111111111ull);
		Poke(host, frame);
		Poke(frame, dispatcher);
		Poke(frame + 8, p.fsr3->dispatcher_return);
		Poke(frame + p.fsr3->job_slot, job);
		Poke(frame + p.fsr3->backend_slot, backend);
		Poke(backend + 0x30, table);
		description = dispatcher + p.fsr3->description_slot;
		Poke<uint32_t>(job, 2);
		Poke(job + 0xa0, pipeline);
		Poke<uint32_t>(pipeline, 17);
		Poke(pipeline + 8, pipeline + 0x40);
		Poke(pipeline + 0x48, p.fsr3->header_first);
		Poke(p.fsr3->header_first + 16, code);
		for (const uint32_t at: kHandles) Poke(params + at, Block(0x100));
	}
	void Inputs(uint32_t w, uint32_t h) {
		images[0] = Tex(w, h, kRgba16f, kColorVa);
		images[1] = Tex(w, h, kR32f, kDepthVa, kDepthTile);
		images[2] = Tex(w, h, kRg16f, kMotionVa);
		images[4] = Tex(w, h, kR8, kReactiveVa);
		images[5] = Tex(w, h, kR8, kCompositionVa);
	}
	template <class T>
	void Set(unsigned at, T v) {
		Poke(params + at, v);
	}
	void Bind(bool written, unsigned at, unsigned image) {
		const uint64_t record = job + (written ? 0xcc : 0x23cc) + at * 0x8cu;
		for (unsigned i = 0; i < 64; i++) {
			Poke<uint16_t>(record + 12 + i * 2u, i < std::strlen(kNames[image]) ? static_cast<uint16_t>(kNames[image][i]) : uint16_t {0});
		}
		Poke<int32_t>(job + (written ? 0x9408 + at * 8u : 0x8f04 + at * 4u), static_cast<int32_t>(image + 1));
	}
	// The game records frame `n`.
	void Record(uint64_t n) {
		const auto& p = Inside::Profile();
		for (unsigned i = 0; i < 9; i++) {
			if (i < 7) Poke(Peek<uint64_t>(params + kHandles[i]), images[i]);
			Poke(table + (i + 1) * 0x54u, i == differs ? Tex(1920, 1080, kRgba16f, kUiVa) : images[i]);
		}
		Poke(description, readable ? params : uint64_t {0x1000}); // (nothing is mapped there)
		Poke(p.render_sizes->now, render_w);
		Poke(p.render_sizes->now + 4, render_h);
		Set(0x6e8, kJitter[n % 4][0]);
		Set(0x6ec, kJitter[n % 4][1]);
		Set(0x6f0, -static_cast<float>(render_w));
		Set(0x6f4, -static_cast<float>(render_h));
		Set(0x6f8, render_w);
		Set(0x6fc, render_h);
		Set(0x700, images[6].Width5() + 1u);
		Set(0x704, images[6].Height5() + 1u);
		Set<uint8_t>(0x708, 1);
		Set(0x70c, 0.5f);
		Set(0x710, 15.625f);
		Set(0x714, 1.5f);
		Set<uint8_t>(0x718, 0);
		Set(0x71c, 1000.0f);
		Set(0x720, 0.125f);
		Set(0x724, 1.0f);
		Set(0x728, 1.0f);
		for (unsigned j = 0; j < passes.size(); j++) {
			const uint32_t bound = j == 0 || j == 3 ? 2 : 0; // images read, images written
			Poke(pipeline + 4, passes[j]);
			Poke(job + 0xa8, bound);
			Poke(job + 0xac, bound);
			Bind(false, 0, j == 0 ? 1 : 0);
			Bind(false, 1, 2);
			Bind(true, 0, j == 0 ? 7 : 6);
			Bind(true, 1, 8);
			NU::CaptureHost(p.fsr3->executor_returns[0], host, Packet(n, j));
		}
	}
	bool Skips(uint64_t n, unsigned j) { return Answer(("drops job " + std::to_string(j)).c_str(), NU::SkipFsr3Dispatch(Packet(n, j))); }
	bool LastJob(uint64_t n, bool compute_ring = false) {
		if (!compute_ring) Skips(n, 3);
		NU::Boundary b;
		const bool   taken = Answer("inserts work at the last job", NU::TakeBoundary(Packet(n, 3), code, compute_ring, &b));
		if (taken) Show(b);
		return taken;
	}
	// The recorded commands are translated.
	bool Translate(uint64_t n, bool compute_ring = false) {
		for (unsigned j = 0; j < 3 && !compute_ring; j++) Skips(n, j);
		return LastJob(n, compute_ring);
	}
	void Play(uint64_t n, const char* what, bool compute_ring = false) {
		NextFrame();
		Record(n);
		Step(FrameName(n, what), [&] { Translate(n, compute_ring); });
	}
	// Up to a running helper: the next frame is the 61st. `own_mib`: what the game's own FSR 3 can give back.
	void Start(uint64_t own_mib = 0) {
		const uint64_t n = WarmUp([&](uint64_t f) {
			Record(f);
			return Translate(f);
		});
		Record(n);
		if (const int seen = Picture::Run::SceneLines(); seen != static_cast<int>(render_h)) {
			Step("WRONG: the game is said to render " + std::to_string(seen) + " lines", [] {});
		}
		Step(FrameName(n, "the check has passed"), [&] { Translate(n); });
		Inside::GameMemoryLocated(own_mib);
		Starts();
	}

private:
	uint64_t host = 0, job = 0, pipeline = 0, params = 0, table = 0, code = 0, description = 0;
};

void Fsr3Accepted() {
	Fsr3Game g;
	g.Start();
	g.Play(61, "the upscaler replaces the game's FSR 3");
	g.Play(62, "the next one");
	Step("frame 61: the helper has answered", [] { Inside::FrameDone(61, true); });
	Step("frame 62: the helper has failed", [] { Inside::FrameDone(62, false); });
	g.Play(63, "on the compute ring", true);
}
// An upscaler whose network is for one size: a frame in another goes the game's own way, and so do those after it until the network has been built again.
void Fsr3NetworkSize() {
	Fsr3Game g;
	g.Start();
	Step("the start's trial", [] { Inside::NetworkIsFor({2560, 1440}, {3840, 2160}); });
	g.Play(61, "in the network's size");
	g.render_w = 1920, g.render_h = 1080;
	g.Play(62, "in another");
	g.Play(63, "while it is built");
	Step("built", [] { Inside::NetworkIsFor({1920, 1080}, {3840, 2160}); });
	g.Play(64, "in the network's size");
}
void Fsr3Dump() {
	Fsr3Game g;
	g.Start();
	g.Play(61, "the upscaler replaces the game's FSR 3");
	g.Play(62, "the next one is copied for the dump");
	g.Play(63, "no more than one was asked for");
}
// A share of the best size the game's graphics mode allows (here 1800 lines): the game is held at 4K until that size shows.
void Fsr3ScaleAtStart() {
	Fsr3Game    g;
	const auto& sizes = *Inside::Profile().render_sizes;
	Step("the first ten frames", [&] {
		for (uint64_t n = 1; n <= 10; n++) {
			const int  held  = Peek<int32_t>(sizes.held);
			const auto level = NU::LevelSize(held < 0 ? 10 : std::max(held, 5));
			g.render_w       = level.first;
			g.render_h       = level.second;
			NextFrame();
			g.Record(n);
			Line("  frame %llu: held at %d, rendered at %ux%u", static_cast<unsigned long long>(n), held, g.render_w, g.render_h);
		}
	});
}
// The same row chosen while an upscaler of Kyty's runs. Then the game's graphics mode allows less for a while: nothing is held at that, or the size would stay there.
void Fsr3ScaleInPlay() {
	Fsr3Game    g;
	const auto& sizes = *Inside::Profile().render_sizes;
	g.Start();
	uint64_t   n      = 60;
	const auto frames = [&](int count, int best, const char* what) {
		Step(what, [&] {
			for (int i = 0; i < count; i++) {
				const int  held  = Peek<int32_t>(sizes.held);
				const auto level = NU::LevelSize(held < 0 ? 10 : std::max(held, best));
				if (level.first != g.render_w) g.Inputs(level.first, level.second);
				g.render_w = level.first;
				g.render_h = level.second;
				NextFrame();
				g.Record(++n);
			}
			const int now = NU::CurrentSettings().level;
			Line("  held at %d, rendered at %u lines; the choice is level %d, of %u lines", Peek<int32_t>(sizes.held), g.render_h, now, NU::LevelSize(now).second);
		});
	};
	const auto choose = [&](int percent) {
		Step("the player's choice", [&] { NU::RenderResolutionSet(static_cast<int>(RenderResolution::Kind::Scale), percent, true); });
	};
	frames(3, 0, "three frames");
	choose(100);
	frames(12, 0, "all that the mode allows is found: 4K");
	frames(40, 7, "a mode that allows 1656 lines");
	frames(5, 0, "the former mode");
	choose(75);
	frames(12, 0, "three quarters of 4K");
	frames(5, 7, "the lower mode");
	choose(75);
	frames(12, 7, "three quarters of 1656");
}
void Fsr3Guides() {
	Fsr3Game g;
	g.Start();
	g.Play(61, "upscaled, with guides");
	Step("frame 61: the helper has answered", [] { Inside::FrameDone(61, true); });
	g.Play(62, "the next one");
}
void Fsr3GuidesOnly() {
	Fsr3Game g;
	g.Start();
	g.Play(61, "the game's FSR 3, with guides");
	g.Play(62, "the next one");
}
// Which frame a flip shows, by the draws into the display buffers and by the order of the end marks (the way before the frame ledger).
void Flips() {
	Fsr3Game       g;
	const uint64_t buffers[3] = {kDisplayVa, kDisplayVa + 0x4000000, kDisplayVa + 0x8000000};
	const auto     looks      = [&](uint64_t frame, const char* what, std::initializer_list<uint64_t> drawn, uint64_t passed, int flipped) {
        Unrecorded([&] {
            if (frame != 0) g.Play(frame, "");
        });
        Step(what, [&] {
            for (const uint64_t target: drawn) {
                const bool display = NU::FgNoteDisplayWrite(target);
                Line("  a draw into 0x%llx: a display buffer %s, noted %s", static_cast<unsigned long long>(target), YesNo(display), YesNo(NU::FgDisplayRecorded()));
            }
            if (passed != 0) NU::GpuComplete(passed, true);
            if (flipped < 0) return;
            NU::FgNoteFlip(flipped);
            Line("  buffer %d shows frame %llu", flipped, static_cast<unsigned long long>(NU::FgFlipGuides(buffers[flipped], flipped)));
        });
	};
	const auto watches = [&](const char* when) {
		const uint64_t cb[8] = {buffers[1] + 0x100, 0, kOutputVa, buffers[0], buffers[2] + 0x3000000, buffers[2], 0, buffers[0] - 1};
		Step(when, [&] {
			Line("  draws are watched: %s; targets in display buffers: 0x%x", YesNo(NU::FgWatchDisplay()), NU::PassthroughHookDisplayBits(cb));
		});
	};
	watches("no buffer is registered");
	for (const uint64_t at: buffers) NU::FgAddDisplayBuffer(at, 0x2000000);
	NU::FgAddDisplayBuffer(buffers[0], 0x3000000);
	NU::FgAddDisplayBuffer(0, 0x2000000);
	watches("three buffers, no guides");
	looks(0, "a draw before there are guides", {buffers[0]}, 0, 0);
	g.Start();
	watches("the guides are there");
	looks(61, "frame 61, drawn into the first", {buffers[0], buffers[0] + 0x100, kOutputVa}, 61, 0);
	looks(62, "frame 62, drawn into the second, its flip before its end mark", {buffers[1]}, 0, 1);
	looks(63, "frame 63, drawn into the third; the second is shown again", {buffers[2]}, 62, 1);
	looks(64, "frame 64, drawn into the first; the third is shown", {buffers[0]}, 63, 2);
	looks(65, "frame 65 is not drawn into any; the first is shown", {}, 65, 0);
	for (uint64_t n = 66; n < 80; n++) looks(n, "frames that no draw belongs to", {}, n, static_cast<int>(n % 3));
	Step("a buffer that is not known", [&] { Line("  shows frame %llu", static_cast<unsigned long long>(NU::FgFlipGuides(kOutputVa, -1))); });
}
// Who takes its memory first, and what frame generation is told of that (graphics/picture/memory/order.h).
void FramegenGivesWay() {
	Fsr3Game g;
	Step("nothing has started", Inside::FramegenFacts);
	int slept      = 0;
	g_while_asleep = [&] { // (the stage closes the buffer, and frees it when the GPU is done with it)
		if (++slept == 3) Inside::GuidesGo();
	};
	g.Start();
	Step("the upscaler has started", [&] {
		Line("  its start waited for the guide buffer: %d looks", slept);
		Inside::FramegenFacts();
	});
	Unrecorded([] { Inside::GuidesAreUp(); });
	Unrecorded([&] { g.Play(61, "upscaled, with guides"); });
	Step("frame 61: its end mark is lost", [] { Inside::EndMarkIsLost(61); });
	Choose("the game's own upscaler", UpscalerKind::Game);
	Step("no upscaler of Kyty's", Inside::FramegenFacts);
}
// The input cannot be read: no upscaler will start, and frame generation is not told to wait for one.
void FramegenUnusable() {
	Fsr3Game g;
	Unrecorded([&] {
		g.Record(1);
		g.Translate(1);
	});
	Step("the upscaler and frame generation are chosen", Inside::FramegenFacts);
	Unrecorded([] { Inside::InputIsRefused(600); });
	Step("the check of the input has given up", Inside::FramegenFacts);
}
// More frames than there are guide sets: the oldest complete one is taken again, the newest never.
void Fsr3GuidesRecycled() {
	Fsr3Game g;
	g.Start();
	for (uint64_t n = 61; n < 67; n++) {
		NextFrame();
		g.Record(n);
		Unrecorded([&] { g.Translate(n); });
	}
	Inside::FrameDone(61, true);
	Inside::FrameDone(62, true);
	g.Play(67, "two of six sets are complete, none is free");
	g.Play(68, "one is complete, none is free: no guides");
}
void Fsr3StandIn() {
	Fsr3Game g;
	g.Start(508);
	g.Play(61, "upscaled; the game's FSR 3 has given its memory back");
	Choose("another output size", UpscalerKind::Fsr3, 1440);
	g.Play(62, "the helper restarts, the game's FSR 3 cannot run");
	Choose("the game's own upscaler", UpscalerKind::Game);
	g.Play(63, "the game's FSR 3 is wanted again");
	g.Play(64, "its memory is on the way");
	NextFrame();
	g.Record(65);
	Step(FrameName(65, "the first three jobs"), [&] {
		for (unsigned j = 0; j < 3; j++) g.Skips(65, j);
	});
	Inside::GameMemoryIsBack();
	Step(FrameName(65, "the memory is there now, but the last job does not run without the first"), [&] { g.LastJob(65); });
	g.Play(66, "the game's FSR 3 again, all four jobs");
}
// Frames that are not what the profile says, after the check has passed. None of their passes runs while the game's FSR 3 has no memory.
void Fsr3Refused() {
	Fsr3Game g;
	g.Start(508);
	g.Play(61, "upscaled; the game's FSR 3 has given its memory back");
	const auto with_sharpening = [&](uint64_t n, const char* what) {
		g.passes = {0, 4, 5, 7, 8};
		NextFrame();
		g.Record(n);
		Step(FrameName(n, what), [&] {
			g.Translate(n);
			g.Skips(n, 4);
		});
		g.passes = {0, 4, 5, 6};
	};
	with_sharpening(62, "it sharpens, with another pass at the end: all five are dropped, and the scene is stretched");
	g.differs = 6;
	g.Play(63, "another image is written than the description says: dropped, and nobody writes");
	g.differs = 0;
	g.Play(64, "another image is read than the description says: the same");
	g.differs  = 9;
	g.readable = false;
	g.Play(65, "the description cannot be read: the same");
	g.readable = true;
	g.Play(66, "itself again");
	Choose("the game's own upscaler", UpscalerKind::Game);
	with_sharpening(67, "sharpening: the memory is asked for");
	Inside::GameMemoryIsBack();
	with_sharpening(68, "with its memory the game's FSR 3 runs as it likes");
}
void Fsr3Misfit() {
	Fsr3Game g;
	g.Start();
	g.images[1] = Tex(3840, 2160, kR16f, kDepthVa);
	g.Play(61, "the depth image has another format: all four jobs run");
	g.Inputs(3840, 2160);
	g.render_w = 3840;
	g.render_h = 2160;
	g.Play(62, "a frame larger than the helper's images");
	g.render_w = 2560;
	g.render_h = 1440;
	NextFrame();
	g.Record(63);
	Step(FrameName(63, "the first three jobs"), [&] {
		for (unsigned j = 0; j < 3; j++) g.Skips(63, j);
	});
	Choose("the game's own upscaler, in the middle of the frame", UpscalerKind::Game);
	Step(FrameName(63, "the last job does not run without them: the scene is stretched"), [&] { g.LastJob(63); });
	g.Play(64, "the game's FSR 3 again, all four jobs");
}
void Fsr3MisfitGuides() {
	Fsr3Game g;
	g.Start();
	Inside::HelperMotionLines(1080);
	g.Play(61, "the motion does not fit: guides only");
}
void Fsr3MisfitStandIn() {
	Fsr3Game g;
	g.Start(508);
	g.images[1] = Tex(3840, 2160, kR16f, kDepthVa);
	g.Play(61, "the depth image has another format, and the game's FSR 3 has no memory: the scene is stretched");
	for (uint64_t n = 62; n < 181; n++) {
		NextFrame();
		g.Record(n);
		Unrecorded([&] { g.Translate(n); });
	}
	MenuLooks(); // it lasts: what runs is not the game's upscaler either
	g.Inputs(3840, 2160);
	g.Play(181, "one that fits");
}
void Fsr3MisfitLasts() {
	Fsr3Game g;
	g.Start();
	g.images[1] = Tex(3840, 2160, kR16f, kDepthVa);
	const auto misfits = [&](uint64_t from, uint64_t to) {
		for (uint64_t n = from; n < to; n++) {
			NextFrame();
			g.Record(n);
			Unrecorded([&] { g.Translate(n); });
		}
	};
	misfits(61, 180);
	MenuLooks(); // 119 frames: not yet
	misfits(180, 181);
	MenuLooks();
	g.Inputs(3840, 2160);
	g.Play(181, "one that fits");
	MenuLooks();
	g.render_w = 3840;
	g.render_h = 2160;
	misfits(182, 302);
	MenuLooks(); // the same for frames larger than the upscaler's images
}
void Fsr3Scaled() {
	Fsr3Game g;
	g.Start();
	const auto level = NU::LevelSize(NU::CurrentSettings().level); // (a preset is relative to the output asked for)
	g.render_w       = level.first;
	g.render_h       = level.second;
	g.Play(61, "the helper's picture is stretched to the game's output");
}
void Fsr3Fitted() {
	Fsr3Game g;
	g.Inputs(2560, 1440);
	g.Start();
	g.Play(61, "images as large as the game's");
	const auto output = g.images[6];
	g.images[6]       = Tex(4096, 2160, kRgba16f, kOutputVa);
	g.Play(62, "a larger output");
	g.images[6] = output;
	g.Inputs(2944, 1656);
	g.render_w = 2944;
	g.render_h = 1656;
	g.Play(63, "a larger frame");
	for (uint64_t n = 64; n < 69; n++) {
		NextFrame();
		g.Record(n);
		Unrecorded([&] { g.Translate(n); });
	}
	g.Play(69, "the eighth misfit in a row: the images grow");
}
// A frame that fits ends the row of misfits.
void Fsr3FitBetween() {
	Fsr3Game g;
	g.Inputs(2560, 1440);
	g.Start();
	const auto output = g.images[6], larger = Tex(4096, 2160, kRgba16f, kOutputVa);
	auto       frames = [&](uint64_t from, uint64_t to, const Texture& image) {
		g.images[6] = image;
		for (uint64_t n = from; n < to; n++) {
			NextFrame();
			g.Record(n);
			Unrecorded([&] { g.Translate(n); });
		}
	};
	frames(61, 67, larger);
	g.Play(67, "the seventh misfit in a row");
	g.images[6] = output;
	g.Play(68, "one that fits");
	frames(69, 75, larger);
	g.Play(75, "the seventh in a row again: the images stay as they are");
}
// Probe, round trip and pass-through: inputs into a buffer of Kyty's, and (not probe) something back.
void TestMode() {
	Fsr3Game g;
	g.render_w = 3840;
	g.render_h = 2160;
	g.Play(1, "the buffer is asked for");
	HelperStarts();
	g.Play(2, "copied out");
	g.render_w = 2560;
	g.render_h = 1440;
	g.Play(3, "rendered smaller than the output");
	g.images[1] = Tex(3840, 2160, kR16f, kDepthVa);
	g.Play(4, "without a depth it can copy");
}

void NoProfile() {
	for (int i = 0; i < 2; i++) MenuLooks();
	Line("  the profile: usable %s, \"%s\"", YesNo(Inside::Profile().usable), Inside::Profile().why.c_str());
}
void MenuLooksOnce() { MenuLooks(); }
void KytyUpscalerInPlay() {
	MenuLooks();
	Step("the player takes FSR 3.1.6 (Kyty)", [] { NU::ApplySettings({.upscaler = NU::UpscalerKind::Fsr3}); });
	MenuLooks();
}
void EngineTakesOutput() { // (loader/renderDrsBounds.h: an engine with an upscale target)
	g_drs_bounds.target = true;
	MenuLooks();
}
void Fsr3OwnSize() {
	Fsr3Game g;
	g.Start();
	g.Play(61, "written at the game's size");
	MenuLooks();
}
// The executable is not the one the profile is for: the game's FSR 3 has run, and a value of the fingerprint is another.
void ProfileOfOtherVersion() {
	Fsr3Game g;
	MenuLooks(); // it is not known yet
	Poke<uint8_t>(Inside::Profile().fingerprint.back().va, 0);
	g.Play(1, "the first frame");
	MenuLooks();
}

// User data whose every pointer leads where nothing is mapped.
const UserData& Nowhere() {
	static const UserData ud = [] {
		UserData       v;
		const uint64_t at = 0x3000000000ull;
		for (unsigned i = 0; i < 16; i += 2) v.Set(i, &at, 8);
		return v;
	}();
	return ud;
}

// ---- A game's TAA pass, its images and constants where the profile's paths say ----
struct TaaPass {
	uint64_t shader = Shader(2, Inside::Profile().taa->shader);
	UserData ud;
	uint32_t w, h, out_w, out_h;
	float    exposure = 1.0f;
	Texture  color, depth, motion, output, mask;
	bool     has_mask = false, has_camera = true, readable = true;

	TaaPass(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh): w(rw), h(rh), out_w(ow), out_h(oh) {
		const auto& p      = Inside::Profile();
		auto        format = [&](int i, uint32_t otherwise) { return p.taa->images.formats[i] != 0 ? p.taa->images.formats[i] : otherwise; };
		color              = Tex(w, h, format(0, kR11g11b10f), kColorVa);
		depth              = Tex(w, h, format(1, p.taa->images.depth_from_target ? kR32f : kR16f), kDepthVa, kDepthTile);
		motion             = Tex(w, h, format(2, kRg16f), kMotionVa);
		output             = Tex(out_w, out_h, format(3, kR11g11b10f), kOutputVa);
		mask               = Tex(w, h, kR8, kReactiveVa);
		if (p.taa->rebuilt_motion) ud.PutBuffer(p.taa->rebuilt_motion->view);
	}
	void Put(uint64_t n) {
		const auto& p = Inside::Profile();
		ud.Put(p.taa->images.color, color);
		if (!p.taa->images.depth_from_target) ud.Put(p.taa->images.depth, depth);
		ud.Put(p.taa->images.motion, motion);
		if (!p.taa->converter) ud.Put(p.taa->images.output, output);
		const float render[2] = {static_cast<float>(w), static_cast<float>(h)}, out[2] = {static_cast<float>(out_w), static_cast<float>(out_h)};
		if (p.taa->numbers.render_size.Valid()) ud.Put(p.taa->numbers.render_size, render, 8);
		if (p.taa->numbers.output_size.Valid()) ud.Put(p.taa->numbers.output_size, out, 8);
		if (p.taa->numbers.output_scale.Valid()) {
			if (scale == 0) scale = ud.PutBuffer(p.taa->numbers.output_scale);
			Poke(scale + p.taa->numbers.output_scale_at, exposure);
		}
		if (has_mask) ud.Put(Path {2, {336}}, mask); // (read at a fixed place, no path of the profile)
		const float* px = kJitter[n % 4];
		if (p.taa->numbers.jitter.Valid()) {
			const float uv[2] = {px[0] / static_cast<float>(w) / p.taa->numbers.jitter_sign[0], px[1] / static_cast<float>(h) / p.taa->numbers.jitter_sign[1]};
			ud.Put(p.taa->numbers.jitter, uv, 8);
		} else if (p.LastPassHasTable()) { // part of the projection matrix: reversed Z, near 0.125, far 1024
			float m[16] {};
			m[0]  = 0.84375f;
			m[5]  = 1.5f;
			m[8]  = -2.0f * px[0] / static_cast<float>(w);
			m[9]  = 2.0f * px[1] / static_cast<float>(h);
			m[10] = 0.125f / 1023.875f;
			m[11] = has_camera ? -1.0f : 0.0f;
			m[14] = 128.0f / 1023.875f;
			ud.Put(Path {2, {656, 64}}, m, sizeof(m));
		} else { // where the shipped calibration has found it
			if (constants == 0) constants = ud.PutBuffer(Path {12, {240}});
			Poke(constants + 46 * 4, px[0]);
			Poke(constants + 47 * 4, px[1]);
		}
	}
	bool Dispatch(uint64_t n, bool compute_ring = false) {
		Put(n);
		if (Inside::Profile().taa->images.depth_from_target) { // (a draw that writes it, and a pass that samples it)
			NU::NoteDepthTarget(kDepthVa, w, h, 3);
			UserData samples;
			samples.Set(0, depth.fields, 32);
			NU::TaaCapture(Packet(n, 3), Shader(6, 0x2222222222222222ull), samples.r, samples.have, false);
		}
		const UserData& seen = readable ? ud : Nowhere();
		NU::TaaCapture(Packet(n), shader, seen.r, seen.have, compute_ring);
		if (!compute_ring) Answer("drops the TAA beforehand", NU::SkipFsr3Dispatch(Packet(n)));
		NU::Boundary b;
		const bool   taken = Answer("inserts work at the TAA", NU::TakeBoundary(Packet(n), shader, compute_ring, &b));
		if (taken) Show(b);
		return taken;
	}
	void Play(uint64_t n, const char* what, bool compute_ring = false) {
		NextFrame();
		Step(FrameName(n, what), [&] { Dispatch(n, compute_ring); });
	}
	void Start(bool compute_ring = false) {
		const uint64_t n = WarmUp([&](uint64_t f) { return Dispatch(f, compute_ring); });
		if (const auto own = Picture::Run::GameMade(); own.render != static_cast<int>(h) || Picture::Run::SceneLines() != own.render || (own.output != static_cast<int>(out_h) && (own.output != 0 || !Inside::Profile().last_pass))) {
			Step("WRONG: the TAA is said to make " + std::to_string(own.output) + " lines of " + std::to_string(own.render), [] {});
		}
		Step(FrameName(n, "the check has passed"), [&] { Dispatch(n, compute_ring); });
		Starts();
	}

private:
	uint64_t scale = 0, constants = 0;
};

void TaaSameSize() {
	TaaPass t(3840, 2160, 3840, 2160);
	t.Start();
	t.Play(61, "the upscaler at the TAA's own size, motion rebuilt from velocity and depth");
	t.w = 2560;
	t.h = 1440;
	t.Play(62, "the game's dynamic resolution has gone down");
}
void OutputUnused() {
	MenuLooks();
	TaaPass t(2560, 1440, 3840, 2160);
	t.Start();
	t.Play(61, "the upscaler writes at the game's output");
	MenuLooks(); // (known only now)
}
// A TAA that does not upscale, and whose result the last pass stretches: the upscaler makes what the TAA would have written.
void TaaOwnSmallerOutput() {
	TaaPass t(2560, 1440, 2560, 1440);
	MenuLooks();
	t.Start();
	t.Play(61, "the upscaler writes at the TAA's output");
	MenuLooks();
}
void SmallerHelperOutput() {
	Step("a helper with a smaller output (set by hand: no setting gives this on this route)", [] { Inside::HelperOutputIs(2560, 1440); });
}
void TaaScaledOutput() {
	TaaPass t(2560, 1440, 3840, 2160);
	t.Start();
	SmallerHelperOutput();
	t.Play(61, "the helper's picture is stretched to the game's output");
}
void TaaExposure() {
	TaaPass t(2560, 1440, 3840, 2160);
	t.exposure = 2.5f;
	t.Start();
	t.Play(61, "the helper's picture times the TAA's exposure");
	t.exposure = 0.75f;
	NextFrame();
	t.Play(62, "another exposure, a frame later than usual");
	t.output = Tex(4096, 2160, kRgba16f, kOutputVa);
	t.out_w  = 4096;
	t.Play(63, "an output larger than the helper's");
}
void TaaExposureScaledOutput() {
	TaaPass t(2560, 1440, 3840, 2160);
	t.exposure = 2.5f;
	t.Start();
	SmallerHelperOutput();
	t.Play(61, "stretched, times the exposure");
}
void TaaGuides() {
	TaaPass t(2560, 1440, 3840, 2160);
	t.Start();
	t.Play(61, "upscaled, with guides mirrored for the display");
	Inside::HelperMotionLines(1080);
	t.Play(62, "the motion does not fit: guides only");
}
void TaaComputeRing() {
	TaaPass t(2560, 1440, 3840, 2160);
	t.Start(true);
	t.Play(61, "the TAA runs on a compute ring", true);
}
void TaaRefused() {
	TaaPass t(2560, 1440, 3840, 2160);
	t.Start();
	const auto output = t.output, depth = t.depth;
	t.output = t.color;
	t.Play(61, "the output is the colour input: the check says no, a running helper goes on");
	t.output = output;
	t.depth  = Tex(2560, 1440, kR16f, kDepthVa);
	t.Play(62, "a depth image the profile does not know");
	t.depth = depth;
	NextFrame();
	Step(FrameName(63, "a jitter of many pixels"), [&] {
		t.Put(63);
		const float far[2] = {1.0f, 0.0f};
		t.ud.Put(Inside::Profile().taa->numbers.jitter, far, 8);
		NU::TaaCapture(Packet(63), t.shader, t.ud.r, t.ud.have, false);
		NU::Boundary b;
		Answer("inserts work at the TAA", NU::TakeBoundary(Packet(63), t.shader, false, &b));
	});
	NextFrame();
	t.readable = false;
	t.Play(64, "tables that cannot be read");
	t.readable = true;
	t.Play(65, "the TAA is itself again");
}
// The upscaler is up, and the game goes on without a frame for it: what the player reads. One frame that it gets ends that.
void TaaIdle() {
	TaaPass t(2560, 1440, 3840, 2160);
	t.Start();
	uint64_t   n     = 60;
	const auto plays = [&](int frames, const std::function<void()>& frame) {
		for (int i = 0; i < frames; i++) {
			NextFrame();
			n++;
			Unrecorded([&] {
				frame();
				NU::FgNoteFlip(static_cast<int>(n % 3));
			});
		}
		MenuLooks();
	};
	const auto scene = [&] { t.Dispatch(n); };
	plays(1, scene);
	const auto depth = t.depth;
	t.depth          = Tex(2560, 1440, kR16f, kDepthVa);
	plays(400, scene); // none of them is what the profile says
	t.depth = depth;
	plays(1, scene);
	plays(240, [] {}); // no TAA at all: a menu, for less than five seconds
	plays(100, [] {});
	plays(1, scene);
}
// The TAA's result goes through a later pass: the upscaler takes that one's place. The depth is view depth.
void TaaLaterPass() {
	TaaPass        t(2560, 1440, 3840, 2160);
	const uint64_t later = Shader(3, Inside::Profile().taa->converter->shader);
	UserData       ud;
	ud.Put(Inside::Profile().taa->converter->output, t.output);
	auto frame = [&](uint64_t n) {
		const bool early = t.Dispatch(n);
		NU::TaaCapture(Packet(n, 1), later, ud.r, ud.have, false);
		Answer("drops the later pass beforehand", NU::SkipFsr3Dispatch(Packet(n, 1)));
		NU::Boundary b;
		const bool   taken = Answer("inserts work at the later pass", NU::TakeBoundary(Packet(n, 1), later, false, &b));
		if (taken) Show(b);
		return early || taken;
	};
	uint64_t n = WarmUp(frame);
	Step(FrameName(n, "not checked yet: the first frame could not count, its later pass had not run"), [&] { frame(n); });
	NextFrame();
	Step(FrameName(++n, "the check has passed"), [&] { frame(n); });
	Starts();
	NextFrame();
	Step(FrameName(++n, "the upscaler writes the later pass's image"), [&] { frame(n); });
}
void TaaCalibrating() {
	TaaPass t(2560, 1440, 2560, 1440);
	t.Start();
	t.Play(61, "the game's TAA is still being measured: guides and brightness, nothing replaced");
}

// ---- A final composite that reads the scene the TAA made ----
struct CompositeDraw {
	uint64_t ps;
	UserData ud;
	Texture  scene;
	float    source_w, source_h;
	bool     readable = true;

	CompositeDraw(const TaaPass& t, uint64_t hash, uint32_t scene_format, unsigned shader = 4)
	    : ps(Shader(shader, hash)), scene(Tex(t.w, t.h, scene_format, kSceneVa)), source_w(static_cast<float>(t.w)), source_h(static_cast<float>(t.h)) {
		const auto& p = Inside::Profile();
		ud.Set(p.last_pass->inputs.user_data, &table, 8);
		taa = &t;
		if (const auto& e = p.last_pass->effects; e.shader != 0) {
			effects_ps    = Shader(9, e.shader);
			effects_table = Block(e.bytes);
			uint64_t named = effects_table;
			if (e.root_bytes != 0) { // by way of a table of pointers
				named = Block(e.root_bytes);
				for (uint32_t i = 0; i < e.root_bytes; i += 8) Poke<uint64_t>(named + i, 0x20000u + i);
				Poke(named + e.pointer, effects_table);
			}
			effects_ud.Set(e.user_data, &named, 8);
			for (uint32_t i = 0; i < e.bytes; i += 4) Poke<uint32_t>(effects_table + i, 0x1000u + i);
		}
		for (uint32_t i = 0; i < 64; i++) Poke<uint32_t>(constants + i * 4u, 0x3f000000u + i);
	}
	void Put() {
		const auto& p = Inside::Profile();
		Poke(constants, source_w);
		Poke(constants + 4, source_h);
		const auto& layout = p.last_pass->inputs;
		if (layout.scene_in_constants) Poke(table + 8, uint64_t {kUiVa});
		Poke(table + layout.constants, constants);
		Poke((layout.scene_in_constants ? constants : table) + layout.scene, scene);
	}
	// The pass between the TAA and the last one that puts scene and effects together.
	void Effects() {
		if (effects_ps == 0 || !has_effects) return;
		Poke(effects_table + Inside::Profile().last_pass->effects.scene, effects_read ? *effects_read : taa->output);
		NU::EffectsDraw effects;
		const auto&     seen = readable ? effects_ud : Nowhere();
		if (Answer("gives the pass that adds the effects the raw scene", NU::TakeEffectsPass(effects_ps, seen.r, seen.have, &effects))) {
			Line("  its user data %u: %s", effects.user_data, InControl(effects.table).c_str());
			if (effects.images_of != 0) Line("  it reads the upscaler's image of TAA run %llu%s", static_cast<unsigned long long>(effects.images_of),
			                                 Inside::WaitsFor(Picture::Upscale::ImageWork::EffectsDraw, effects.images_of) ? "" : ", AND NO STOP WAITS FOR IT");
		}
	}
	bool Draw(uint64_t n) {
		Put();
		Effects();
		NU::Boundary b;
		uint64_t     instead = 0;
		const auto&  seen    = readable ? ud : Nowhere();
		const bool   taken   = Answer("inserts work at the composite", NU::TakeComposite(Packet(n, 2), ps, seen.r, seen.have, &b, &instead));
		if (taken) {
			Show(b);
			Line("  the draw's user data %u: %s", NU::CompositeUserData(), instead == 0 ? "the game's" : InControl(instead).c_str());
		}
		return taken;
	}

	bool                   has_effects = true;
	std::optional<Texture> effects_read; // instead of what the TAA writes

private:
	uint64_t       table = Block(0x100), constants = Block(0x100);
	const TaaPass* taa = nullptr;
	uint64_t       effects_ps = 0, effects_table = 0;
	UserData       effects_ud;
};

struct CompositeGame {
	TaaPass       taa;
	CompositeDraw draw;

	explicit CompositeGame(uint32_t w = 2560, uint32_t h = 1440, bool hdr = false)
	    : taa(w, h, w, h), draw(taa, hdr ? Inside::Profile().last_pass->hdr->shader : Inside::Profile().last_pass->sdr.shader,
	                            hdr ? Inside::Profile().last_pass->hdr->scene_format : Inside::Profile().last_pass->sdr.scene_format) {
		NU::NoteTitleHdr(hdr);
		taa.has_mask = Inside::Profile().LastPassHasTable();
	}
	void Play(uint64_t n, const char* what) {
		NextFrame();
		Step(FrameName(n, "TAA, ") + what, [&] { taa.Dispatch(n); });
		Step(FrameName(n, "composite, ") + what, [&] { draw.Draw(n); });
	}
	void Start() {
		const uint64_t n = WarmUp([&](uint64_t f) {
			const bool taken = taa.Dispatch(f);
			return draw.Draw(f) || taken;
		});
		Step(FrameName(n, "TAA, the check has passed"), [&] { taa.Dispatch(n); });
		Step(FrameName(n, "composite"), [&] { draw.Draw(n); });
		Starts();
	}
};
void FirstAnswered() {
	Step("the first upscaled frame: the helper has answered", [] { Inside::FrameDone(1, true); });
}

void Composite() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the first upscaled one");
	g.Play(62, "the next one");
	FirstAnswered();
	g.taa.mask = Tex(2560, 1440, kRgba16f, kReactiveVa); // (not a mask)
	g.Play(63, "without a mask");
	g.taa.has_camera = false;
	g.Play(64, "without a projection");
}
void CompositeNetworkSize() { // (Fsr3NetworkSize)
	CompositeGame g;
	g.Start();
	Step("the start's trial", [] { Inside::NetworkIsFor({2560, 1440}, {2560, 1440}); });
	g.Play(61, "the last pass is larger than the network's output: the TAA stays");
	Step("built", [] { Inside::NetworkIsFor({2560, 1440}, {3840, 2160}); });
	g.Play(62, "upscaled");
}
// The guest's memory cannot be read for a while: the last frame's tables and the jitter's known order stand in.
void CompositeUnread() {
	CompositeGame g;
	g.Start();
	g.Play(61, "read");
	g.taa.readable = g.draw.readable = false;
	g.Play(62, "not read");
	Advance(600);
	g.Play(63, "not read for longer than the last ones count");
	g.taa.readable = g.draw.readable = true;
	g.Play(64, "read again");
}
// The display changes to HDR: the other last pass, with a helper that was made for the first one's colours. It gets none of these frames, and starts again.
void CompositeVariant() {
	CompositeGame g;
	g.Start();
	g.Play(61, "SDR");
	FirstAnswered();
	NU::NoteTitleHdr(true);
	const auto&   p = Inside::Profile();
	CompositeDraw hdr(g.taa, p.last_pass->hdr->shader, p.last_pass->hdr->scene_format, 8);
	const auto    play = [&](uint64_t n, const char* what) {
		NextFrame();
		Step(FrameName(n, "TAA, ") + what, [&] { g.taa.Dispatch(n); });
		Step(FrameName(n, "the HDR composite, ") + what, [&] { hdr.Draw(n); });
	};
	play(62, "the helper does not get it, and the game's scene shows");
	play(63, "the game's TAA runs again");
	play(64, "the third in a row");
	play(65, "it lasts: the helper stops");
	Advance(1500);
	Step("the worker looks", [] { Inside::WorkerLooksAtStop(); });
	play(66, "the helper is asked for again");
	HelperStarts(); // (its flags are HDR's)
	play(67, "upscaled in HDR");
}
// The last pass has found the upscaler running; before it asks for the frame, a stop is wanted. The worker cannot free the images before the pass is through.
void CompositeStopsMeanwhile() {
	CompositeGame g;
	g.Start();
	Unrecorded([&] { g.Play(61, "the guide buffer is asked for"); });
	Starts();
	FirstAnswered();
	NextFrame();
	Step(FrameName(62, "TAA"), [&] { g.taa.Dispatch(62); });
	g_meanwhile = [] {
		NU::g_run.upscaler.AskStop();
		Advance(2000);
		Line("  meanwhile a stop is asked for; the worker, which looks whether the images are in use, has to wait: %s", YesNo(Inside::WorkerWouldWait()));
	};
	Step(FrameName(62, "the last pass, which is held up for 2 s after its first look"), [&] { g.draw.Draw(62); });
	if (g_meanwhile) Die("nothing has happened meanwhile");
	Step("the worker looks", [] { Inside::WorkerLooksAtStop(); });
}
void CompositeHdr() {
	CompositeGame g(2560, 1440, true);
	g.Start();
	g.Play(61, "HDR");
	g.Play(62, "the next one");
}
void CompositeGuides() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the guide buffer is asked for");
	Starts();
	g.Play(62, "guides and a picture without UI");
	Step("frame 2 of the helper: answered, its guides are complete", [] { Inside::FrameDone(2, true); });
	NextFrame();
	Step(FrameName(63, "TAA"), [&] { g.taa.Dispatch(63); });
	Inside::HelperMotionLines(1080);
	Step(FrameName(63, "composite, the motion does not fit: guides only, the draw keeps the game's scene"), [&] { g.draw.Draw(63); });
}
// The TAA was replaced for a frame that then gives only its guides: the upscaler has missed it.
void CompositeGuidesBetween() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the guide buffer is asked for");
	Starts();
	g.Play(62, "guides");
	NextFrame();
	Step(FrameName(63, "TAA"), [&] { g.taa.Dispatch(63); });
	Inside::HelperMotionLines(1080);
	Advance(5);
	Step(FrameName(63, "composite, 5 ms later: guides only, from the helper's images"), [&] { g.draw.Draw(63); });
	Inside::HelperMotionLines(1440);
	g.Play(64, "upscaled again");
	g.Play(65, "the next one");
}
// The comparison that takes turns with the game's own upscaler: a frame is of the turn that its TAA runs in.
void CompositeTurns() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the upscaler's turn, 20 ms long");
	Starts();
	NextFrame();
	Step(FrameName(62, "TAA"), [&] { g.taa.Dispatch(62); });
	Advance(5);
	Step(FrameName(62, "composite, the game's turn has begun: the frame is still the upscaler's"), [&] { g.draw.Draw(62); });
	Advance(5);
	Step(FrameName(63, "TAA, the game's turn: it runs as always"), [&] { g.taa.Dispatch(63); });
	Step(FrameName(63, "composite, the game's scene"), [&] { g.draw.Draw(63); });
}
void CompositeHdrGuides() {
	CompositeGame g(2560, 1440, true);
	g.Start();
	g.Play(61, "the guide buffer is asked for");
	Starts();
	g.Play(62, "guides, no picture without UI");
}
void CompositeCalibrating() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the game's TAA is still being measured");
	Step("what it is has been found", [] { Inside::CalibrationIsRead(); });
	g.Play(62, "the first frame after that asks for the upscaler");
	HelperStarts();
	g.Play(63, "upscaled: its number follows those of the measured frames");
}
void CompositeOneFrame() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the first one with a helper");
}
void CompositeOldProfile() {
	CompositeOneFrame();
	MenuLooks();
}
void CompositeKeepFlag() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the game's TAA is replaced");
	const uint32_t flag = 1;
	g.taa.ud.Put(Inside::Profile().taa->keep_flag, &flag, 4);
	g.Play(62, "the game asks for its TAA");
}
void CompositeKeepPass() {
	CompositeGame  g;
	const uint64_t post = Shader(5, Inside::Profile().last_pass->keep_taa.at(0));
	g.Start();
	NextFrame();
	Step(FrameName(61, "TAA"), [&] { g.taa.Dispatch(61); });
	NU::NoteKeepTaaShader(post, false);
	Step(FrameName(61, "composite, a pass that needs the game's TAA has run since"), [&] { g.draw.Draw(61); });
	g.Play(62, "the game's TAA stays");
	Advance(200);
	g.Play(63, "the pass has not run for a while");
}
void CompositeKeepHeld() {
	CompositeGame g;
	g.Start();
	NU::NoteKeepTaaShader(Shader(5, Inside::Profile().last_pass->keep_taa.at(0)), false);
	Advance(100);
	g.Play(61, "116 ms after the pass: the game's TAA stays");
	g.Play(62, "131 ms after it: replaced");
}
// The pass that adds the effects reads something else than the TAA's result, or does not come: the upscaler gets the resolved scene, without its jitter.
void CompositeEffectsRefused() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the raw scene for the upscaler");
	g.draw.effects_read = Tex(2560, 1440, kRgba16f, kUiVa);
	g.Play(62, "the pass reads another image");
	g.draw.effects_read.reset();
	g.Play(63, "itself again");
	g.draw.has_effects = false;
	g.Play(64, "the pass does not come");
	g.draw.has_effects = true;
	NextFrame();
	Step(FrameName(65, "TAA"), [&] { g.taa.Dispatch(65); });
	Step(FrameName(65, "the pass comes twice: the raw scene once"), [&] { g.draw.Effects(), g.draw.Effects(); });
	g.draw.has_effects = false;
	Step(FrameName(65, "composite"), [&] { g.draw.Draw(65); });
	g.draw.has_effects = true;
	NextFrame();
	Step(FrameName(66, "TAA"), [&] { g.taa.Dispatch(66); });
	Step("a stop of the upscaler is asked for", [] { NU::g_run.upscaler.AskStop(); });
	Step(FrameName(66, "composite: the game's picture, resolved"), [&] { g.draw.Draw(66); });
}
void CompositeRefused() {
	CompositeGame g;
	g.Start();
	const auto good = g.draw.scene;
	g.draw.scene    = Tex(2560, 1440, kRgba16f, kSceneVa);
	g.Play(61, "the scene has another format");
	g.draw.scene = Tex(1920, 1080, kRgb10a2, kSceneVa);
	g.Play(62, "the scene has another size");
	g.draw.scene    = good;
	g.draw.source_w = 1920;
	g.Play(63, "the constants say another size");
	g.draw.source_w = 2560;
	NextFrame();
	Step(FrameName(64, "a composite with no TAA since: nothing of frame 63 is left for it"), [&] { g.draw.Draw(64); });
	g.Play(65, "itself again");
	NextFrame();
	Step(FrameName(66, "TAA, its last pass does not come"), [&] { g.taa.Dispatch(66); });
	NextFrame();
	Inside::HelperMotionLines(1080);
	Step(FrameName(67, "TAA, no exact copies can be made of its images: it runs as always"), [&] { g.taa.Dispatch(67); });
	Inside::HelperMotionLines(1440);
	Step(FrameName(67, "composite: it does not take frame 66's"), [&] { g.draw.Draw(67); });
}
// A frame whose last pass does not come, and the next one's TAA is not read, or is not what the profile says: it runs as always.
void CompositeTaaRefused() {
	CompositeGame g;
	g.Start();
	g.Play(61, "upscaled");
	const auto alone = [&](uint64_t n) {
		NextFrame();
		Step(FrameName(n, "TAA, its last pass does not come"), [&] { g.taa.Dispatch(n); });
	};
	const auto depth = g.taa.depth, output = g.taa.output;
	alone(62);
	g.taa.depth = Tex(2560, 1440, kR16f, kDepthVa, kDepthTile);
	g.Play(63, "a depth image the profile does not know: nothing of frame 62 is left");
	g.taa.depth = depth;
	alone(64);
	g.taa.output = Tex(3840, 2160, static_cast<uint32_t>(output.Format()), kOutputVa);
	g.Play(65, "an output the exact inputs do not allow: nothing of frame 64 is left");
	g.taa.output = output;
	alone(66);
	Advance(600);
	g.taa.readable = false;
	g.Play(67, "tables that cannot be read, and no recent ones: nothing of frame 66 is left");
	g.taa.readable = true;
	g.Play(68, "itself again");
}
// The TAA's shader runs a second time in a frame, for another image: the last pass still gets the scene's depth and motion.
void CompositeTaaTwice() {
	CompositeGame g;
	TaaPass       other(1280, 720, 1280, 720);
	g.Start();
	g.Play(61, "one run");
	const auto twice = [&](uint64_t n, const char* what) {
		NextFrame();
		Step(FrameName(n, "TAA"), [&] { g.taa.Dispatch(n); });
		Step(FrameName(n, "the same shader for a smaller image") + what, [&] { other.Dispatch(n); });
		Step(FrameName(n, "composite"), [&] { g.draw.Draw(n); });
	};
	twice(62, "");
	other.depth = Tex(1280, 720, kR16f, kDepthVa, kDepthTile);
	twice(63, ", refused");
	CompositeGame small(1280, 720);
	small.Play(64, "the scene itself has another size for one frame");
	g.Play(65, "as large as before: the upscaler has missed a frame");
}
// A title with two last passes: the start waits until one of them was drawn, since the helper is told of its colours.
void CompositeNotDrawnYet() {
	CompositeGame  g;
	const uint64_t n = WarmUp([&](uint64_t f) { return g.taa.Dispatch(f); });
	Step(FrameName(n, "TAA, the check has passed"), [&] { g.taa.Dispatch(n); });
	NextFrame();
	Step(FrameName(61, "TAA, still no last pass"), [&] { g.taa.Dispatch(61); });
	g.Play(62, "the first last pass");
	g.Play(63, "the helper is asked for");
}
void CompositePassGoesMissing() { // (a menu without it, or the game now draws one that the profile does not know)
	CompositeGame g;
	g.Start();
	g.Play(61, "upscaled");
	for (uint64_t n = 62; n < 64; n++) {
		NextFrame();
		Unrecorded([&] { g.taa.Dispatch(n); });
	}
	NextFrame();
	Step(FrameName(64, "TAA, the third in a row without a last pass"), [&] { g.taa.Dispatch(64); });
	NextFrame();
	Step(FrameName(65, "TAA, the game keeps it now"), [&] { g.taa.Dispatch(65); });
	g.Play(66, "the last pass is back");
	g.Play(67, "upscaled again");
}
void CompositeComputeRing() {
	CompositeGame g;
	g.Start();
	g.Play(61, "upscaled");
	NextFrame();
	Step(FrameName(62, "TAA, on a compute ring"), [&] { g.taa.Dispatch(62, true); });
	Step(FrameName(62, "composite"), [&] { g.draw.Draw(62); });
	g.Play(63, "on the graphics ring again");
}
// The render size changes while the game runs: the route follows after 30 frames, the helper restarts.
void CompositeFollows() {
	CompositeGame g;
	g.Start();
	g.Play(61, "at the size of the start");
	CompositeGame small(1920, 1080);
	small.Play(62, "at another size: the game's TAA stays");
	for (uint64_t n = 63; n < 91; n++) {
		NextFrame();
		Unrecorded([&] {
			small.taa.Dispatch(n);
			small.draw.Draw(n);
		});
	}
	small.Play(91, "the 30th in a row: the route takes that size");
}
// The round of the game's jitters goes by both sizes, as they are when the frame is taken; the game's own TAA has its own again.
void CompositeJitterRound() {
	const auto told = [](const char* when) {
		Advance(600);
		Step(when, [] { NU::FallbackTick(); });
	};
	g_own_jitter_round = 8;
	CompositeGame g;
	told("before the upscaler runs");
	g.Start();
	told("it runs, and has taken no frame");
	g.Play(61, "the first one it takes");
	told("behind it");
	told("nothing new");
	FirstAnswered();
	CompositeGame small(1920, 1080);
	const auto    unrecorded = [&](uint64_t n) {
		NextFrame();
		Unrecorded([&] {
			small.taa.Dispatch(n);
			small.draw.Draw(n);
		});
	};
	for (uint64_t n = 62; n < 93; n++) unrecorded(n);
	Advance(1500);
	Step("the route has gone to another size: the worker lets the upscaler go", [] { Inside::WorkerLooksAtStop(); });
	unrecorded(93);
	Starts();
	told("it runs again, and has taken no frame");
	small.Play(94, "the first one of that size");
	told("behind it");
	Choose("the game's own upscaler", UpscalerKind::Game);
	told("behind it");
}
void CompositeFollowsAboveOutput() { // (an output of 1080 lines: an upscaler makes no picture smaller)
	CompositeGame g(1280, 720);
	g.Start();
	g.Play(61, "720 lines, upscaled to the output chosen");
	CompositeGame larger(2560, 1440);
	for (uint64_t n = 62; n < 91; n++) {
		NextFrame();
		Unrecorded([&] {
			larger.taa.Dispatch(n);
			larger.draw.Draw(n);
		});
	}
	larger.Play(91, "1440 lines for the 30th time: the route takes that size");
}
void CompositeOtherSize(void (*then)(CompositeGame&)) {
	CompositeGame g;
	g.Start();
	CompositeGame off(2500, 1400);
	off.Play(61, "a size that is no level");
	for (uint64_t n = 62; n < 180; n++) {
		NextFrame();
		Unrecorded([&] { off.taa.Dispatch(n); });
	}
	off.Play(180, "the 120th in a row: it is said");
	if (then != nullptr) then(off);
}
void CompositeOtherSizeKept() { CompositeOtherSize(nullptr); }
void CompositeOtherSizeChosen() {
	CompositeOtherSize([](CompositeGame& off) {
		Choose("another upscaler", UpscalerKind::Hlx);
		off.Play(181, "refused as before, but not said again at the first frame");
	});
}
// A composite whose globals and UI hang on one root, at a render size the mode table wrote before the start.
void CompositeRoots() {
	g_mode_table.status     = 1;
	g_mode_table.width      = 1920;
	g_mode_table.height     = 1080;
	g_mode_table.every_mode = true;
	CompositeGame g(1920, 1080);
	g.taa.exposure = 1.25f;
	g.Start();
	g.Play(61, "the first upscaled one");
	g.Play(62, "the next one");
}

// Two sizes written before the start, one for each of the game's display modes: the route follows the mode.
// A TAA that applies the exposure: the pass that adds the effects gets a copy of the raw scene that has it.
void CompositeEffectsExposed() {
	g_mode_table.status     = 1;
	g_mode_table.width      = 1920;
	g_mode_table.height     = 1080;
	g_mode_table.every_mode = true;
	CompositeGame g(1920, 1080);
	g.taa.exposure = 1.25f;
	g.Start();
	g.Play(61, "the first one with a helper");
	g.Play(62, "the next one");
	g.draw.has_effects = false;
	g.Play(63, "without that pass: the resolved scene, without jitter");
	CompositeGame hdr(1920, 1080, true);
	hdr.taa.exposure = 1.25f;
	hdr.Play(64, "the last pass for HDR");
}
void CompositeTwoSizes() {
	g_mode_table.status     = 1;
	g_mode_table.width      = 1920;
	g_mode_table.height     = 1080;
	g_mode_table.cin_width  = 2560;
	g_mode_table.cin_height = 1440;
	CompositeGame g(1920, 1080);
	g.Start();
	g.Play(61, "the first mode");
	CompositeGame other(2560, 1440);
	other.Play(62, "the other mode: the helper restarts");
}

// ---- A TAA that is a draw: replaced at the draw once the pass that reads it has shown its descriptor ----
struct RasterTaa {
	uint64_t output = kOutputVa;
	uint32_t w = 2560, h = 1440;
	// The scene's depth buffer, which the TAA does not name; whether a pass samples it; whether both are only seen by the scan of commands that run as the
	// game wrote them; and what is drawn between it and the TAA.
	uint64_t              depth_at = kDepthVa;
	bool                  sampled = true, scanned = false;
	std::function<void()> then_drawn;

	bool Frame(uint64_t n) {
		const auto&    p       = Inside::Profile();
		const Texture  color   = Tex(3840, 2160, kRgba16f, kColorVa), motion = Tex(3840, 2160, kRgba16f, kMotionVa);
		const uint64_t history = kHistoryVa + (n % 2) * 0x8000000u; // two that take turns
		const Texture  last    = Tex(3840, 2160, kRgba16f, kHistoryVa + ((n + 1) % 2) * 0x8000000u), result = Tex(3840, 2160, kRgba16f, output);
		const float    uv[2]   = {kJitter[n % 4][0] / static_cast<float>(w), kJitter[n % 4][1] / static_cast<float>(h)};
		const uint32_t size[2] = {w, h};
		ud.Put(p.taa->images.color, color);
		ud.Set(p.taa->draw_history.first_register, last.fields, 32);
		ud.Put(p.taa->images.motion, motion);
		ud.Put(p.taa->numbers.jitter, uv, 8);
		ud.Put(p.taa->numbers.render_size, size, 8);
		// a draw that writes depth, a pass that samples it, the TAA, and the pass that reads its result
		Depth(n);
		UserData reads;
		NU::TaaRasterCapture(ps, ud.r, ud.have, output);
		NU::Boundary at_draw, at_reader;
		const bool   drawn = Answer("inserts work at the draw", NU::TakeRasterBoundary(Packet(n, 1), ps, ud.r, ud.have, output, history, 3840, 2160, &at_draw));
		if (drawn) Show(at_draw);
		reads.Set(0, result.fields, 32);
		NU::TaaCapture(Packet(n, 2), reader, reads.r, reads.have, false);
		const bool read = Answer("inserts work at the pass that reads the result", NU::TakeBoundary(Packet(n, 2), reader, false, &at_reader));
		if (read) Show(at_reader);
		return drawn || read;
	}
	void Play(uint64_t n, const char* what) {
		NextFrame();
		Step(FrameName(n, what), [&] { Frame(n); });
	}
	void Start() {
		const uint64_t n = WarmUp([&](uint64_t f) { return Frame(f); });
		Step(FrameName(n, "the check has passed"), [&] { Frame(n); });
		Starts();
	}

private:
	void Depth(uint64_t n) const {
		const Texture         depth = Tex(3840, 2160, kR32f, depth_at, kDepthTile);
		std::vector<uint32_t> context(0x400), sh(0x400);
		if (scanned) { // (DB_DEPTH_SIZE_XY, DB_Z_INFO, DB_Z_READ_BASE, its high bits, DB_DEPTH_CONTROL)
			context[0x007] = 3839u | 2159u << 16u;
			context[0x010] = 3;
			context[0x014] = static_cast<uint32_t>(depth_at >> 8u);
			context[0x01c] = static_cast<uint32_t>(depth_at >> 40u);
			context[0x200] = 6;
			NU::PassthroughDepthNote(false, 0, context.data(), nullptr);
		} else {
			NU::NoteDepthTarget(depth_at, 3840, 2160, 3);
		}
		UserData samples;
		samples.Set(0, depth.fields, 32);
		std::copy_n(samples.r, 16, sh.data() + 0x240);
		if (sampled && scanned) NU::PassthroughDepthNote(true, other, nullptr, sh.data());
		if (sampled && !scanned) NU::TaaCapture(Packet(n, 0), other, samples.r, samples.have, false);
		if (then_drawn) then_drawn();
	}

	uint64_t ps     = Shader(2, Inside::Profile().taa->shader);
	uint64_t reader = Shader(3, Inside::Profile().taa->readers.at(0));
	uint64_t other  = Shader(6, 0x2222222222222222ull);
	UserData ud;
};
void Raster() {
	RasterTaa g;
	g.Start();
	g.Play(61, "replaced at the draw, its history kept current");
	g.Play(62, "the other history image");
	g.output = kOutputVa + 0x8000000u;
	g.Play(63, "a result image not seen before: replaced at its reader");
}
void RasterOneFrame() {
	RasterTaa g;
	g.Start();
	g.Play(61, "replaced at the draw");
}

// Which depth buffer the upscaler gets where the TAA reads none: the last one of its size, by the descriptor that a pass of the game samples it with.
void RasterDepth() {
	RasterTaa g;
	g.Start();
	g.then_drawn = [] { NU::NoteDepthTarget(kDepthVa + 0x10000000u, 2048, 2048, 3); };
	g.Play(61, "a shadow map is drawn after the scene's depth: it has another size");
	g.depth_at = kDepthVa + 0x20000000u;
	g.Play(62, "the scene's depth is in another buffer");
	g.depth_at = kDepthVa + 0x30000000u;
	g.sampled  = false;
	g.Play(63, "in a third one, which no pass has sampled: nobody knows how it is read, and the draw runs");
	g.sampled = true;
	g.Play(64, "that one is sampled");
	g.depth_at = kDepthVa + 0x40000000u;
	g.scanned  = true;
	g.Play(65, "a fourth one, seen by the scan of commands that run as the game wrote them");
}

void RasterStandIn() {
	RasterTaa g;
	Inside::GameMemoryLocated(508);
	g.Start();
	g.Play(61, "replaced at the draw");
	Choose("another output size", UpscalerKind::Fsr3, 1440);
	g.Play(62, "the helper restarts, and memory was lent: the draw runs all the same");
}

// ---- The picture without its UI, for frame generation ----
void ShowCopy(const char* call, bool made, const std::vector<uint32_t>& ib) {
	if (Answer(call, made)) Commands("commands", ib);
}
void UiFreeScene() { // the composite's scene, mirrored as the display shows it
	TaaPass       t(2560, 1440, 3840, 2160);
	CompositeDraw d(t, Inside::Profile().framegen.without_hud->composite, kRgba16f);
	t.Start();
	t.Play(61, "the game's own upscaler, with guides");
	Step("the composite of frame 61", [&] {
		d.scene = Tex(3840, 2160, kRgba16f, kSceneVa);
		d.Put();
		std::vector<uint32_t> ib;
		ShowCopy("copies the scene", NU::FgHudlessDraw(d.ps, d.ud.r, d.ud.have, ib), ib);
		ib.clear();
		ShowCopy("copies it again", NU::FgHudlessDraw(d.ps, d.ud.r, d.ud.have, ib), ib);
	});
}
namespace Hud = Picture::Adapters::Hud;
Hud::DisplayTarget Display(uint32_t format) {
	Hud::DisplayTarget d;
	d.base   = kDisplayVa;
	d.width  = 3840;
	d.height = 2160;
	d.tile   = 27;
	d.format = format;
	return d;
}
void UiFreeDisplay() { // the display, copied between the game's composite and its UI
	TaaPass t(2560, 1440, 2560, 1440);
	t.Start();
	t.Play(61, "the game's own upscaler, with guides");
	Step("after the composite of frame 61", [&] {
		std::vector<uint32_t> ib;
		ShowCopy("copies the display", NU::FgHudlessDisplayCopy(Display(Hud::kChannelLayout8888), ib), ib);
	});
	t.Play(62, "the next one");
	Step("after the composite of frame 62: a display it cannot copy", [&] {
		auto d = Display(Hud::kChannelLayout8888);
		d.dcc  = true;
		std::vector<uint32_t> ib;
		ShowCopy("copies the display", NU::FgHudlessDisplayCopy(d, ib), ib);
	});
}
// The game's last pass scales the upscaler's 1440 lines for the display, with a filter of its own: the picture without UI is the display after it.
void CompositeGuidesSmaller() {
	CompositeGame g;
	g.Start();
	g.Play(61, "the guide buffer is asked for");
	Starts();
	g.Play(62, "guides, and no copy of the upscaler's picture");
	Step("after the composite of frame 62", [&] {
		std::vector<uint32_t> ib;
		ShowCopy("copies the display", NU::FgHudlessDisplayWanted(g.draw.ps) && NU::FgHudlessDisplayCopy(Display(Hud::kChannelLayout8888), ib), ib);
	});
}
// The upscaler loses its memory in play: the game's TAA is one in place then, and gives frame generation its guides.
void CompositeWaitsWithGuides() {
	CompositeGame g;
	g.Start();
	g.Play(61, "guides and a picture without UI");
	Step("frame 1: answered", [] { Inside::FrameDone(1, true); });
	auto& session = NU::g_run.upscaler.Session();
	Step("the system runs short of memory", [&] { Line("  gives way: %s", YesNo(session.GiveWay(session.Now().generation))); });
	g.Play(62, "it is on its way out");
	Advance(2000);
	Step("the worker looks", [] { Inside::WorkerLooksAtStop(); });
	g.Play(63, "it waits for memory");
	Step("after the composite of frame 63, which has drawn the game's own scene", [&] {
		std::vector<uint32_t> ib;
		ShowCopy("copies the display", NU::FgHudlessDisplayCopy(Display(Hud::kChannelLayout8888), ib), ib);
	});
	g.Play(64, "the next one");
}
void UiFreeReplay() { // the composite drawn once with an empty UI, then the display copied
	RasterTaa      g;
	const uint64_t ps = Shader(4, Inside::Profile().framegen.without_hud->composite);
	g.Start();
	g.Play(61, "the game's own upscaler, with guides");
	Step("the composite of frame 61", [&] {
		UserData      ud;
		const Texture scene = Tex(3840, 2160, kRgba16f, kSceneVa), ui = Tex(3840, 2160, kRgba16f, kUiVa);
		ud.Set(0, scene.fields, 32);
		ud.Set(8, ui.fields, 32);
		std::vector<uint32_t> ib;
		uint32_t first = 0;
		auto     display = Display(Hud::kChannelLayout2101010);
		display.order    = Hud::kChannelOrderAlternate;
		ShowCopy("draws it with an empty UI", NU::FgHudlessReplayDraw(ps, display, ud.r, ud.have, ib, &first), ib);
		if (first != 8) Die("the translator would put other registers back than were set");
		ib.clear();
		ShowCopy("copies the display", NU::FgHudlessDisplayCopy(display, ib), ib);
	});
}
void UiFreeHdrWith(bool refused) { // the UI is blended into the scene before the last pass: a copy from before it, and the last pass drawn over that
	TaaPass        t(2560, 1440, 2560, 1440);
	const auto&    passes = *Inside::Profile().framegen.without_hud;
	const uint64_t blend = Shader(4, passes.hdr_hud_passes.at(0)), last = Shader(5, passes.hdr_composites.at(0));
	const Texture  target = Tex(3840, 2160, kR11g11b10f, kSceneVa | 0x300u), ui = Tex(3840, 2160, kRgba16f, kUiVa);
	NU::NoteTitleHdr(true);
	UserData       blend_ud, last_ud;
	const uint64_t blend_table = Block(0x100), last_table = Block(0x100);
	for (uint32_t i = 0; i < 24; i++) {
		Poke<uint32_t>(blend_table + i * 4u, 0x11110000u + i);
		Poke<uint32_t>(last_table + i * 4u, 0x22220000u + i);
	}
	Poke(blend_table + 0x20, ui);
	Poke(last_table + 0x10, target);
	blend_ud.Set(0, &blend_table, 8);
	last_ud.Set(0, &last_table, 8);
	auto draws = [&](uint64_t n, const char* what) {
		Step(FrameName(n, what), [&] {
			std::vector<uint32_t> ib;
			ShowCopy("copies the scene before the UI", NU::FgHdrUiSnapshot(blend, target.Base40(), 3840, 2160, 7, false, ib), ib);
			ib.clear();
			uint64_t base = 0;
			ShowCopy("draws the blend with an empty UI", NU::FgHdrUiBlendReplay(blend_ud.r, blend_ud.have, ib, &base), ib);
			if (base != 0) Line("  into 0x%llx", static_cast<unsigned long long>(base));
			ib.clear();
			const bool replayed = NU::FgHdrReplayDraw(last_ud.r, last_ud.have, ib);
			ShowCopy("draws the last pass over the copy", replayed, ib);
			ib.clear(); // (the translator copies after that draw, or after the game's own)
			const bool copies = replayed || NU::FgHudlessDisplayWanted(last);
			ShowCopy("copies the display", copies && NU::FgHudlessDisplayCopy(Display(Hud::kChannelLayout2101010), ib), ib);
		});
	};
	t.Start();
	t.Play(61, "the game's own upscaler, with guides");
	draws(61, "the last pass shows which image it reads");
	t.Play(62, "the next one");
	draws(62, "the copy's memory is asked for");
	if (Inside::UiCopyState() != 1) Die("no memory was asked for");
	if (refused) {
		Inside::UiCopyIsRefused();
		t.Play(63, "the next one");
		draws(63, "no picture without UI");
		MenuLooks();
		return;
	}
	Inside::UiCopyIsUp(3840u * 2304u * 4u);
	t.Play(63, "the next one");
	draws(63, "a picture without UI");
}

void UiFreeHdr() { UiFreeHdrWith(false); }
void UiFreeHdrNoMemory() { UiFreeHdrWith(true); }

void FramegenNeed() { // in HDR this title's picture without UI needs a copy of the scene
	Step("in SDR", Inside::FramegenNeed);
	NU::NoteTitleHdr(true);
	Step("in HDR", Inside::FramegenNeed);
}

// ---- PSSR packets ----
struct PssrGame {
	Libs::Graphics::Pssr::Request   r {};
	Libs::Graphics::Pssr::Extension e {};
	static void Put(uint32_t (&to)[8], const Texture& t) { std::memcpy(to, t.fields, 32); }

	PssrGame() {
		namespace P = Libs::Graphics::Pssr;
		Put(r.output, Tex(3840, 2160, kR11g11b10f, kOutputVa, 1));
		Images(2560, 1440);
		Render(1920, 1080);
		r.context         = 42;
		r.motion_scale[0] = r.motion_scale[1] = 1.0f;
		r.pre_exposure                        = 1.0f;
		r.flags                               = P::kReverseDepth;
		e.magic                               = P::ExtensionMagic;
		e.dwords                              = P::ExtensionDwords;
		e.source                              = static_cast<uint32_t>(P::Source::Mfsr2);
		e.title_flags                         = r.flags;
		e.present                             = P::kHasColorSpace | P::kHasDepthRange;
		e.depth_range[0]                      = 0.125f;
		e.depth_range[1]                      = 1024.0f;
		e.context_width                       = 3840;
		e.context_height                      = 2160;
		e.context_generation                  = 1;
	}
	void Images(uint32_t w, uint32_t h) {
		Put(r.input, Tex(w, h, kRgba16f, kColorVa));
		Put(r.depth, Tex(w, h, kR32f, kDepthVa, kDepthTile));
		Put(r.motion, Tex(w, h, kRg16f, kMotionVa));
	}
	void Render(uint32_t w, uint32_t h) { // the part of the images a frame fills
		r.width  = w;
		r.height = h;
	}
	bool Send(uint64_t n, bool compute_ring = false, bool cond_exec = false) {
		r.jitter[0]   = kJitter[n % 4][0];
		r.jitter[1]   = kJitter[n % 4][1];
		e.dispatch_id = static_cast<uint32_t>(100 + n);
		uint32_t body[Libs::Graphics::Pssr::PacketBodyV2];
		std::memcpy(body, &r, sizeof(r));
		std::memcpy(body + Libs::Graphics::Pssr::RequestDwords, &e, sizeof(e));
		NU::Boundary b;
		const bool   taken = Answer("writes the output", NU::PssrPacket(Packet(n), body, std::size(body), compute_ring, cond_exec, true, &b));
		if (taken) Show(b);
		return taken;
	}
	void Play(uint64_t n, const char* what, bool compute_ring = false, bool cond_exec = false) {
		NextFrame();
		Step("packet " + std::to_string(n) + ": " + what, [&] { Send(n, compute_ring, cond_exec); });
	}
	void Start() {
		NU::PreparePssr();
		Play(1, "the first one asks for the start");
		Starts();
		NU::OutputComplete(1, true);
	}
};
void Pssr() {
	PssrGame g;
	g.Start();
	g.Play(2, "upscaled");
	g.Play(3, "the next one");
	Step("packet 2: the helper has answered", [] { Inside::FrameDone(2, true); });
	Step("packet 2: its output has been read", [] { NU::OutputComplete(2, true); });
	Step("packet 3: the helper has failed", [] { Inside::FrameDone(3, false); });
	Step("packet 3: it is not known whether its output has been read", [] { NU::OutputComplete(3, false); });
}
void PssrOneFrame() {
	PssrGame g;
	g.Start();
	g.Play(2, "the first one with a helper");
}
void PssrMenu() { // what the player is told on this route, not on the one of the game's TAA
	PssrGame g;
	MenuLooks();
	g.Start();
	MenuLooks();
	g.Play(2, "the first one with a helper");
	MenuLooks();
	Choose("the game's own upscaler: there is none", UpscalerKind::Game);
	Step("plain scaling for eight seconds", [&] {
		for (uint64_t n = 3; n < 520; n++) {
			NextFrame();
			Unrecorded([&] { g.Play(n, ""); });
		}
	});
	MenuLooks();
}
void PssrOwn() {
	PssrGame g;
	NU::PreparePssr();
	g.Play(1, "the game's own upscaler is chosen: there is none, plain scaling");
	g.Play(2, "the next one");
}
void PssrLinear() {
	PssrGame g;
	g.Play(1, "before the control page is there");
	NU::PreparePssr();
	g.Play(2, "plain scaling is asked for");
	g.Play(3, "the next one");
}
void PssrRefused() {
	PssrGame g;
	g.Start();
	g.r.motion_scale[0] = 0.0f;
	g.Play(2, "a motion scale of 0: outside the contract");
	g.r.motion_scale[0] = 1.0f;
	g.Play(3, "inside a conditional range", false, true);
	g.Play(4, "on a compute ring", true);
	g.r.flags = g.e.title_flags = Libs::Graphics::Pssr::kReverseDepth | Libs::Graphics::Pssr::kAutoExposure;
	g.Play(5, "other flags than the helper was laid out for");
	g.Play(6, "the helper is on its way out");
}
void PssrLayout() {
	PssrGame g;
	g.Start();
	g.Play(2, "upscaled");
	Step("the helper has begun its history", [] { Inside::HistoryBegun(); });
	g.r.flags = g.e.title_flags = Libs::Graphics::Pssr::kReverseDepth | Libs::Graphics::Pssr::kAutoExposure;
	g.Play(3, "other flags than the helper was laid out for: it starts again, with a new history");
}
void PssrNetworkSize() { // (Fsr3NetworkSize: there is no way of the game's own here)
	PssrGame g;
	g.Start();
	Step("the start's trial", [] { Inside::NetworkIsFor({1920, 1080}, {3840, 2160}); });
	g.Play(2, "in the network's size");
	Step("built for another", [] { Inside::NetworkIsFor({1600, 900}, {3840, 2160}); });
	g.Play(3, "in another: plain scaling");
	g.Play(4, "while it is built");
	Step("built", [] { Inside::NetworkIsFor({1920, 1080}, {3840, 2160}); });
	g.Play(5, "in the network's size");
}
void PssrBusy() {
	PssrGame g;
	g.Start();
	g.Play(2, "upscaled, its output never said to be read");
	for (uint64_t n = 3; n < 66; n++) {
		NextFrame();
		Unrecorded([&] {
			g.Send(n);
			NU::OutputComplete(n, true);
			Inside::FrameDone(n, true);
		});
	}
	g.Play(66, "its slot is still taken: nothing is written");
	Step("packet 2: its output has been read", [] { NU::OutputComplete(2, true); });
	g.Play(67, "the slot is free");
}
void PssrMemory() {
	const auto roomy = g_memory;
	g_memory.available = 700;
	g_memory.gpu       = 13500;
	PssrGame g;
	NU::PreparePssr();
	g.Play(1, "the first one asks for the start");
	Starts(); // (and there is no room)
	g.Play(2, "it waits for memory: plain scaling");
	g_memory = roomy;
	g.Play(3, "there is room now, but not for long enough");
	NextFrame();
	MenuLooks(); // (which reads no file)
	auto& session = NU::g_run.upscaler.Session();
	Step("the watch has seen enough of it", [&] { Line("  may start: %s", YesNo(session.RoomAgain(session.Now().generation))); });
	g.Play(4, "the next one asks for the start");
}
void PssrGivesWay() { // for lack of memory: plain scaling, and the player reads that it waits
	PssrGame g;
	g.Start();
	g.Play(2, "upscaled");
	Inside::FrameDone(2, true);
	NU::OutputComplete(2, true);
	auto&          session = NU::g_run.upscaler.Session();
	const uint32_t run     = session.Now().generation;
	Step("the system runs short of memory", [&] { Line("  gives way: %s", YesNo(session.GiveWay(run))); });
	g.Play(3, "it is on its way out");
	Advance(2000);
	Step("the worker looks", [] { Inside::WorkerLooksAtStop(); });
	g.Play(4, "it waits for memory");
	MenuLooks();
	Step("there is room again", [&] { Line("  may start: %s", YesNo(session.RoomAgain(run))); });
	g.Play(5, "the next one asks for the start");
	MenuLooks();
}
// The upscaler has lost its memory, and frame generation runs beside plain scaling.
void PssrWaitsWithGuides() {
	PssrGame g;
	g.Start();
	g.Play(2, "upscaled, with guides");
	Inside::FrameDone(2, true);
	NU::OutputComplete(2, true);
	auto& session = NU::g_run.upscaler.Session();
	Step("the system runs short of memory", [&] { Line("  gives way: %s", YesNo(session.GiveWay(session.Now().generation))); });
	g.Play(3, "it is on its way out");
	Advance(2000);
	Step("the worker looks", [] { Inside::WorkerLooksAtStop(); });
	g.Play(4, "it waits for memory: plain scaling, with guides that begin a history");
	g.Play(5, "the next one follows it");
}
void PssrOutside() {
	PssrGame g;
	NU::PreparePssr();
	g.Play(1, "no Pro mode and no base console session: nothing is written");
}
void PssrUnknown() {
	PssrGame g;
	NU::PreparePssr();
	g.Play(1, "Pro mode, and packets that the profile does not call known: nothing is written");
	MenuLooks();
}
void PssrFrameGenChoice() {
	PssrGame g;
	NU::PreparePssr();
	g.Play(1, "a frame generation this route does not take: plain scaling");
}
void PssrGuides() {
	PssrGame       g;
	const uint64_t scene = Shader(7, Inside::Profile().pssr.scene_pass.shader_hash), table = Block(), constants = Block();
	Poke(table + Inside::Profile().pssr.scene_pass.constants, constants);
	g.Start();
	g.Play(2, "the guide buffer is asked for");
	Starts();
	float m[16] {}; // the scene pass's projection: the packet's planes and its jitter
	m[0]  = 0.84375f;
	m[5]  = 1.5f;
	m[8]  = kJitter[3][0] / -960.0f;
	m[9]  = kJitter[3][1] / 540.0f;
	m[10] = 0.125f / 1023.875f;
	m[11] = -1.0f;
	m[14] = 128.0f / 1023.875f;
	std::memcpy(reinterpret_cast<void*>(constants + 64), m, sizeof(m));
	NU::PssrObserveDispatch(scene, table);
	g.Play(3, "with guides, the camera from the scene's projection");
	g.Play(4, "no projection seen since");
	Inside::HelperMotionLines(540);
	g.Play(5, "the motion does not fit: plain scaling, the guides are given up");
}
void PssrBridges() { // compressed colour for a network that wants display colours, and the shadow repair
	PssrGame g;
	PssrGame::Put(g.r.exposure, Tex(1, 1, kRgba32f, kExposureVa, 1));
	g.Start();
	g.Play(2, "compressed on the way in, expanded on the way out");
	Step("packet 2: read, exposure 1", [] {
		Inside::ExposureOfFrameIs(2, 1.0f);
		NU::OutputComplete(2, true);
	});
	g.Play(3, "the next one");
	Step("packet 3: read, exposure 8: a jump", [] {
		Inside::ExposureOfFrameIs(3, 8.0f);
		NU::OutputComplete(3, true);
	});
	PssrGame::Put(g.r.exposure, Texture {});
	g.Play(4, "no exposure image");
}
// The base console's PSSR: the loader has let the title in.
Loader::PssrUnlock::Session& LetIn() {
	static Loader::PssrUnlock::Session s {};
	setenv("KYTY_TITLE_PROFILES_DIR", KYTY_GOLDEN_PROFILES, 1);
	s.title    = Loader::PssrUnlock::Find(g_title_id.c_str(), g_app_ver.c_str());
	s.render_w = 1920;
	s.render_h = 1080;
	if (s.title == nullptr) Die("the loader does not know this title");
	Loader::PssrUnlock::g_active.store(&s);
	return s;
}
// A game with FSR 3 of its own and a way to PSSR: the menu's first look needs the settings before the game's FSR 3 has shown whose profile it is.
void SettingsLoadedOnce() {
	static Loader::PssrUnlock::Session s {};
	setenv("KYTY_TITLE_PROFILES_DIR", KYTY_GOLDEN_PROFILES, 1);
	s.title = Loader::PssrUnlock::Find("PPSA38500", "01.002.001");
	Loader::PssrUnlock::g_active.store(&s);
	Fsr3Game   g;
	const auto framegen = [] { Line("  frame generation: %s", NU::FrameGenName(NU::FrameGen())); };
	MenuLooks();
	Step("the player turns frame generation off", [&] {
		framegen();
		NU::SetFrameGen(NU::FrameGenMode::Off);
		framegen();
	});
	g.Play(1, "the game's FSR 3 shows that the profile is its");
	Step("what is chosen now", framegen);
}
// The same in a title's first menus, before its FSR 3 has shown that the profile is its: MAKO FG, which needs none, is on already, and the row with it.
void SettingsBeforeTheStart() {
	Fsr3Game   g;
	const auto framegen = [] { Line("  frame generation: %s", NU::FrameGenName(NU::FrameGen())); };
	Step("the player turns frame generation off", [&] {
		framegen();
		NU::SetFrameGen(NU::FrameGenMode::Off);
		framegen();
	});
	g.Play(2, "the game's FSR 3 shows that the profile is its, and the settings are loaded");
	Step("what is chosen now", framegen);
}
void PssrBase() {
	LetIn();
	PssrGame g;
	g.Images(1920, 1080);
	PssrGame::Put(g.r.output, Tex(3840, 2160, kRgba16f, kOutputVa));
	PssrGame::Put(g.r.exposure, Tex(1, 1, kRgba32f, kExposureVa, 1));
	g.Start();
	g.Play(2, "upscaled");
}
// The game's own PSSR calls are the way, and are opened after the menu's first looks: no word of a missing profile before, and none after.
void NoProfilePssrLater() {
	for (int i = 0; i < 2; i++) MenuLooks();
	(void)LetIn();
	Loader::PssrUnlock::g_answered.store(true);
	MenuLooks();
}
void NoProfilePssrClosed() { // the loader finds another code than it knows: then it is said
	MenuLooks();
	Loader::PssrUnlock::g_answered.store(true);
	MenuLooks();
}
struct PssrGameWithoutFarPlane: PssrGame {
	PssrGameWithoutFarPlane() {
		LetIn().max_render = [](uint32_t* w, uint32_t* h) { *w = 2560, *h = 1440; };
		e.depth_range[0]   = 10.0f;
		e.depth_range[1]   = std::numeric_limits<float>::infinity();
		e.issues           = Libs::Graphics::Pssr::kNonFiniteDepthRange;
	}
};
void PssrGuidesInfinite() {
	PssrGameWithoutFarPlane g;
	g.Start();
	g.Play(2, "the guide buffer is asked for");
	Starts();
	g.Play(3, "with guides");
	const uint32_t depth = NU::FgDepthFlags();
	Line("  the generators are told that the depth is inverted: %s, without a far plane: %s", YesNo((depth & Picture::Adapters::kDepthInverted) != 0),
	     YesNo((depth & Picture::Adapters::kDepthInfinite) != 0));
}
void PssrBaseDynamic() {
	PssrGameWithoutFarPlane g;
	g.Start();
	g.Play(2, "upscaled, no far plane, no profile");
	g.Render(1600, 900);
	g.Play(3, "the game's dynamic resolution has gone down");
	g.Images(3840, 2160);
	g.Render(2880, 1620);
	g.Play(4, "larger than the helper was laid out for");
}

void PssrOpensLater() {
	MenuLooks();
	LetIn();
	MenuLooks();
	PssrGame g;
	g.Start();
	g.Play(2, "the helper's picture is stretched to the game's output");
}

// ---- A buffer that is translated a second time, or not at all ----
// The translator throws the first translation away: the second meets the game's frames as the first did, writes the same, and nothing of the first is owed.
template <class F>
void Thrown(uint64_t n, F translate) {
	Step(FrameName(n, "translated, and the translation is refused"), [&] {
		NU::Translation t;
		Unrecorded(translate);
	});
}
template <class F>
void Accepted(uint64_t n, const char* what, F translate) {
	Step(FrameName(n, what), [&] {
		NU::Translation t;
		translate();
		t.Translated();
		t.Accept();
	});
	Step("the buffer is through", [] { NU::BufferEnds(); });
}
template <class F>
void Dropped(uint64_t n, F translate) {
	Thrown(n, translate);
	Step("the buffer is through: Kyty's command processor runs it", [] { NU::BufferEnds(); });
}
void AgainFsr3() {
	Fsr3Game   g;
	uint64_t   n     = 60;
	const auto frame = [&] { g.Translate(n); };
	const auto next  = [&] {
		NextFrame();
		g.Record(++n);
	};
	g.Start(508);
	next(), Thrown(n, frame), Accepted(n, "once more", frame);
	next(), Dropped(n, frame);
	next(), Accepted(n, "the upscaler has missed one", frame);
	next(), Accepted(n, "the next one", frame);
	g.passes           = {0, 4, 5, 7, 8}; // sharpening, which is not in the profile, while the game's FSR 3 has no memory: its last pass is dropped both times
	const auto refused = [&] { g.Translate(n), g.Skips(n, 4); };
	next(), Thrown(n, refused), Accepted(n, "refused itself, once more", refused);
}
void AgainTaa() {
	TaaPass    t(2560, 1440, 3840, 2160);
	uint64_t   n     = 60;
	const auto frame = [&] { t.Dispatch(n); };
	const auto next  = [&] { NextFrame(), n++; };
	t.Start();
	next(), Accepted(n, "upscaled", frame);
	next(), Thrown(n, frame);
	Advance(2); // (the time of its first run counts, and its jitter)
	Accepted(n, "once more", frame);
	next(), Dropped(n, frame);
	next(), Accepted(n, "the upscaler has missed one", frame);
}
void AgainComposite() {
	CompositeGame g;
	uint64_t      n     = 60;
	const auto    taa   = [&] { g.taa.Dispatch(n); };
	const auto    pass  = [&] { g.draw.Draw(n); };
	const auto    waits = [] {
		Step("whom a stop would wait for", [] {
			const auto last = [](Picture::Upscale::ImageWork work) { return static_cast<unsigned long long>(Inside::LastNoted(work)); };
			Line("  the last pass of frame %llu, the early copies of TAA run %llu", last(Picture::Upscale::ImageWork::Frame), last(Picture::Upscale::ImageWork::EarlyCopies));
		});
	};
	const auto    both  = [&] { taa(), pass(); };
	const auto    next  = [&] { NextFrame(), n++; };
	g.Start();
	Unrecorded([&] { next(), both(); });
	Starts(); // (the guide buffer)
	next(), Accepted(n, "upscaled", both);
	next(), Thrown(n, both), waits();
	Advance(2);
	Accepted(n, "once more, TAA and last pass", both), waits();
	next(), Accepted(n, "the TAA in a buffer of its own", taa);
	Thrown(n, pass);
	Accepted(n, "the last pass once more", pass);
	next(), Accepted(n, "the TAA", taa);
	Dropped(n, pass);
	next(), Accepted(n, "the upscaler has missed one", both);
}
void AgainPssr() {
	PssrGame   g;
	uint64_t   n     = 1;
	const auto frame = [&] { g.Send(n); };
	const auto next  = [&] { NextFrame(), n++; };
	g.Start();
	next(), Accepted(n, "upscaled", frame);
	next(), Thrown(n, frame), Accepted(n, "once more", frame);
	next(), Dropped(n, frame);
	next(), Accepted(n, "the upscaler has missed one", frame);
	Choose("the game's own upscaler", UpscalerKind::Game);
	next(), Thrown(n, frame), Accepted(n, "plain scaling, once more", frame);
}

// ---- A stop waits for the frames that use the helper's images ----
void WorkerLooks(const char* when) {
	Step(std::string("the worker looks: ") + when, [] {
		Inside::WorkerLooksAtStop();
		Line("  the helper is gone: %s", YesNo(Inside::HelperState() == 0));
	});
}
void StopWaitsForFrame() {
	Fsr3Game g;
	g.Start();
	g.Play(61, "handed to the helper");
	Choose("the game's own upscaler", UpscalerKind::Game);
	Advance(2000);
	WorkerLooks("the frame is in flight");
	Inside::FrameDone(61, true);
	Advance(500);
	WorkerLooks("half a second after its release");
	Advance(1000);
	WorkerLooks("a second and a half after it");
}
void StopWaitsForReader() {
	PssrGame g;
	g.Start();
	g.Play(2, "handed to the helper");
	Choose("the game's own upscaler", UpscalerKind::Game);
	Inside::FrameDone(2, true);
	Advance(2000);
	WorkerLooks("released, its output not read yet");
	NU::OutputComplete(2, true);
	WorkerLooks("its output has been read");
}
void StopWaitsForEarlyCopies() {
	CompositeGame g;
	g.Start();
	Advance(5000);
	Step(FrameName(61, "TAA: copies into the helper's images, no gate"), [&] { g.taa.Dispatch(61); });
	Choose("the game's own upscaler", UpscalerKind::Game);
	Advance(500);
	WorkerLooks("half a second after the copies");
	Advance(1000);
	WorkerLooks("a second and a half after them");
}

// ---- The cases ----
using Env = std::vector<std::string>; // (@profiles: beta/title-profiles; @old: the same, as an older Kyty had them)
struct Title {
	const char *id, *version;
};
struct Case {
	const char* name;
	const char* what;
	Title       title;
	Env         env;
	void (*run)();
	bool pro_mode = false, calibration_later = false;
};
Env With(Env a, const Env& b) {
	a.insert(a.end(), b.begin(), b.end());
	return a;
}

const std::vector<Case>& Cases() {
	static const std::vector<Case> cases = [] {
		const Title own_fsr3 = {"PPSA26344", "02.002.000"}, table = {"PPSA38500", "01.002.001"}, roots = {"PPSA01341", "01.007.000"},
		            velocity = {"PPSA10112", "01.000.001"}, later = {"PPSA03671", "01.001.005"}, draw = {"PPSA21564", "01.019.000"},
		            engine = {"PPSA07631", "01.005.002"};
		// (the first word of each environment is the title's: its profile, and the plan its render size was started with)
		const Env o      = {"KYTY_UPSCALER_PROFILE=@profiles/PPSA26344-02.002.000-0c5377bb5fa7.json"};
		const Env t      = {"KYTY_UPSCALER_PROFILE=@profiles/PPSA38500-01.002.001-4a8b2d1dc72d.json"};
		const Env r      = {"KYTY_UPSCALER_PROFILE=@profiles/PPSA01341-01.007.000-d499226cdc4b.json"};
		const Env v      = {"KYTY_UPSCALER_PROFILE=@profiles/PPSA10112-01.000.001-2b83640bf4e1.json"};
		const Env l      = {"KYTY_UPSCALER_PROFILE=@profiles/PPSA03671-01.001.005-3f15c99ec93a.json"};
		const Env d      = {"KYTY_UPSCALER_PROFILE=@profiles/PPSA21564-01.019.000-869427fee21b.json"};
		const Env planned = With(t, {"KYTY_UPSCALE_PRESET=quality", "KYTY_RENDER_PRESET_PATCH=@profiles/PPSA38500-01.002.001-render-quality.json"});
		const Env packets = With(t, {"KYTY_NATIVE_PSSR=hlx-hdr"});
		const Env old     = {"KYTY_UPSCALER_PROFILE=@old/PPSA38500-01.002.001-4a8b2d1dc72d.json",
		                     "KYTY_UPSCALER_CALIBRATION=@profiles/PPSA38500-01.002.001-4a8b2d1dc72d.calibration.json"};
		const Env fsr3 = {"KYTY_UPSCALER=fsr3"}, guides = {"KYTY_FRAMEGEN=fsr3"}, at_1440 = {"KYTY_UPSCALE_OUTPUT=1440"}, at_1080 = {"KYTY_UPSCALE_OUTPUT=1080"};
		const Env full = {"KYTY_UPSCALER_FIT=0"}; // images for the largest size, where they would grow or start again for the frames of a case
		const Env chosen = With(fsr3, {"KYTY_UPSCALE_PRESET=quality"});
		// a helper that is there already
		const Env fsr4 = {"KYTY_UPSCALER=hlx_fsr4", "KYTY_HLX_SOCKET=/nowhere/helper.sock"}, dlss = {"KYTY_UPSCALER=hlx_dlss_e", fsr4[1]};
		return std::vector<Case> {
		    {"pssr", "accepted, answered, failed, not known to be read", table, With(packets, fsr3), Pssr, true},
		    {"pssr_output_1440", "an output of 1440 lines, stretched", table, With(With(planned, {"KYTY_NATIVE_PSSR=hlx-hdr"}), With(fsr3, at_1440)),
		     PssrOneFrame, true},
		    {"pssr_output_1440_no_plan", "the same setting without a render preset plan", table, With(packets, With(fsr3, at_1440)), PssrOneFrame, true},
		    {"pssr_output_1080", "an output of 1080 lines, stretched", table, With(packets, With(fsr3, at_1080)), PssrOneFrame, true},
		    {"pssr_menu", "what the menu says of the route in Pro mode", table, With(packets, fsr3), PssrMenu, true},
		    {"pssr_plain", "the game's own upscaler chosen", table, packets, PssrOwn, true},
		    {"pssr_linear", "plain scaling as a mode of its own", table, With(t, With(fsr3, {"KYTY_NATIVE_PSSR=linear"})), PssrLinear, true},
		    {"pssr_refused", "outside the contract, unsafe places, another layout", table, With(packets, fsr3), PssrRefused, true},
		    {"pssr_layout", "another layout begins a new history", table, With(packets, fsr3), PssrLayout, true},
		    {"pssr_network_size", "an upscaler whose network is for one size", table, With(packets, dlss), PssrNetworkSize, true},
		    {"pssr_busy", "a slot whose output was never read", table, With(packets, fsr3), PssrBusy, true},
		    {"pssr_memory", "no room for the upscaler", table, With(packets, fsr3), PssrMemory, true},
		    {"pssr_gives_way", "the upscaler loses its memory in play", table, With(packets, fsr3), PssrGivesWay, true},
		    {"pssr_waits_guides", "the upscaler loses its memory in play, with frame generation", table, With(packets, With(fsr3, guides)), PssrWaitsWithGuides, true},
		    {"pssr_settings", "a frame generation the route does not take", table, With(packets, With(fsr3, {"KYTY_FRAMEGEN=mako", "KYTY_MAKO_FG_VARIANT=program"})), PssrFrameGenChoice, true},
		    {"pssr_outside", "the route asked for where it does not exist", table, With(packets, fsr3), PssrOutside},
		    {"pssr_old_profile", "Pro mode with a profile from an older Kyty", table, With(old, With(fsr3, {"KYTY_NATIVE_PSSR=hlx-hdr"})), PssrUnknown, true},
		    {"pssr_guides", "with frame generation", table, With(packets, With(fsr3, guides)), PssrGuides, true},
		    {"pssr_guides_infinite", "with frame generation, a camera without a far plane, no profile", engine,
		     With({"KYTY_NATIVE_PSSR=hlx-hdr"}, With(fsr3, guides)), PssrGuidesInfinite},
		    {"pssr_bridges", "colour compression and shadow repair", table,
		     With(packets, With(dlss, {"KYTY_PSSR_TONEMAP_BRIDGE=1", "KYTY_PSSR_CB_SIL=1"})), PssrBridges, true},
		    {"pssr_base", "the base console's PSSR, the render size set by the loader", table, With(packets, fsr3), PssrBase},
		    {"pssr_base_dynamic", "the base console's PSSR, the title's own dynamic resolution, no profile", engine,
		     With({"KYTY_NATIVE_PSSR=hlx-hdr"}, fsr3), PssrBaseDynamic},
		    {"pssr_base_opens_later", "the menu has looked before the loader let the title in; an output of 1440 lines", table,
		     With(packets, With(fsr3, at_1440)), PssrOpensLater},

		    {"settings_once", "what the player has changed is not taken back", own_fsr3, With(o, With(fsr3, With(guides, {"KYTY_NATIVE_PSSR=hlx-hdr"}))),
		     SettingsLoadedOnce},
		    {"settings_chosen_before", "nor what he has changed before they are loaded", own_fsr3, With(o, With(fsr3, {"KYTY_FRAMEGEN=mako"})), SettingsBeforeTheStart},
		    {"fsr3", "the game's FSR 3 replaced", own_fsr3, With(o, chosen), Fsr3Accepted},
		    {"fsr3_full_size", "the same with images for the largest size", own_fsr3, With(o, With(chosen, full)), Fsr3Accepted},
		    {"fsr3_network_size", "an upscaler whose network is for one size", own_fsr3, With(o, With(chosen, dlss)), Fsr3NetworkSize},
		    {"fsr3_dump", "the same, and a dump", own_fsr3, With(o, With(chosen, {"KYTY_NATIVE_UPSCALER_DUMP_COUNT=1", "KYTY_NATIVE_UPSCALER_DUMP_EVERY=2"})), Fsr3Dump},
		    {"fsr3_dynamic", "the same at the game's own dynamic resolution", own_fsr3, With(o, fsr3), Fsr3Accepted},
		    {"fsr3_scale", "a Scale of the mode's best size, from the start", own_fsr3, With(o, With(fsr3, {"KYTY_RENDER_RESOLUTION=scale:75"})), Fsr3ScaleAtStart},
		    {"fsr3_scale_in_play", "a Scale chosen while the upscaler runs, and graphics modes that allow less", own_fsr3, With(o, chosen), Fsr3ScaleInPlay},
		    {"fsr3_guides", "with frame generation", own_fsr3, With(o, With(chosen, guides)), Fsr3Guides},
		    {"fsr3_guides_only", "frame generation beside the game's FSR 3", own_fsr3, With(o, guides), Fsr3GuidesOnly},
		    {"fsr3_guides_recycled", "more frames than guide sets", own_fsr3, With(o, guides), Fsr3GuidesRecycled},
		    {"flips", "which frame a flip shows", own_fsr3, With(o, guides), Flips},
		    {"fsr3_stand_in", "the game's FSR 3 has no memory", own_fsr3, With(o, chosen), Fsr3StandIn},
		    {"fsr3_stand_in_guides", "the same with frame generation", own_fsr3, With(o, With(chosen, guides)), Fsr3StandIn},
		    {"fsr3_refused", "frames that are not what the profile says, and the game's FSR 3 has no memory", own_fsr3, With(o, With(chosen, guides)), Fsr3Refused},
		    {"fsr3_misfit", "an image that does not fit is seen at the first job", own_fsr3, With(o, chosen), Fsr3Misfit},
		    {"fsr3_misfit_guides", "the same with frame generation", own_fsr3, With(o, With(chosen, guides)), Fsr3MisfitGuides},
		    {"fsr3_misfit_stand_in", "an image does not fit, and the game's FSR 3 has no memory", own_fsr3, With(o, chosen), Fsr3MisfitStandIn},
		    {"fsr3_misfit_lasts", "no frame fits: the player is told", own_fsr3, With(o, With(chosen, full)), Fsr3MisfitLasts},
		    {"fsr3_output_1440", "an output of 1440 lines, stretched", own_fsr3, With(o, With(chosen, at_1440)), Fsr3Scaled},
		    {"fsr3_output_1080", "an output of 1080 lines, stretched", own_fsr3, With(o, With(chosen, at_1080)), Fsr3Scaled},
		    {"fsr3_fitted", "images that grow", own_fsr3, With(o, fsr3), Fsr3Fitted},
		    {"fsr3_fit_between", "a frame that fits among those that do not", own_fsr3, With(o, fsr3), Fsr3FitBetween},

		    {"taa_same_size", "no scaling, motion rebuilt", velocity, With(v, fsr3), TaaSameSize},
		    {"taa_scaled_output", "stretched to the output", velocity, With(v, With(fsr3, full)), TaaScaledOutput},
		    {"taa_output_1440", "a TAA that writes 1440 lines, and 1440 lines asked for", roots, With(r, With(fsr3, at_1440)),
		     TaaOwnSmallerOutput},
		    {"taa_exposure", "the TAA's exposure applied", roots, With(r, fsr3), TaaExposure},
		    {"taa_exposure_scaled_output", "exposure and stretching", roots, With(r, With(fsr3, full)), TaaExposureScaledOutput},
		    {"taa_guides", "with frame generation", roots, With(r, With(fsr3, guides)), TaaGuides},
		    {"taa_compute_ring", "on a compute ring", roots, With(r, fsr3), TaaComputeRing},
		    {"taa_refused", "frames that are not what the profile says", roots, With(r, fsr3), TaaRefused},
		    {"taa_idle", "the upscaler runs and gets no frames", roots, With(r, fsr3), TaaIdle},
		    {"taa_later_pass", "the result written by a later pass, view depth", later, With(l, fsr3), TaaLaterPass},
		    {"taa_calibrating", "a TAA still being measured", table, With(t, With(fsr3, {"KYTY_UPSCALER_CALIBRATION=/nowhere/none.json"})), TaaCalibrating},

		    {"composite", "the TAA replaced by a copy, the upscaler at the composite", table, With(planned, fsr4), Composite},
		    {"composite_effects_off", "the glow made from the raw scene, as before", table, With(planned, With(fsr4, {"KYTY_UPSCALER_EFFECTS_FROM_TAA=0"})), Composite},
		    {"composite_effects_refused", "the pass that adds the effects is not as known", table, With(planned, fsr3), CompositeEffectsRefused},
		    {"composite_network_size", "an upscaler whose network is for one size", table, With(planned, dlss), CompositeNetworkSize},
		    {"composite_hdr", "the same in HDR", table, With(planned, fsr3), CompositeHdr},
		    {"composite_variant", "SDR, then HDR", table, With(planned, fsr3), CompositeVariant},
		    {"composite_stops_meanwhile", "the upscaler is stopped under the last pass", table, With(planned, With(fsr3, guides)), CompositeStopsMeanwhile},
		    {"composite_unread", "guest memory that cannot be read for a while", table, With(planned, fsr3), CompositeUnread},
		    {"composite_guides", "with frame generation", table, With(planned, With(fsr3, guides)), CompositeGuides},
		    {"composite_guides_1440", "with frame generation, the helper's picture at 1440 lines", table, With(planned, With(fsr3, With(guides, at_1440))), CompositeGuidesSmaller},
		    {"composite_waits_guides", "the upscaler loses its memory in play, with frame generation", table, With(planned, With(fsr3, guides)), CompositeWaitsWithGuides},
		    {"composite_guides_between", "a frame with guides alone among upscaled ones", table, With(planned, With(fsr3, guides)), CompositeGuidesBetween},
		    {"composite_turns", "turns with the game's own upscaler", table, With(planned, With(fsr3, With(guides, {"KYTY_NATIVE_UPSCALER_AB=0.02"}))),
		     CompositeTurns},
		    {"composite_not_drawn_yet", "the start waits for the first last pass", table, With(planned, fsr3), CompositeNotDrawnYet},
		    {"composite_pass_missing", "the last pass is not drawn any more for a while", table, With(planned, fsr3), CompositePassGoesMissing},
		    {"composite_calibrating", "a TAA whose measurement ends while the game runs", table, With(planned, With(fsr3, guides)), CompositeCalibrating, false, true},
		    {"composite_compute_ring", "a TAA on a compute ring", table, With(planned, fsr3), CompositeComputeRing},
		    {"composite_hdr_guides", "HDR with frame generation", table, With(planned, With(fsr3, guides)), CompositeHdrGuides},
		    {"composite_output_1440", "the helper's picture at 1440 lines", table, With(planned, With(fsr3, at_1440)), CompositeOneFrame},
		    {"composite_output_1080", "720 lines rendered, the helper's picture at 1080", table,
		     With(With(t, {"KYTY_UPSCALE_PRESET=ultra_performance", "KYTY_RENDER_PRESET_PATCH=@profiles/PPSA38500-01.002.001-render-ultra_performance.json"}),
		          With(fsr3, at_1080)), CompositeFollowsAboveOutput},
		    {"composite_output_below_render", "1080 lines asked for where 1440 are rendered: 4K stays", table, With(planned, With(fsr3, at_1080)), CompositeOneFrame},
		    {"composite_no_early_guides", "depth and motion not copied at the TAA: refused", table, With(planned, With(fsr3, {"KYTY_HLX_EARLY_GUIDES=0"})),
		     CompositeOneFrame},
		    {"composite_late_guides", "the same where it is allowed: copied at the composite", table,
		     With(planned, With(fsr3, {"KYTY_HLX_EARLY_GUIDES=0", "KYTY_UPSCALER_EXACT_INPUTS=0"})), CompositeOneFrame},
		    {"composite_loose_inputs", "no mask, no camera, looser checks", table, With(planned, With(fsr3, {"KYTY_UPSCALER_EXACT_INPUTS=0"})), CompositeOneFrame},
		    {"composite_keep_taa", "the game's TAA always kept", table, With(planned, With(fsr3, {"KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1"})), CompositeOneFrame},
		    {"composite_keep_taa_flag", "the game's own flag keeps its TAA", table, With(planned, fsr3), CompositeKeepFlag},
		    {"composite_keep_taa_pass", "a pass that needs the game's TAA", table, With(planned, With(fsr3, {"KYTY_UPSCALER_KEEP_TAA_HASHES=1"})),
		     CompositeKeepPass},
		    {"composite_keep_taa_held", "how long one run of that pass counts", table, With(planned, With(fsr3, {"KYTY_UPSCALER_KEEP_TAA_HASHES=1"})),
		     CompositeKeepHeld},
		    {"composite_glints", "both filters against bright points", table, With(planned, With(fsr3, {"KYTY_HLX_GLINT_RANK=2", "KYTY_HLX_DESPECKLE=2"})),
		     CompositeOneFrame},
		    {"composite_raw_scene", "no filter", table, With(planned, With(fsr3, {"KYTY_HLX_DESPECKLE=0"})), CompositeOneFrame},
		    {"composite_refused", "scenes that are not what the profile says", table, With(planned, fsr3), CompositeRefused},
		    {"composite_taa_refused", "a last pass that does not come, then a TAA that is not taken", table, With(planned, fsr3), CompositeTaaRefused},
		    {"composite_taa_twice", "the TAA runs for another image as well", table, With(planned, fsr3), CompositeTaaTwice},
		    {"composite_follows", "another render size while the game runs", table, With(planned, fsr3), CompositeFollows},
		    {"composite_jitter_round", "the round of the game's jitters, by both sizes", table, With(planned, fsr3), CompositeJitterRound},
		    {"composite_jitter_round_1440", "the same, the helper's picture at 1440 lines", table, With(planned, With(fsr3, at_1440)), CompositeJitterRound},
		    {"composite_other_size", "a render size the route never takes", table, With(planned, fsr3), CompositeOtherSizeKept},
		    {"composite_other_size_chosen", "the same, and the player takes another upscaler", table, With(planned, fsr3), CompositeOtherSizeChosen},
		    {"composite_old_profile", "a profile from an older Kyty: no mask, no camera, looser checks", table,
		     With(With(old, {planned[1], planned[2]}), fsr3), CompositeOldProfile},
		    {"composite_roots", "a composite read through a root of pointers", roots, With(r, With(fsr3, {"KYTY_UPSCALER_RR_COMPOSITE=1"})), CompositeRoots},
		    {"composite_effects_exposed", "the TAA applies an exposure, and the glow is made from its result", roots, With(r, With(fsr3, {"KYTY_UPSCALER_RR_COMPOSITE=1"})), CompositeEffectsExposed},
		    {"composite_two_sizes", "the render size follows the display mode", roots, With(r, With(fsr3, {"KYTY_UPSCALER_RR_COMPOSITE=1"})), CompositeTwoSizes},

		    {"raster", "a TAA that is a draw", draw, With(d, fsr3), Raster},
		    {"raster_output_1440", "an output of 1440 lines, stretched", draw,
		     With(d, With(With(chosen, at_1440), {"KYTY_RENDER_PRESET_PATCH=@profiles/PPSA21564-render-quality.json"})), RasterOneFrame},
		    {"raster_guides", "with frame generation", draw, With(d, With(fsr3, guides)), RasterOneFrame},
		    {"raster_depth", "which depth buffer is the scene's", draw, With(d, fsr3), RasterDepth},
		    {"raster_stand_in", "while memory of the game's is lent", draw, With(d, fsr3), RasterStandIn},

		    {"ui_free_scene", "a picture without UI from the composite's scene", roots, With(r, guides), UiFreeScene},
		    {"ui_free_display", "from the display", table, With(t, guides), UiFreeDisplay},
		    {"ui_free_replay", "from the composite drawn with an empty UI", draw, With(d, guides), UiFreeReplay},
		    {"ui_free_hdr", "in HDR, where the UI comes before the last pass", table, With(t, guides), UiFreeHdr},
		    {"ui_free_hdr_no_memory", "there is no memory for the copy: the player is told", table, With(t, guides), UiFreeHdrNoMemory},

		    {"framegen_gives_way", "the upscaler takes its memory first", own_fsr3, With(o, With(chosen, guides)), FramegenGivesWay},
		    {"framegen_unusable", "frames that cannot be read", own_fsr3, With(o, With(chosen, guides)), FramegenUnusable},
		    {"framegen_need", "what frame generation asks for", table, With(t, With(guides, {"KYTY_FRAMEGEN_WORKING_HEIGHT=1080"})), FramegenNeed},

		    {"again_fsr3", "a refused translation with the game's FSR 3", own_fsr3, With(o, With(chosen, guides)), AgainFsr3},
		    {"again_taa", "the same with a TAA in place", roots, With(r, fsr3), AgainTaa},
		    {"again_composite", "the same with the upscaler at the last pass", table, With(planned, With(fsr3, With(guides, {"KYTY_HLX_DEFER_FREE=1"}))), AgainComposite},
		    {"again_pssr", "the same with PSSR's packets", table, With(packets, fsr3), AgainPssr, true},
		    {"stop_frame", "a stop waits for a frame in flight", own_fsr3, With(o, chosen), StopWaitsForFrame},
		    {"stop_reader", "a stop waits until the output has been read", table, With(packets, fsr3), StopWaitsForReader, true},
		    {"stop_early_copies", "a stop waits for copies without a gate", table, With(planned, fsr3), StopWaitsForEarlyCopies},

		    {"no_profile", "a title without a profile, with an upscaler and frame generation asked for", own_fsr3, With(fsr3, guides), NoProfile},
		    {"no_profile_pssr_later", "PSSR is the way, opened after the menu's first looks", {"PPSA07631", "01.005.002"}, With(fsr3, {"KYTY_PSSR_BASE=1"}), NoProfilePssrLater},
		    {"no_profile_pssr_closed", "the same, and the loader does not open it", {"PPSA07631", "01.005.002"}, With(fsr3, {"KYTY_PSSR_BASE=1"}), NoProfilePssrClosed},
		    {"no_profile_no_title", "the same for a game without a title id", {"", ""}, fsr3, NoProfile},
		    {"profile_of_other", "an executable the profile is not for", own_fsr3, With(o, With(fsr3, guides)), ProfileOfOtherVersion},
		    {"output_without_size", "an output of 1440 lines where nothing fixes the render size", velocity, With(v, With(fsr3, at_1440)), OutputUnused},
		    {"output_without_size_table", "the same where the player can fix the size at any time", own_fsr3, With(o, With(fsr3, at_1440)), Fsr3OwnSize},
		    {"output_with_size", "the same with the render size set before the start", table, With(planned, With(fsr3, at_1440)), MenuLooksOnce},
		    {"output_of_engine", "the same where the engine takes the output size itself", velocity, With(v, With(fsr3, at_1440)), EngineTakesOutput},
		    {"output_game_upscaler", "the same with the game's own upscaler, then one of Kyty's", velocity, With(v, at_1440), KytyUpscalerInPlay},
		    {"probe", "the inputs copied out", own_fsr3, With(o, {"KYTY_NATIVE_UPSCALER=probe"}), TestMode},
		    {"roundtrip", "the output copied out and back", own_fsr3, With(o, {"KYTY_NATIVE_UPSCALER=roundtrip"}), TestMode},
		    {"passthrough", "the colour written as the output", own_fsr3, With(o, {"KYTY_NATIVE_UPSCALER=passthrough"}), TestMode},
		};
	}();
	return cases;
}

// ---- One case in this process ----
[[noreturn]] void RunCase(const Case& c, int out) {
	g_title_id = c.title.id;
	g_app_ver  = c.title.version;
	g_pro_mode = c.pro_mode;
	g_calibration_later = c.calibration_later;
	Line("%s: %s", c.name, c.what);
	Line("title %s %s%s", c.title.id, c.title.version, g_pro_mode ? ", Pro mode" : "");
	for (const auto& e: c.env) Line("  %s", e.c_str());
	MakeWorld();
	c.run();
	for (size_t at = 0; (at = g_text.find(KYTY_GOLDEN_PROFILES, at)) != std::string::npos;) g_text.replace(at, std::strlen(KYTY_GOLDEN_PROFILES), "@profiles");
	for (size_t at = 0; at < g_text.size();) {
		const ssize_t n = ::write(out, g_text.data() + at, g_text.size() - at);
		if (n <= 0) Die("the text cannot be written: %s", std::strerror(errno));
		at += static_cast<size_t>(n);
	}
	std::_Exit(0);
}

// ---- All cases, each in its own process ----
std::string ReadAll(int fd) {
	std::string text;
	char        b[65536];
	for (ssize_t n; (n = ::pread(fd, b, sizeof(b), static_cast<off_t>(text.size()))) > 0;) text.append(b, static_cast<size_t>(n));
	return text;
}
// A profile of beta/title-profiles as it was before schema_version 3, in a file of its own.
std::string OldProfile(const std::string& name) {
	std::ifstream  in(std::string(KYTY_GOLDEN_PROFILES) + "/" + name);
	nlohmann::json file = nlohmann::json::parse(in);
	auto&          runtime = file["runtime"];
	auto&          taa     = runtime["taa"];
	file["schema_version"] = 2;
	for (const char* newer: {"pssr", "framegen_depth"}) runtime.erase(newer);
	for (const char* newer: {"exact_inputs", "draw_history", "jitter_order"}) taa.erase(newer);
	if (taa.contains("hudless")) {
		for (const char* newer: {"ui", "hdr_ui_table"}) taa["hudless"].erase(newer);
	}
	std::string path = "/tmp/picture-golden-XXXXXX";
	const int   fd   = ::mkstemp(path.data());
	if (fd >= 0) ::close(fd);
	std::ofstream(path) << file.dump();
	return path;
}
bool Spawn(const Case& c, std::string* text, std::string* said) {
	const int         out = ::memfd_create("text", 0), err = ::memfd_create("said", 0);
	const std::string number = std::to_string(out);
	Env               env    = c.env;
	std::string       old;
	for (auto& e: env) {
		if (const size_t at = e.find("@old/"); at != std::string::npos) {
			old = OldProfile(e.substr(at + 5));
			e.replace(at, std::string::npos, old);
		}
		if (const size_t at = e.find("@profiles"); at != std::string::npos) e.replace(at, 9, KYTY_GOLDEN_PROFILES);
	}
	if (std::none_of(env.begin(), env.end(), [](const std::string& e) { return e.starts_with("KYTY_QSSR="); })) env.push_back("KYTY_QSSR=0"); // (whatever it is without a word)
	if (const char* path = std::getenv("LD_LIBRARY_PATH")) env.push_back(std::string("LD_LIBRARY_PATH=") + path);
	std::vector<char*> argv, envp;
	for (const char* a: {"picture_golden_tests", "--child", c.name, number.c_str()}) argv.push_back(const_cast<char*>(a));
	for (auto& e: env) envp.push_back(e.data());
	argv.push_back(nullptr);
	envp.push_back(nullptr);
	std::fflush(stdout);
	const pid_t pid = ::fork();
	if (pid == 0) {
		::dup2(err, STDOUT_FILENO);
		::dup2(err, STDERR_FILENO);
		::alarm(60);
		::execve("/proc/self/exe", argv.data(), envp.data());
		std::_Exit(127);
	}
	int status = -1;
	while (pid > 0 && ::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
	if (!old.empty()) ::unlink(old.c_str());
	*text = ReadAll(out);
	*said = ReadAll(err);
	::close(out);
	::close(err);
	if (pid > 0 && WIFSIGNALED(status)) *said += "\nended by signal " + std::to_string(WTERMSIG(status)) + (WTERMSIG(status) == SIGALRM ? " (60 s)" : "") + "\n";
	return pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::vector<std::string> Lines(const std::string& text) {
	std::vector<std::string> v;
	std::istringstream       in(text);
	for (std::string l; std::getline(in, l);) v.push_back(l);
	return v;
}
// The lines that differ, each group under the step it is in.
void PrintDifference(const std::string& stored, const std::string& now) {
	const auto a = Lines(stored), b = Lines(now);
	size_t     from = 0, ae = a.size(), be = b.size();
	while (from < ae && from < be && a[from] == b[from]) from++;
	while (ae > from && be > from && a[ae - 1] == b[be - 1]) ae--, be--;
	const size_t n = ae - from, m = be - from;
	// longest common subsequence of what is left (a file has some hundred lines)
	std::vector<uint32_t> len((n + 1) * (m + 1), 0);
	auto                  at = [&](size_t i, size_t j) -> uint32_t& { return len[i * (m + 1) + j]; };
	for (size_t i = n; i-- > 0;) {
		for (size_t j = m; j-- > 0;) at(i, j) = a[from + i] == b[from + j] ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
	}
	std::string step = "(before the first step)", told;
	auto        look = [&](const std::string& line) {
		if (!line.empty() && line[0] == '[') step = line;
	};
	for (size_t i = 0; i < from; i++) look(a[i]);
	unsigned shown = 0, differ = 0;
	auto     print = [&](char sign, const std::string& line) {
		differ++;
		if (shown >= 60) return;
		if (told != step) std::printf("    %s\n", step.c_str());
		told = step;
		shown++;
		std::printf("    %c %s\n", sign, line.substr(0, 400).c_str());
	};
	for (size_t i = 0, j = 0; i < n || j < m;) {
		if (i < n && j < m && a[from + i] == b[from + j]) {
			look(a[from + i]);
			i++, j++;
		} else if (i < n && (j == m || at(i + 1, j) >= at(i, j + 1))) {
			print('-', a[from + i++]);
		} else {
			print('+', b[from + j++]);
		}
	}
	if (differ > shown) std::printf("    ... and %u more lines\n", differ - shown);
}

int RunAll(const std::vector<std::string>& wanted, bool write) {
	namespace fs = std::filesystem;
	const fs::path  folder = KYTY_GOLDEN_DIR;
	unsigned        ran = 0, failed = 0;
	std::error_code ec;
	if (write) fs::create_directories(folder, ec);
	for (const auto& w: wanted) {
		if (std::none_of(Cases().begin(), Cases().end(), [&](const Case& c) { return w == c.name; })) {
			std::printf("no case %s (--list)\n", w.c_str());
			return 2;
		}
	}
	for (const auto& c: Cases()) {
		if (!wanted.empty() && std::find(wanted.begin(), wanted.end(), c.name) == wanted.end()) continue;
		ran++;
		const fs::path file = folder / (std::string(c.name) + ".txt");
		std::string    text, said;
		if (!Spawn(c, &text, &said)) {
			failed++;
			std::printf("FAILED %s: the case did not end\n%s\n", c.name, said.substr(said.size() > 6000 ? said.size() - 6000 : 0).c_str());
			continue;
		}
		if (write) {
			std::ofstream out(file, std::ios::binary);
			out << text;
			out.close();
			if (!out) {
				failed++;
				std::printf("FAILED %s: %s cannot be written\n", c.name, file.c_str());
			}
			continue;
		}
		std::ifstream in(file, std::ios::binary);
		if (!in.is_open()) {
			failed++;
			std::printf("FAILED %s: no %s (--write makes it)\n", c.name, file.c_str());
			continue;
		}
		const std::string stored((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if (stored != text) {
			failed++;
			std::printf("FAILED %s (%s): - %s, + now\n", c.name, c.what, file.c_str());
			PrintDifference(stored, text);
		}
	}
	if (wanted.empty()) { // a file nothing is compared with
		for (const auto& e: fs::directory_iterator(folder, ec)) {
			const std::string stem = e.path().stem().string();
			if (std::none_of(Cases().begin(), Cases().end(), [&](const Case& c) { return stem == c.name; })) {
				failed++;
				std::printf("FAILED %s: no such case\n", e.path().c_str());
			}
		}
	}
	std::printf("PictureGoldenTests: %u cases %s, %u failed\n", ran, write ? "written" : "compared", failed);
	return failed == 0 ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
	std::vector<std::string> args(argv + 1, argv + argc), wanted;
	if (args.size() == 3 && args[0] == "--child") {
		for (const auto& c: Cases()) {
			if (args[1] == c.name) RunCase(c, std::atoi(args[2].c_str()));
		}
		std::_Exit(4);
	}
	bool write = false;
	for (const auto& a: args) {
		if (a == "--list") {
			for (const auto& c: Cases()) std::printf("%-28s %s\n", c.name, c.what);
			return 0;
		}
		if (a == "--write") {
			write = true;
		} else {
			wanted.push_back(a);
		}
	}
	const int answer = RunAll(wanted, write);
	std::fflush(stdout);
	std::_Exit(answer);
}
