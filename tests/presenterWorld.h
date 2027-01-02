// The presenter's side of frame generation (graphics/presentation/window/frameGen*) in a world without a GPU: the pool, the scheduler and the
// generators are fakes that remember what they were asked, and check at every step what must hold whatever happens. For one source file of a test
// program, which plays the game and the display.
#pragma once
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/picture/base/base.h"
#include "common/childLauncher.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/helixSwitches.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/fsr3/generator.h"
#include "graphics/picture/framegen/helix/generator.h"
#include "graphics/picture/framegen/helix/moments.h"
#include "graphics/picture/framegen/lsfg/generator.h"
#include "graphics/picture/framegen/xefg/generator.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/picture/run/present.h"
#include "graphics/presentation/earlyFrame.h"
#include "graphics/presentation/displayVblank.h"
#include "graphics/presentation/heldFlips.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/presentLoop.h"
#include "graphics/presentation/vrr.h"
#include "graphics/presentation/window/frameGenPresenter.h"
#include "graphics/presentation/window/handedQueue.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE
using namespace Libs::Graphics;
using Frame = Presenter::Frame;
using Picture::FrameGen::Choice;
using Picture::FrameGen::Grant;
using Picture::FrameGen::Maker;
using Picture::FrameGen::PaceMode;
using Picture::FrameGen::PaceSettings;
using Picture::FrameGen::Trouble;

namespace {
std::string g_case;
int         g_seed = 0;
[[noreturn]] void Fail(const char* file, int line, const char* what) {
	std::printf("%s:%d: %s, seed %d: failed: %s\n", file, line, g_case.c_str(), g_seed, what);
	std::exit(1);
}
#define CHECK(CONDITION) ((CONDITION) ? void() : Fail(__FILE_NAME__, __LINE__, #CONDITION))

Picture::FrameGen::Errands g_errands {[] {}}; // (these generators leave none)

// All that the presenter's code touches.
struct World {
	double                              now = 1000;
	std::mt19937                        random {1};
	std::vector<std::unique_ptr<Frame>> frames;
	std::vector<const Frame*>           recorded; // those that the commands of the next submission use
	std::map<const Frame*, uint64_t>    used;     // the last submission that uses a frame
	std::set<const Frame*>              waited;   // those that the next submission waits for (Frame::WhenMade)
	std::set<uint64_t>                  named;    // the submissions that it names (CommandScheduler::Needs)
	bool                                names = false; // it waits for those alone
	static inline int                   behind = 0; // of all cases: frames that something had touched before
	std::vector<Frame*>                 free;
	uint64_t                            serial = 0, tick = 0;
	std::map<uint64_t, double>          done; // when the GPU has finished a submission
	std::array<Presenter::Layer, 2>     layers {};

	Grant    grant; // the stage's, as the presenter may read it
	uint32_t grants     = 0;
	int      generators = 0, made = 0, refuse = 0 /* percent of the frames a generator refuses */;
	bool     held = false, revoked = false; // revoked: the grant ends between being read and a generator being made
	int      rooms = 0;                     // how often that changed
	bool     menu  = false;                 // Kyty's menu is open
	FrameGenHost::Room told = FrameGenHost::Room::There; // ... and what it is
	double   work = 0;                      // how long the game's last frame took, as FrameGen::NoteGameFrame has it
	double   vblank = 0;                    // between two of the title's vblanks, in seconds (FrameGenHost::vblank)
	double   hold = 0;                      // how long each of the game's frames has to stand, in seconds (FrameGenHost::hold)
	int      holds = 0;                     // how often that changed
	int finished = 0; // times the presenter was told that a generated picture is done
	bool     room = true;                   // what the player was told: the display has refreshes for a second picture
	bool     ended = false;                 // MAKO FG's generator, by itself
	bool     ready = true;                  // MAKO FG's generator is there, not still starting
	bool     no_first = false;              // MAKO FG's generator does not take the first frame of a pair that follows no other
	int      losses = 0;                    // how often the stage was told
	Picture::FrameGen::Ended ends = Picture::FrameGen::Ended::ForGood, lost = Picture::FrameGen::Ended::ForGood; // how it ended; what the stage was told
	Picture::FrameGen::Trouble broke {};    // why nothing comes, as the stage is told
	int      spare_frames = 0;              // how often the pool was told that frame generation has begun, and not that it has ended
	std::vector<Picture::Size> sizes;       // of the shown frames, as the stage is told
	Picture::Size              largest;     // that it has room for; 0 x 0: any
	std::set<int> sets; // the guides that somebody has
	int           next_set = 0, resets = 0;
	uint64_t      last_boundary = 0; // of the last pair a generator got

	std::vector<uint64_t> shown; // serials, in the order they reached the screen; a generated one is not in it
	int                   shown_generated = 0;
	static inline int     marked_generated = 0, unmarked = 0; // of all cases
	std::set<uint64_t>    generated;
	std::vector<float>    phases; // of the pictures generated at the dynamic cadence

