// Frame generation in the presenter (graphics/presentation/window/frameGen*), driven by a scripted display: a fixed refresh rate or VRR, games of
// several rates, stalls, changes of the player's mind, grants that end. There is no GPU: the pool, the scheduler and the generators are fakes that
// remember what they were asked. What must hold whatever happens is checked at every step; the cases that once went wrong are named below.
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/window/frameGenPresenter.h"
#include "graphics/presentation/window/makoVariant.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE
using namespace Libs::Graphics;
using Frame = Presenter::Frame;
using Picture::FrameGen::Choice;
using Picture::FrameGen::Grant;
using Picture::FrameGen::Maker;

namespace {
const char* g_case = "";
int         g_seed = 0;
[[noreturn]] void Fail(int line, const char* what) {
	std::printf("PresenterFrameGenTests.cpp:%d: %s, seed %d: failed: %s\n", line, g_case, g_seed, what);
	std::exit(1);
}
#define CHECK(CONDITION) ((CONDITION) ? void() : Fail(__LINE__, #CONDITION))

Picture::FrameGen::Errands g_errands {[] {}}; // (these generators leave none)

// All that the presenter's code touches.
struct World {
	double                              now = 1000;
	std::mt19937                        random {1};
	std::vector<std::unique_ptr<Frame>> frames;
	std::vector<Frame*>                 free;
	uint64_t                            serial = 0, tick = 0;
	std::map<uint64_t, double>          done; // when the GPU has finished a submission
	std::array<Presenter::Layer, 2>     layers {};

	Grant    grant; // the stage's, as the presenter may read it
	uint32_t grants     = 0;
	int      generators = 0, made = 0, refuse = 0 /* percent of the frames a generator refuses */;
	bool     held = false, revoked = false; // revoked: the grant ends between being read and a generator being made
	bool     ended = false;                 // MAKO FG's generator, by itself
	bool     ready = true;                  // MAKO FG's generator is there, not still starting
	int      losses = 0;                    // how often the stage was told
	std::string broke;                      // why nothing comes, as the stage is told
	int      spare_frames = 0;              // how often the pool was told that frame generation has begun, and not that it has ended
	std::vector<Picture::Size> sizes;       // of the shown frames, as the stage is told
	Picture::Size              largest;     // that it has room for; 0 x 0: any
	std::set<int> sets; // the guides that somebody has
	int           next_set = 0, resets = 0;
	uint64_t      last_boundary = 0; // of the last pair a generator got

	std::vector<uint64_t> shown; // serials, in the order they reached the screen; a generated one is not in it
	int                   shown_generated = 0;
	std::set<uint64_t>    generated;
	std::vector<float>    phases; // of the pictures generated at the dynamic cadence