	// What the display gets, when somebody looks at it (`screen`).
	struct Handed {
		uint64_t serial    = 0;
		bool     hdr = false;
		bool     generated = false, ahead = false; // ahead: its image was drawn before its time
		double   at = 0, ready = 0, shown = 0;     // handed over; done on the GPU too; on a screen that shows all it gets, in order
	};
	struct Screen { // in seconds; without a shortest frame and a refresh nobody looks
		double shortest = 0;             // with VRR: it shows a picture when it is there, but each for so long at least
		double refresh  = 0, phase = 0;  // at a fixed rate: a vblank at `phase`, and one every `refresh`
		bool   newest   = false;         // when it can show another one it takes the newest there is (mailbox), and nobody waits for it; else all in order (FIFO)
		static constexpr double kTakes = 0.002; // a picture has to be there so long before a vblank

		[[nodiscard]] bool   On() const { return shortest > 0 || refresh > 0; }
		// When a picture that is there at `ready` can be on it, the one before it since `before`.
		[[nodiscard]] double Shows(double ready, double before) const {
			if (refresh <= 0) return std::max(ready, before + shortest);
			const auto vblank = [this](double t) { return phase + std::ceil((t - phase) / refresh - 1e-6) * refresh; };
			return std::max(vblank(ready + kTakes), vblank(before + 0.5 * refresh));
		}
	};
	Screen              screen;
	double              latency = -1, swing = 0; // from a submission to its end (below 0: any), and so much more for every second one
	double              drawing = 0.0006;        // seconds that the present thread needs for a picture whose image is not drawn yet
	uint64_t            submissions = 0;
	double              drawing_hdr = 0.0006;    // ... that is HDR
	double              another     = 0.15;      // and that needs the swapchain made anew, which a change between the two does
	bool                hdr         = false;     // the swapchain is
	std::vector<Handed> handed;
	std::map<uint64_t, double> content; // of each picture by its number: which of the game's frames it shows, in between for a generated one
	std::map<uint64_t, uint32_t> kinds;     // the flags of each of the game's frames, by its number among them
	bool                       fresh = false; // FSR 3 was told to start over
	int                        restarts = 0, repeated = 0; // how often it was; pictures handed over a second time
	int                        mixed = 0; // pictures made between two of different kinds
	double                     pair_from = 0, pair_to = 0; // the two that the generator has
	void                       Made(double phase) { // (the pool's last one)
		content[serial] = pair_from + phase * (pair_to - pair_from);
		mixed += kinds[static_cast<uint64_t>(pair_from)] != kinds[static_cast<uint64_t>(pair_to)] ? 1 : 0;
	}
	std::map<uint64_t, double> taken; // when the flip of each of the game's frames was, by its number among them
	uint64_t            pictures  = 0;     // handed over
	double              on_screen = 0;     // which of the game's frames the last one shows, in between for a generated one
	int                 back      = 0;     // how often that went back
	bool                no_output = false; // FSR 3 makes none
	uint64_t            ahead   = 0; // the frame whose image is drawn already
	bool                helix     = false; // HelixSR's generator is there: a program of its own makes the pictures
	double              program   = 0.006; // seconds it needs for one
	int                 asked = 0, copied = 0, waits = 0; // pictures asked of it, and put into a frame; how often the present thread stood still for it
	int                 ends_at = 0; // the picture that it ends at; 0: none
	bool                recording = false; // a command buffer is open
	bool                own = false;       // the presenter has a queue of its own, and FSR 3 and MAKO FG are made for it

	bool Chance(int percent) { return static_cast<int>(random() % 100) < percent; }
	void Allow(const Choice& c) { grant = c.maker == Maker::None ? Grant {} : Grant {c, ++grants, &g_errands}; }
};
World g;
alignas(64) char g_scheduler[sizeof(CommandScheduler)], g_command[sizeof(CommandBuffer)], g_pool[sizeof(FramePool)]; // (named, never looked into but for CommandScheduler::OwnQueue: Begin)
FramePool&       Pool() { return reinterpret_cast<FramePool&>(g_pool); }

// A picture goes to the display: that takes the present thread a moment, more when its image is still to be drawn, and it waits for an image while
// two are still to be shown.
void HandOver(const Frame& f) {
	World::Handed h {.serial = f.serial, .hdr = f.IsHdr(), .generated = g.generated.contains(f.serial), .ahead = std::exchange(g.ahead, 0) == f.serial};
	g.repeated += !g.handed.empty() && g.handed.back().serial == f.serial ? 1 : 0;
	if (!g.screen.newest && g.handed.size() >= 2) g.now = std::max(g.now, g.handed[g.handed.size() - 2].shown);
	const auto work = g.done.find(f.present_tick);
	if (f.IsHdr() != g.hdr) {
		g.hdr = f.IsHdr();
		g.now += g.another;
		h.ahead = false; // (what was drawn ahead went with the old one)
	}
	g.now += h.ahead ? 0.0001 : f.IsHdr() ? g.drawing_hdr : g.drawing;
	h.at    = g.now;
	h.ready = std::max(g.now + (h.ahead ? 0 : 0.0004), h.generated && work != g.done.end() ? work->second : 0);
	h.shown = g.handed.empty() ? g.screen.Shows(h.ready, 0) : g.screen.Shows(h.ready, g.handed.back().shown);
	g.handed.push_back(h);
}
void Show() { // the layers reach the display
	g.pictures++;
	if (g.screen.On()) HandOver(*g.layers[0].frame);
	for (auto& layer: g.layers) {
		if (layer.frame == nullptr) continue;
		CHECK(layer.frame->busy && layer.frame->coming == 0); // (what is not made yet is not drawn)
		layer.frame->present_tick = ++g.tick;
		g.done[g.tick]            = g.now + 0.001;
	}
	const uint64_t serial = g.layers[0].frame->serial;
	if (const auto c = g.content.find(serial); c != g.content.end()) {
		if (c->second < g.on_screen - 1e-6) g.back++; // an older moment of the game than the one before
		g.on_screen = c->second;
		const FkatMark& mark = g.layers[0].frame->mark; // (KYTY_FKAT: what the picture says of itself is what it shows)
		CHECK(mark.IsGenerated() == (mark.Is() && g.generated.contains(serial)));
		if (mark.Is()) {
			const double before = mark.IsGenerated() ? 1.0 - static_cast<double>(mark.phase) : 0;
			const auto   is     = [&](double apart) { return std::abs(mark.frame - apart * before - c->second) < 1e-3; };
			CHECK(is(mark.before) || is(1)); // (the made-up generators at 2x take the frame before for the earlier one, also when they never got it)
			g.marked_generated += mark.IsGenerated() ? 1 : 0;
		} else {
			CHECK(g.generated.contains(serial)); // (only one whose earlier frame the generator had from before the marks began, or from before it refused)
			g.unmarked++;
		}
	}
	if (g.generated.contains(serial)) {
		g.shown_generated++;
	} else if (g.shown.empty() || g.shown.back() != serial) {
		CHECK(g.shown.empty() || g.shown.back() < serial); // the game's frames in their order
		g.shown.push_back(serial);
	}
}
bool GuidesOf(Picture::Run::FgFrame* out, uint64_t boundary) {
	if (boundary == 0 || g.Chance(g.refuse)) return false;
	out->set = g.next_set++;
	out->seq = boundary;
	g.sets.insert(out->set);
	return true;
}
void Read(int set) { // the generator has it, and gives it back
	if (set >= 0) CHECK(g.sets.erase(set) == 1);
}
} // namespace

// ---- The stage and the front ----
namespace Picture::Run {
FrameGenMode FrameGen() { return g.grant.choice.maker == Maker::None ? FrameGenMode::Off : FrameGenMode::Fsr3; }
bool         FrameGenRuns() { return g.grant.choice.maker != Maker::None; }
Grant        FgAllowed() { return g.grant; }
bool         FgHold(const Grant& grant) {
	CHECK(!g.held && g.generators == 0); // the one before is gone, all of it
	return g.held = grant == g.grant && !g.revoked;
}
void FgLetGo() {
	CHECK(g.held && g.generators == 0);
	g.held = false;
}
void     FgWorked() {}
void     FgWorks() {}
void     FgBroke(Picture::FrameGen::Trouble why) { g.broke = why; }
void     FgUnusable(Picture::FrameGen::Unfit what) { g.broke = TroubleOf(what); }
Picture::FrameGen::Hud::Wish FgHudMoves() { return Picture::FrameGen::Hud::Wish::Off; }
void     FgLost(const Grant& grant, Picture::FrameGen::Ended how) {
	CHECK(g.generators == 1);
	if (grant != g.grant) return;
	g.losses++;
	g.lost  = how;
	g.grant = {};
}
void     FgScreenIs(Picture::Size) {}
void     FgFramesAre(Picture::Size size) {
	g.sizes.push_back(size);
	if (g.largest != Picture::Size {} && size.w > g.largest.w) g.grant = {};
}
bool     FgHasHudless() { return false; }
uint32_t FgDepthFlags() { return 0; }
int      FgBufferFd(uint64_t*, uint64_t*) { return -1; }
bool     FgTake(uint64_t, FgFrame*, uint64_t) { return false; }
void     FgRelease(int set) { CHECK(g.sets.erase(set) == 1); }
} // namespace Picture::Run
namespace Libs::Graphics::MakoModel {
std::string HostPath() { return "/host"; }
std::string HostPackage() { return "/package"; }
} // namespace Libs::Graphics::MakoModel

void Common::DbgExitIfHandler(char const* what, char const* file, int line) { Fail(file, line, what); }