	bool Chance(int percent) { return static_cast<int>(random() % 100) < percent; }
	void Allow(const Choice& c) { grant = c.maker == Maker::None ? Grant {} : Grant {c, ++grants, &g_errands}; }
};
World g;
alignas(64) char g_scheduler[sizeof(CommandScheduler)], g_command[sizeof(CommandBuffer)], g_pool[sizeof(FramePool)]; // (named, never looked into)
FramePool&       Pool() { return reinterpret_cast<FramePool&>(g_pool); }

void Show() { // the layers reach the display
	for (auto& layer: g.layers) {
		if (layer.frame == nullptr) continue;
		CHECK(layer.frame->busy);
		layer.frame->present_tick = ++g.tick;
		g.done[g.tick]            = g.now + 0.001;
	}
	const uint64_t serial = g.layers[0].frame->serial;
	if (g.generated.contains(serial)) {
		g.shown_generated++;
	} else if (g.shown.empty() || g.shown.back() != serial) {
		CHECK(g.shown.empty() || g.shown.back() < serial); // the game's frames in their order
		g.shown.push_back(serial);
	}
}
bool GuidesOf(NativeUpscaler::FgFrame* out, uint64_t boundary) {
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
namespace NativeUpscaler {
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
void     FgBroke(const char* why) { g.broke = why; }
void     FgLost(const Grant& grant) {
	CHECK(g.generators == 1);
	if (grant != g.grant) return;
	g.losses++;
	g.grant = {};
}
void     FgFramesAre(Picture::Size size) {
	g.sizes.push_back(size);
	if (g.largest != Picture::Size {} && size.w > g.largest.w) g.grant = {};
}
bool     FgHasHudless() { return false; }
uint32_t FgDepthFlags() { return 0; }
int      FgBufferFd(uint64_t*, uint64_t*) { return -1; }
bool     FgTake(uint64_t, FgFrame*, uint64_t) { return false; }
void     FgRelease(int set) { CHECK(g.sets.erase(set) == 1); }
} // namespace NativeUpscaler
namespace Libs::Graphics::MakoModel {
std::string HostPath() { return "/host"; }
std::string HostPackage() { return "/package"; }
} // namespace Libs::Graphics::MakoModel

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
	g.generated.insert(f->serial); // (until the game's side says that it is one of its own)
	return f;
}
void FramePool::Release(Frame* f) {
	CHECK(f->busy);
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
void Frame::Transit(vk::CommandBuffer, vk::ImageLayout, vk::AccessFlags2) { CHECK(busy); }
void Frame::EnsureView(GraphicContext&) {}

// ---- The scheduler: a submission is done a while after it was made ----
CommandBuffer&    CommandScheduler::BeginCommand() { return reinterpret_cast<CommandBuffer&>(g_command); }
vk::CommandBuffer CommandBuffer::Handle() const { return vk::CommandBuffer(reinterpret_cast<VkCommandBuffer>(0x77)); }
uint64_t          CommandScheduler::Submit(SubmitInfo) {
	g.done[++g.tick] = g.now + 0.001 + 1e-5 * (g.random() % 600);
	return g.tick;
}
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
bool Generator::Begin(vk::CommandBuffer, const Target&) { return !g.Chance(g.refuse); }
bool Generator::Record(vk::CommandBuffer, const Target&, const Target&) { return true; }
void Generator::Submitted(uint64_t) {}
bool Generator::TakeGuides(Guides* out, uint64_t boundary) { return GuidesOf(out, boundary); }
bool Generator::Advance(vk::CommandBuffer, const Target* previous, const Target& real, const Guides& guides, bool reset) {
	CHECK((previous == nullptr) == reset && (reset || previous->guides == g.last_boundary)); // a pair that follows begins with the last frame
	g.last_boundary = real.guides;
	g.resets += reset ? 1 : 0;
	Read(guides.set);
	return !g.Chance(g.refuse);
}
bool Generator::Generate(vk::CommandBuffer, const Target&, const Target&, float phase) {
	CHECK(phase > 0 && phase < 1);
	g.phases.push_back(phase);
	return true;
}
void Generator::Retire(const std::function<bool(uint64_t)>&) {}
void Generator::Reset() {}
bool Generator::DumpRecord(vk::CommandBuffer, const Target&, const Target&) { return false; }
void Generator::DumpWrite() {}
} // namespace Picture::FrameGen::Fsr3
namespace Picture::FrameGen::Mako {
struct Fake final: Generator {
	Counted counted;
	bool    reset = true;
	[[nodiscard]] bool Failed() const override { return g.ended; }
	[[nodiscard]] bool Ready() const override { return g.ready && !g.ended; }
	void               Reset() override { reset = true; }
	bool               RecordInput(vk::CommandBuffer, const FrameRef&, SubmitInfo*) override {
		CHECK(Ready());
		return true;
	}
	bool               Schedule() override { return !g.ended && !g.Chance(g.refuse); }
	void               RecordOutput(vk::CommandBuffer, const FrameRef&, SubmitInfo*) override {}
	void               Submitted(uint64_t) override {}
	[[nodiscard]] bool CanDynamic() const override { return true; }
	bool               TakeGuides(GuideFrame* out, uint64_t boundary) override {
		CHECK(Ready());
		return GuidesOf(out, boundary);
	}
	bool               RecordInputDynamic(vk::CommandBuffer, const FrameRef&, const GuideFrame* guides) override {
		CHECK(Ready());
		if (guides != nullptr) {
			Read(guides->set);
			g.resets += std::exchange(reset, false) ? 1 : 0;
		}
		return true;
	}
	void RecordOutputAt(vk::CommandBuffer, const FrameRef&, float) override {}
};
std::unique_ptr<Generator> MakeProgram(GraphicContext&, Libs::Graphics::CommandScheduler&, Errands&, ProgramSettings) { return std::make_unique<Fake>(); }
std::unique_ptr<Generator> MakeRuntime(GraphicContext&, Libs::Graphics::CommandScheduler&, Errands&, const GuideSource&, RuntimeSettings) { return std::make_unique<Fake>(); }
} // namespace Picture::FrameGen::Mako

namespace {
// ---- The presenter round it, as in swapchain.cpp ----
GraphicContext g_graphics;
struct Side {
	FrameGenPresenter framegen {{.graphics   = g_graphics,
	                             .scheduler  = reinterpret_cast<CommandScheduler&>(g_scheduler),
	                             .frames     = Pool(),
	                             .main       = g.layers[0],
	                             .present    = [] { Show(); },
	                             .draw_ahead = [](Frame& real) { CHECK(real.busy); }}};
	uint64_t          boundary = 0;
	vk::Extent2D      size {1280, 720};