// ---- The pool: an object goes round and comes back as another frame ----
Frame* FramePool::Acquire(vk::Extent2D, vk::Format) {
	if (g.free.empty()) {
		g.frames.push_back(std::make_unique<Frame>());
		g.free.push_back(g.frames.back().get());
	}
	Frame* f = g.free.back();
	g.free.pop_back();
	f->busy   = true;
	f->serial = ++g.serial;
	f->mark   = {};
	g.generated.insert(f->serial); // (until the game's side says that it is one of its own)
	return f;
}
void FramePool::Release(Frame* f) {
	CHECK(f->busy && f->coming == 0); // (nobody will write into it)
	CHECK(!g.used.contains(f) || f->present_tick >= g.used[f]); // (the pool hands it out again once that submission is done)
	f->busy = false;
	g.free.insert(g.free.begin() + static_cast<std::ptrdiff_t>(g.random() % (g.free.size() + 1)), f);
}
void FramePool::FrameGenBegan() { g.spare_frames++; }
void FramePool::FrameGenEnded() { g.spare_frames--; }
void Frame::Configure(GraphicContext&, vk::Extent2D e, vk::Format format) {
	image.extent = vk::Extent3D(e.width, e.height, 1);
	image.format = format;
	image.usage  = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage;
}
void Frame::Transit(vk::CommandBuffer, vk::ImageLayout, vk::AccessFlags2) {
	CHECK(busy);
	g.recorded.push_back(this);
}
void Frame::EnsureView(GraphicContext&) {}
void Frame::WhenMade(CommandScheduler&) const { g.waited.insert(this); }

// ---- The scheduler: a submission is done a while after it was made ----
CommandBuffer&    CommandScheduler::BeginCommand(bool graphics, Behind behind) {
	CHECK(graphics == (!g.helix && !g.own)); // (what blits, and FSR 3 and MAKO FG where they are not made for the own queue)
	CHECK((behind == Behind::Named) == graphics); // (whose own images both queues use waits for all: it would have to name them, too)
	CHECK(!std::exchange(g.recording, true));
	g.names = behind == Behind::Named;
	g.named.clear();
	return reinterpret_cast<CommandBuffer&>(g_command);
}
vk::CommandBuffer CommandBuffer::Handle() const { return vk::CommandBuffer(reinterpret_cast<VkCommandBuffer>(0x77)); }
uint64_t          CommandScheduler::Submit(SubmitInfo) {
	CHECK(std::exchange(g.recording, false));
	g.done[++g.tick] = g.now + (g.latency >= 0 ? g.latency + (++g.submissions % 2 == 0 ? g.swing : 0) : 0.001 + 1e-5 * (g.random() % 600));
	for (const Frame* f: std::exchange(g.recorded, {})) {
		CHECK(g.waited.contains(f)); // (its copy can still be under way on another queue)
		if (g.used.contains(f) && g.used[f] == g.tick) continue; // (once for each)
		// What touched it last, a pass for the display it may be, is said to be needed: also to read it, for that may change its layout.
		CHECK(!g.used.contains(f) || f->present_tick >= g.used[f]);
		CHECK(!g.names || f->present_tick == 0 || g.named.contains(f->present_tick));
		World::behind += g.names && f->present_tick != 0 ? 1 : 0;
		g.used[f] = g.tick;
	}
	g.waited.clear();
	return g.tick;
}
void CommandScheduler::Needs(uint64_t t) { g.named.insert(t); }
void CommandScheduler::Wait(uint64_t t) { g.now = std::max(g.now, g.done[t]); }
bool CommandScheduler::IsFree(uint64_t t) { return !g.done.contains(t) || g.done[t] <= g.now; }

// ---- The generators ----
namespace {
struct Counted { // one at a time, and only under a grant
	Counted() {
		CHECK(g.held && g.generators++ == 0);
		g.made++;
	}
	~Counted() { g.generators--; }
	Counted(const Counted&)            = delete;
	Counted& operator=(const Counted&) = delete;
};
} // namespace
namespace Picture::FrameGen::Fsr3 {
struct Generator::Impl {
	Counted counted;
};
Generator::Generator(GraphicContext&, const Setup&): m_impl(std::make_unique<Impl>()) {}
Generator::~Generator() = default;
void Generator::SetHdr(bool) {}
void Generator::SetHudMoves(Picture::FrameGen::Hud::Wish) {}
bool Generator::Begin(vk::CommandBuffer, const Target& real) {
	g.pair_to   = static_cast<double>(real.guides);
	g.pair_from = g.pair_to - 1;
	return !g.Chance(g.refuse);
}
bool Generator::Record(vk::CommandBuffer, const Target&, const Target&) {
	if (std::exchange(g.fresh, false)) return false; // (the first of a history only fills it)
	g.Made(0.5);
	return true;
}
void Generator::Submitted(uint64_t) {}
bool Generator::TakeGuides(Guides* out, uint64_t boundary) { return GuidesOf(out, boundary); }
bool Generator::Advance(vk::CommandBuffer, const Target* previous, const Target& real, const Guides& guides, bool reset) {
	CHECK((previous == nullptr) == reset && (reset || previous->guides == g.last_boundary)); // a pair that follows begins with the last frame
	g.last_boundary = real.guides;
	g.pair_to       = static_cast<double>(real.guides);
	g.pair_from     = previous != nullptr ? static_cast<double>(previous->guides) : g.pair_to - 1;
	g.resets += reset ? 1 : 0;
	Read(guides.set);
	return !g.Chance(g.refuse);
}
bool Generator::Generate(vk::CommandBuffer, const Target&, const Target&, float phase) {
	CHECK(phase > 0 && phase < 1);
	if (g.no_output) return false;
	g.phases.push_back(phase);
	g.Made(static_cast<double>(phase));
	return true;
}
void Generator::Retire(const std::function<bool(uint64_t)>&) {}
void Generator::Reset() {
	g.fresh = true;
	g.restarts++;
}
bool Generator::DumpRecord(vk::CommandBuffer, const Target&, const Target&) { return false; }
void Generator::DumpWrite() {}
} // namespace Picture::FrameGen::Fsr3
namespace Picture::FrameGen::Mako {
struct Fake final: Generator {
	Counted counted;
	bool    reset = true;
	[[nodiscard]] bool NeedsGraphicsQueue() const override { return !g.own; }
	[[nodiscard]] bool Failed() const override { return g.ended; }
	[[nodiscard]] Ended HowEnded() const override { return g.ends; }
	[[nodiscard]] bool Ready() const override { return g.ready && !g.ended; }
	bool               again = false;
	void               Reset() override { reset = again = true; }
	bool               RecordInput(vk::CommandBuffer, const FrameRef& real, SubmitInfo*) override {
		CHECK(Ready());
		g.pair_to   = static_cast<double>(real.guides);
		g.pair_from = g.pair_to - 1;
		return true;
	}
	bool               Schedule() override { return !std::exchange(again, false) && !g.ended && !g.Chance(g.refuse); }
	void               RecordOutput(vk::CommandBuffer, const FrameRef&, SubmitInfo*) override { g.Made(0.5); }
	void               Submitted(uint64_t) override {}
	void               SetHudMoves(Picture::FrameGen::Hud::Wish) override {}
	[[nodiscard]] bool CanDynamic() const override { return true; }
	bool               TakeGuides(GuideFrame* out, uint64_t boundary) override {
		CHECK(Ready());
		return GuidesOf(out, boundary);
	}
	bool               RecordInputDynamic(vk::CommandBuffer, const FrameRef& real, const GuideFrame* guides) override {
		CHECK(Ready());
		again       = false; // (that is for fixed 2x: here it gets both frames of a pair at once)
		g.pair_from = std::exchange(g.pair_to, static_cast<double>(real.guides));
		CHECK(guides != nullptr || reset); // the first frame of a pair that does not follow the last: what the generator has from before is not to be used
		if (guides != nullptr) {
			Read(guides->set);
			g.resets += std::exchange(reset, false) ? 1 : 0;
		}
		return guides != nullptr || !g.no_first;
	}
	void RecordOutputAt(vk::CommandBuffer, const FrameRef&, float phase) override { g.Made(static_cast<double>(phase)); }
};
std::unique_ptr<Generator> MakeProgram(GraphicContext&, Libs::Graphics::CommandScheduler&, Errands&, ProgramSettings) { return std::make_unique<Fake>(); }
std::unique_ptr<Generator> MakeRuntime(GraphicContext&, Libs::Graphics::CommandScheduler&, Errands&, const GuideSource&, TellUnusable, RuntimeSettings) { return std::make_unique<Fake>(); }
} // namespace Picture::FrameGen::Mako
namespace Picture::FrameGen::Lsfg {
std::unique_ptr<Mako::Generator> Make(GraphicContext&, Libs::Graphics::CommandScheduler&, Errands&, const GuideSource&, TellUnusable, Settings, const Api*) {
	return std::make_unique<Mako::Fake>();
}
} // namespace Picture::FrameGen::Lsfg
namespace Picture::FrameGen::Xefg {
std::unique_ptr<Mako::Generator> Make(GraphicContext&, Libs::Graphics::CommandScheduler&, Errands&, const GuideSource&, TellUnusable, Settings) {
	return std::make_unique<Mako::Fake>();
}
} // namespace Picture::FrameGen::Xefg
namespace Picture::FrameGen::Helix {
struct Fake final: Generator { // it checks the order that helix/generator.h asks for
	Fake() { g.helix = true; }
	~Fake() override {
		CHECK(!coming); // (its frame would never be made)
		g.helix = false;
	}
	Counted  counted;
	mutable bool reset = true;           // the next frame begins a history
	bool     first = true;               // the last one did
	bool     coming = false;               // a picture was asked for
	Pair     pair;                         // the library's own rule for what may still be asked for
	uint64_t input = 0;                    // the submission with the last frame
	double   ready = 0;                    // when the program is through with what it was asked for
	void     Asks(const Order& order) { ready = std::max({ready, g.done[input], g.now}) + (order.before != 0 ? 2 : 1) * g.program; }