	Frame& NewFrame() { // the game's
		Frame& f = *Pool().Acquire(size, vk::Format::eA2B10G10R10UnormPack32);
		f.Configure(g_graphics, size, vk::Format::eA2B10G10R10UnormPack32);
		f.blank       = false;
		f.fg_boundary = ++boundary;
		g.generated.erase(f.serial);
		return f;
	}
	void Flip(Frame& f) {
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

constexpr Choice kChoices[] = {{}, {Maker::Fsr3}, {Maker::Fsr3, true}, {Maker::Mako}, {Maker::Mako, true}};
void             Begin(const char* name, int seed, const Choice& choice) {
	g_case   = name;
	g_seed   = seed;
	g        = World {};
	g.random.seed(static_cast<unsigned>(seed));
	g.Allow(choice);
}

// ---- Whatever happens: every frame of the game is shown once, in order, or was given up; nothing is lost, kept or freed twice ----
void AnyDisplay(int seed) {
	Begin("AnyDisplay", seed, kChoices[seed % 5]);
	Side         side;
	const bool   vrr      = g.Chance(50);
	const double refresh  = 1.0 / std::array {60, 90, 120}[g.random() % 3];
	const double interval = 1.0 / std::array {60, 47, 30, 29, 24, 12}[g.random() % 6];
	const int    rare     = std::array {0, 1, 4}[g.random() % 3]; // percent
	g.refuse              = std::array {0, 5, 100}[g.random() % 3];
	std::deque<Frame*> flips;
	double             next_vblank = g.now + refresh, next_frame = g.now;
	const auto         flip = [&] {
		if (flips.empty()) return;
		side.Flip(*flips.front());
		flips.pop_front();
	};
	for (int step = 0; step < 1500; step++) {
		if (g.Chance(rare)) g.Allow(kChoices[g.random() % 5]);
		if (g.Chance(rare)) g.now += 0.3; // a stall
		if (g.Chance(rare)) g.ready = !g.ready;
		if (g.Chance(rare)) side.Clear();
		for (; g.now >= next_frame; next_frame = std::max(next_frame + interval, g.now - interval)) {
			if (flips.size() < 2) flips.push_back(&side.NewFrame());
		}
		if (vrr) {
			const double in = side.framegen.PendingIn(1.0 / 120);
			if (in <= 0) {
				(void)side.framegen.ShowPending();
				continue;
			}
			if (g.now >= next_vblank || (!flips.empty() && !side.framegen.Dynamic())) {
				next_vblank = g.now + refresh;
				flip();
				(void)side.framegen.Vblank();
			}
			g.now += std::min({in, std::max(next_vblank - g.now, 1e-4), std::max(next_frame - g.now, 1e-4)});
		} else {
			g.now       = std::max(g.now, next_vblank);
			next_vblank = std::max(next_vblank + refresh, g.now);
			if (!side.framegen.ShowPending()) flip();
			(void)side.framegen.Vblank();
		}
	}
	CHECK(!g.shown.empty() && std::is_sorted(g.shown.begin(), g.shown.end()));
	if (rare == 0 && g.refuse == 0 && g.grant.choice.maker != Maker::None && interval > 1.5 * refresh) CHECK(g.shown_generated > 0);
	// The end: off, and one more frame.
	g.Allow({});
	for (Frame* f: flips) Pool().Release(f);
	side.Flip(side.NewFrame());
	CHECK(g.generators == 0 && !g.held && !side.framegen.HoldsReal());
	side.Clear();
	CHECK(g.free.size() == g.frames.size());
}

// ---- A real frame that is given up takes its time with it: the next one waits for a flip or a vblank, as FSR 3's does ----
void GivenUpFrameTakesItsTime() {
	Begin("GivenUpFrameTakesItsTime", 0, {Maker::Mako});
	Side side;
	for (int i = 0; i < 6; i++) {
		g.now += 0.03;
		side.Flip(side.NewFrame());
	}
	CHECK(side.framegen.HoldsReal() && side.framegen.PendingIn(0) < 1); // paced
	side.Clear();
	CHECK(!side.framegen.HoldsReal());
	g.Allow({Maker::Fsr3});
	g.now += 0.03;
	side.Flip(side.NewFrame());
	CHECK(side.framegen.HoldsReal() && std::isinf(side.framegen.PendingIn(0)));
	side.Clear();
}

// ---- A generator that makes nothing does not keep the game at half the refresh rate ----
void GeneratorThatMakesNothing() {
	Begin("GeneratorThatMakesNothing", 0, {Maker::Fsr3});
	g.refuse = 100;
	Side side;
	int  held_back = 0;
	for (int i = 0; i < 200; i++) {
		side.Flip(side.NewFrame());
		held_back += side.framegen.ShowPending() ? 1 : 0;
	}
	CHECK(held_back == Picture::FrameGen::DoubleCadence::kHeldBack);
	g.refuse = 0;
	side.Flip(side.NewFrame());
	CHECK(side.framegen.ShowPending() && g.shown_generated == 1);
	side.Clear();
}

// ---- A grant that ends: at the next vblank nothing is left, though the game does not flip any more ----
void GrantThatEnds() {
	for (const Choice& choice: kChoices) {
		if (choice.maker == Maker::None) continue;
		Begin("GrantThatEnds", 0, choice);
		Side side;
		for (int i = 0; i < 8; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		CHECK(g.generators == 1 && g.made == 1);
		g.Allow({});
		(void)side.framegen.Vblank();
		CHECK(g.generators == 0 && !g.held && g.spare_frames == 0 && g.sets.empty() && !side.framegen.Dynamic());
		g.Allow(choice); // back: a new generator, and no history of the old one
		const int resets = g.resets;
		for (int i = 0; i < 8; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		CHECK(g.made == 2 && (!choice.dynamic || g.resets == resets + 1));
		g.Allow(choice);
		g.revoked = true; // taken back while the presenter was about to make another: it makes none
		for (int i = 0; i < 4; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		CHECK(g.made == 2 && g.generators == 0 && !g.held);
		g.Allow({});
		side.Clear();
	}
}
// ---- A generator that ends by itself, between two flips or at its start: the stage hears of it once, everything goes, and none is made again ----
void GeneratorThatEnds() {
	for (const Choice& choice: {Choice {Maker::Mako}, Choice {Maker::Mako, true}}) {
		for (const bool flips: {true, false}) {
			for (const bool at_start: {true, false}) {
				Begin("GeneratorThatEnds", 0, choice);
				Side       side;
				const auto step = [&](bool flip) {
					g.now += 1.0 / 30;
					if (flip) side.Flip(side.NewFrame());
					(void)side.framegen.Vblank();
				};
				if (!at_start) {
					for (int i = 0; i < 8; i++) step(true);
					CHECK(g.generators == 1 && g.made == 1);
				}
				g.ended = true;
				step(flips || at_start);
				CHECK(g.losses == 1 && g.generators == 0 && !g.held && g.spare_frames == 0 && g.sets.empty());
				for (int i = 0; i < 8; i++) step(true);
				CHECK(g.losses == 1 && g.made == 1);
				g.ended = false;
				g.Allow(choice); // chosen again
				for (int i = 0; i < 8; i++) step(true);
				CHECK(g.made == 2 && g.generators == 1);
				g.ended = true; // and another choice at the same moment: that one's grant stays
				g.Allow({Maker::Fsr3});
				step(true);
				CHECK(g.losses == 1 && g.made == 3 && g.generators == 1 && g.grant.choice.maker == Maker::Fsr3);
				g.Allow({});
				side.Clear();
			}
		}
	}
}
// ---- A generator that is not there yet: the game's frames are shown as they come, each at its flip, until it is ----
void GeneratorThatStarts() {
	for (const Choice& choice: {Choice {Maker::Mako}, Choice {Maker::Mako, true}}) {
		Begin("GeneratorThatStarts", 0, choice);
		g.ready = false;
		Side       side;
		const auto flips = [&](int n) {
			for (int i = 0; i < n; i++) {
				g.now += 1.0 / 30;
				side.Flip(side.NewFrame());
				(void)side.framegen.Vblank();
				g.now += 1.0 / 60;
				(void)side.framegen.ShowPending();
				(void)side.framegen.Vblank();
			}
		};
		flips(100);
		CHECK(g.generators == 1 && g.made == 1 && g.losses == 0 && g.shown_generated == 0 && g.shown.size() >= 98 && g.sets.empty());
		if (!choice.dynamic) CHECK(!side.framegen.HoldsReal()); // none waits for a picture that nobody makes
		g.ready = true;
		flips(20);
		CHECK(g.made == 1 && g.shown_generated >= 10);
		const int before = g.shown_generated;
		g.ready          = false; // it waits for its program
		flips(20);
		CHECK(g.shown_generated <= before + 2 && g.losses == 0);
		g.Allow({});
		side.Clear();
	}
}
// ---- MAKO FG's own program makes only the frame halfway: it is not started for the dynamic cadence, and the player reads why nothing comes ----
void ProgramThatIsNotDynamic() {
	Begin("ProgramThatIsNotDynamic", 0, {Maker::Mako, true});
	MakoVariant::SetCurrent(MakoVariant::Kind::Program);
	Side       side;
	const auto flips = [&] {
		for (int i = 0; i < 20; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
	};
	flips();
	CHECK(g.made == 0 && !g.held && !g.broke.empty() && g.shown_generated == 0 && g.shown.size() >= 18 && g.sets.empty());
	g.broke.clear();
	g.Allow({Maker::Mako});
	flips();
	CHECK(g.made == 1 && g.broke.empty());
	g.Allow({Maker::Fsr3, true}); // (the variant is of no concern to it)
	flips();
	CHECK(g.made == 2 && g.broke.empty());
	MakoVariant::SetCurrent(MakoVariant::Kind::Flow);
	g.Allow({Maker::Mako, true, 1});
	flips();
	CHECK(g.made == 3 && g.broke.empty());
	g.Allow({});
	side.Clear();
}
// ---- The stage hears of another size before a generator gets a frame of it, and once ----
void FramesOfAnotherSize() {
	for (const Choice& choice: kChoices) {
		if (choice.maker == Maker::None) continue;
		Begin("FramesOfAnotherSize", 0, choice);
		g.largest = {1920, 1080};
		Side       side;
		const auto flips = [&](vk::Extent2D size) {
			side.size = size;
			for (int i = 0; i < 4; i++) {
				g.now += 1.0 / 30;
				side.Flip(side.NewFrame());
				(void)side.framegen.Vblank();
			}
		};
		flips({1280, 720});
		flips({1920, 1080});
		CHECK(g.generators == 1);
		side.size = {3840, 2160};
		side.Flip(side.NewFrame());
		CHECK(g.generators == 0 && g.sizes == (std::vector<Picture::Size> {{1280, 720}, {1920, 1080}, {3840, 2160}}));
		side.Clear();
	}
}

// ---- At fixed 2x with VRR the vblanks follow the game's flips: the dynamic cadence does not take them for its own ----
void VblanksBeforeTheDynamicCadence() {
	const auto phases = [](bool vblanks) {
		Begin("VblanksBeforeTheDynamicCadence", 0, {Maker::Fsr3});
		Side side;
		for (int i = 0; i < 60; i++) {
			g.now += i % 2 == 0 ? 1.0 / 24 : 1.0 / 40;
			side.Flip(side.NewFrame());
			if (vblanks) (void)side.framegen.Vblank();
		}
		g.Allow({Maker::Fsr3, true});
		for (int i = 0; i < 120; i++) { // 30 frames a second on 120 Hz
			g.now += 1.0 / 120;
			if (i % 4 == 0) side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		side.Clear();
		return g.phases;
	};
	const auto without = phases(false);
	CHECK(without.size() > 60 && phases(true) == without);
}
} // namespace

int main() {
	Picture::MonoSetSource([] { return g.now; });
	std::freopen("/dev/null", "w", stderr); // (the presenter's own lines)
	for (int seed = 0; seed < 600; seed++) AnyDisplay(seed);
	GivenUpFrameTakesItsTime();
	GeneratorThatMakesNothing();
	GrantThatEnds();
	GeneratorThatEnds();
	GeneratorThatStarts();
	ProgramThatIsNotDynamic();
	FramesOfAnotherSize();
	VblanksBeforeTheDynamicCadence();
	std::printf("PresenterFrameGenTests: ok\n");
}