	[[nodiscard]] bool Failed() const override { return g.ended; }
	[[nodiscard]] Ended HowEnded() const override { return g.ends; }
	[[nodiscard]] bool Ready() const override {
		reset |= !g.ready; // (its program starts anew: what it had is gone)
		return g.ready && !g.ended;
	}
	void               Reset() override { reset = true; }
	void               SetHudMoves(Picture::FrameGen::Hud::Wish) override {}
	bool               TakeGuides(GuideFrame* out, uint64_t boundary) override { return Ready() && GuidesOf(out, boundary); }
	bool               Give(vk::CommandBuffer, const FrameRef& real, const GuideFrame& guides, SubmitInfo*) override {
		CHECK(!coming && g.recording);
		Read(guides.set);
		if (!Ready() || g.Chance(g.refuse)) {
			reset = true;
			return false;
		}
		EndPair(); // (if it was not)
		if (ready > g.now) {
			g.now = ready;
			g.waits++;
		}
		first       = std::exchange(reset, false);
		pair.Begin();
		g.resets   += first ? 1 : 0;
		g.pair_from = std::exchange(g.pair_to, static_cast<double>(real.guides));
		return true;
	}
	bool Ask(float t) override {
		CHECK(!coming && !g.recording);
		const Order order = first || reset || Failed() ? Order {} : pair.For(t);
		if (order == Order {}) return false;
		g.Made(static_cast<double>(t));
		g.asked++;
		Asks(order);
		g.ended |= g.asked == g.ends_at;
		return coming = true;
	}
	bool There(bool wait) override {
		if (g.ended) return true; // (a program that ends says so at once)
		if (wait && ready > g.now) {
			g.now = ready;
			g.waits++;
		}
		return ready <= g.now;
	}
	void Copy(vk::CommandBuffer, const FrameRef&, SubmitInfo*) override {
		CHECK(coming && ready <= g.now && g.recording && !g.ended); // (a program that has ended has made none)
		coming = false;
		g.copied++;
	}
	void Drop() override { CHECK(std::exchange(coming, false)); }
	void EndPair() override {
		CHECK(!coming);
		if (reset) return;
		if (const Order rest = pair.Rest(); rest != Order {}) Asks(rest);
	}
	void Submitted(uint64_t tick) override { input = tick; }
};
std::unique_ptr<Generator> MakeGenerator(GraphicContext&, Libs::Graphics::CommandScheduler&, Errands&, const GuideSource&, void (*)(), TellUnusable, Settings) { return std::make_unique<Fake>(); }
} // namespace Picture::FrameGen::Helix
namespace Picture::Control {
bool                      HelixFullSize() { return false; }
FrameGen::Trouble         HelixMissing() { return FrameGen::Trouble::None; }
FrameGen::Helix::Settings ReadHelixSettings(const std::vector<std::string>&) { return {}; }
void                      ReportFallback(const std::string&, const Shortfall&) {}
void                      ClearFallback(const std::string&) {}
} // namespace Picture::Control
namespace Common::ChildLauncher {
std::vector<std::string> Environment() { return {}; }
} // namespace Common::ChildLauncher

namespace {
// ---- The presenter round it, as in swapchain.cpp ----
GraphicContext g_graphics;
struct Side {
	explicit Side(const PaceSettings& settings = {}): pace(settings) {}

	const PaceSettings pace;
	FrameGenPresenter  framegen {{.graphics   = g_graphics,
	                             .scheduler  = reinterpret_cast<CommandScheduler&>(g_scheduler),
	                             .frames     = Pool(),
	                             .main       = g.layers[0],
	                             .present    = [] { Show(); },
	                             .draw_ahead =
	                                 [](Frame& real) {
		                                 CHECK(real.busy && real.coming == 0 && !g.recording);
		                                 if (real.IsHdr() == g.hdr) g.ahead = real.serial; // (as DrawRealAhead)
	                                 },
	                             .pace = pace,
	                             .room =
	                                 [](FrameGenHost::Room room) {
		                                 CHECK(room != g.told || room != FrameGenHost::Room::There); // told once
		                                 g.told = room;
		                                 g.room = room == FrameGenHost::Room::There;
		                                 g.rooms++;
	                                 },
	                             .hold =
	                                 [](double seconds) {
		                                 CHECK(seconds != g.hold); // told once
		                                 g.hold = seconds;
		                                 g.holds++;
	                                 },
	                             .vblank = [] { return g.vblank; },
	                             .work = [] { return g.work; },
	                             .menu = [] { return g.menu; },
	                             .finished = [](double at) { g.finished += at <= g.now + 1e-9 ? 1 : 0; }}};
	uint64_t          boundary = 0;
	vk::Extent2D      size {1280, 720};
	uint32_t          flags = 0; // of the game's frames: 4 is HDR (PQ)

	Frame& NewFrame() { // the game's
		Frame& f = *Pool().Acquire(size, vk::Format::eA2B10G10R10UnormPack32);
		f.Configure(g_graphics, size, vk::Format::eA2B10G10R10UnormPack32);
		f.blank       = false;
		f.source_flags = flags;
		f.fg_boundary = ++boundary;
		f.mark        = {.frame = static_cast<uint32_t>(boundary)};
		g.generated.erase(f.serial);
		g.content[f.serial] = static_cast<double>(boundary);
		g.kinds[boundary]   = flags;
		if (boundary == 1) g.kinds[0] = flags;
		return f;
	}
	void Flip(Frame& f) {
		g.taken[f.fg_boundary] = g.now;
		const Presenter::Layer one[] = {{&f, 0, false}};
		if (!framegen.Flip(one)) {
			if (g.layers[0].frame != nullptr) Pool().Release(g.layers[0].frame);
			g.layers[0] = one[0];
			Show();
		}
		CHECK(g.generators == (g.held ? 1 : 0) && g.spare_frames == g.generators);
		if (g.grant.choice.maker == Maker::None) CHECK(g.generators == 0 && g.sets.empty()); // nothing is left of it
	}
	void Clear() {
		framegen.Leave(nullptr);
		if (g.layers[0].frame != nullptr) Pool().Release(g.layers[0].frame);
		g.layers[0] = {};
	}
};

constexpr Choice kChoices[] = {{}, {Maker::Fsr3}, {Maker::Fsr3, true}, {Maker::Mako}, {Maker::Mako, true}, {Maker::Helix}, {Maker::Helix, true}, {Maker::Lsfg}, {Maker::Xefg}};
void             Begin(const char* name, int seed, const Choice& choice) {
	g_case   = name;
	g_seed   = seed;
	g        = World {};
	g.random.seed(static_cast<unsigned>(seed));
	g.own = seed % 2 != 0;
	std::memset(g_scheduler, g.own ? 0xff : 0, sizeof(g_scheduler)); // (all that OwnQueue asks is whether a pointer in it is null)
	g.Allow(choice);
}

// ---- Videoout's present thread (videoOut.cpp), and a game: `interval` gives how long its frames take. At most two flips wait, as with three buffers. ----
constexpr double kNever = std::numeric_limits<double>::infinity();
struct Game {
	std::function<double(int)> interval;
	int                        frames = 0;
	int                        rate   = 0; // of its flips: so many vblanks between two, and one
	size_t                     buffers = 2; // so many of its frames wait at most

	std::deque<Frame*>  flips;
	std::vector<double> began; // the moment that each of its frames shows
	double              finished = 0, waited_until = 0;
	double              least = 0; // between two of its flips, by its rate
	double              done = 0, noted = 0; // how long the GPU was at its frames that are done; ... in all, at its last flip
	[[nodiscard]] double Busy() const { return done + (began.empty() ? 0 : std::max(std::min(g.now, finished) - began.back(), 0.0)); }
	void Start() {
		began.push_back(g.now);
		finished = g.now + interval(0);
	}
	[[nodiscard]] bool   Over() const { return Made() >= frames && flips.empty(); }
	[[nodiscard]] int    Made() const { return static_cast<int>(began.size()) - 1; }
	[[nodiscard]] double Next() const { return flips.size() < buffers && Made() < frames ? std::max(finished, g.now) : kNever; }
	void Work(Side& side) { // it goes on with the next frame as soon as there is a buffer for it
		while (Made() < frames && flips.size() < buffers && g.now >= finished) {
			flips.push_back(&side.NewFrame());
			done += finished - began.back();
			began.push_back(std::max(finished, waited_until));
			finished = began.back() + interval(Made());
		}
	}
	Frame& Take() {
		Frame& f = *flips.front();
		const double busy = Busy();
		g.work            = std::max(busy - std::exchange(noted, busy), least);
		if (flips.size() == buffers) waited_until = g.now;
		flips.pop_front();
		return f;
	}
};
bool             g_told_of_limits = true; // Kyty knows gamescope's
bool             g_by_display     = true; // Vrr::ByDisplay
constexpr double kWakes = 0.00005; // (a wait ends a little late)

// The presenter's functions for the present loop (presentLoop.h).
struct Pictures {
	FrameGenPresenter& framegen;

	bool   PresentPendingFrame() { return framegen.ShowPending(); }
	bool   FixedRefresh(const Libs::VideoOut::FixedVblank& at) { return framegen.Tick(at); }
	double PendingSlotIn() { return framegen.SlotIn(); }
	double PendingFrameIn(double min_frame) { return framegen.PendingIn(min_frame); }
	bool   FrameGenTick() { return framegen.Vblank(); }
	bool   FrameGenDynamic() { return framegen.Dynamic(); }
};

// A display that follows the flips. The title gets `vblank_hz` vblanks a second at most, and gamescope shows `limit` pictures (0: all).
void PlayVrr(Side& side, Game& game, uint32_t vblank_hz, uint32_t display_hz, uint32_t limit = 0) {
	g.vblank    = 1.0 / vblank_hz;
	auto timing = Libs::VideoOut::Vrr::MakeTiming(vblank_hz, Libs::VideoOut::Vrr::PictureHz(display_hz, g_told_of_limits && g_by_display ? limit : 0, true));
	g.screen          = {.shortest = 1.0 / (limit != 0 ? limit : display_hz), .newest = g.screen.newest};
	Pictures pictures {side.framegen};
	double   vblank = g.now, flip = g.now - 1;
	game.least = static_cast<double>(game.rate + 1) / vblank_hz;
	game.Start();
	const auto due       = [&] { return game.flips.empty() ? kNever : Libs::VideoOut::Vrr::FlipDue(flip, game.rate, timing); };
	const auto next_flip = [&] {
		game.Work(side);
		return Libs::VideoOut::VrrFlip {due(), true};
	};
	const auto wait = [&](double until) {
		g.now = std::max(std::min(until, game.Next()), g.now) + kWakes;
		return !game.Over();
	};
	while (!game.Over()) {
		timing.hold     = g.hold;
		const auto next = Libs::VideoOut::WaitForVrrVblank(pictures, timing, vblank, next_flip, [] { return g.now; }, wait);
		if (g.now < next.scheduled) break; // (the game is over)
		vblank = next.at;
		if (!game.flips.empty() && vblank + 1e-4 >= due()) {
			flip = vblank;
			side.Flip(game.Take());
		}
		(void)pictures.FrameGenTick();
	}
}

// The fixed rate: `vblank_hz` ticks a second for the title, `off` seconds a tick beside that, on a display of `display_hz`. Whether Kyty knows how
// the ticks lie to the display's vblanks: `lead_known`.
struct FixedRate {
	uint32_t vblank_hz = 60, display_hz = 60;
	double   off        = 0;
	bool     lead_known = true;
	uint32_t limit      = 0; // gamescope's: one picture every so many whole refreshes
};
void PlayFixed(Side& side, Game& game, const FixedRate& rate) {
	const double refresh = 1.0 / rate.display_hz, period = 1.0 / rate.vblank_hz + rate.off;
	g.vblank             = period;
	if (g.screen.refresh == 0) g.screen = {.refresh = refresh, .phase = g.now + 0.75 * refresh, .newest = g.screen.newest};
	const Libs::VideoOut::DisplayVblank::Reading display {g.screen.phase, g.screen.refresh}; // (its own vblanks, whatever is shown at them)
	if (rate.limit != 0) g.screen.refresh = refresh * (rate.display_hz / rate.limit);
	const double pictures_hz = Libs::VideoOut::Vrr::PictureHz(rate.display_hz, g_told_of_limits && g_by_display ? rate.limit : 0, false);
	const int    refreshes   = Libs::VideoOut::Vrr::RefreshesPerVblank(rate.vblank_hz, pictures_hz);
	// A plain frame may go out a refresh before its vblank (earlyFrame.h, FlipQueue::ShowEarly).
	Libs::VideoOut::EarlyFrame early;
	const bool                 may_be_early = refreshes > 1 && g.grant.choice.maker == Maker::None && side.pace.mode != PaceMode::Off;
	bool                       shown        = false; // the first flip's frame
	Pictures     pictures {side.framegen};
	double       tick = g.now;
	int64_t      vblanks = 0, flipped = -9;
	Libs::VideoOut::HeldFlips held;
	const auto                frame = [&] { return g.hold * rate.vblank_hz; };
	game.least = static_cast<double>(game.rate + 1) / rate.vblank_hz;
	const auto   ns = [](double seconds) { return std::chrono::nanoseconds(std::llround(seconds * 1e9)); };
	game.Start();
	const auto show_early = [&] {
		if (game.flips.empty() || !early.May(static_cast<uint64_t>(vblanks - flipped), game.rate)) return;
		side.Flip(*game.flips.front());
		shown = true;
	};
	const auto sleep = [&](std::chrono::nanoseconds time) {
		g.now = std::max(std::min(g.now + static_cast<double>(time.count()) * 1e-9, game.Next()), g.now) + kWakes;
		game.Work(side);
		return true;
	};
	const auto flip = [&] {
		if (game.flips.empty() || vblanks - flipped < game.rate + 1 || !held.Due(static_cast<uint64_t>(vblanks), frame())) return false;
		early.Flipped(static_cast<uint64_t>(vblanks - flipped), shown);
		flipped  = vblanks;
		held.Flipped(static_cast<uint64_t>(vblanks), frame());
		Frame& f = game.Take();
		if (!std::exchange(shown, false)) side.Flip(f);
		return true;
	};
	while (!game.Over()) {
		tick = std::max(tick + period, g.now - 4 * period);
		Libs::VideoOut::WaitForFixedVblank(pictures, [&] { return ns(tick - g.now); }, ns(period / refreshes), may_be_early, show_early, sleep);
		game.Work(side);
		const auto at = Libs::VideoOut::VblankAt(g.now, period, refreshes, pictures_hz, rate.lead_known ? &display : nullptr, g_by_display);
		(void)Libs::VideoOut::AtFixedVblank(pictures, at, flip);
		vblanks++;
	}
}
} // namespace
