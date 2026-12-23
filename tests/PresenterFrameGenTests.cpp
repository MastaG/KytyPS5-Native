// Frame generation in the presenter (graphics/presentation/window/frameGen*), driven by a scripted display: a fixed refresh rate or VRR, games of
// several rates, stalls, changes of the player's mind, grants that end. There is no GPU: the pool, the scheduler and the generators are fakes that
// remember what they were asked. What must hold whatever happens is checked at every step; the cases that once went wrong are named below.
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/vrr.h"
#include "graphics/presentation/window/frameGenPresenter.h"
#include "graphics/presentation/window/handedQueue.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

namespace {
const char* g_case = "";
int         g_seed = 0;
[[noreturn]] void Fail(int line, const char* what) {
	std::printf("PresenterFrameGenTests.cpp:%d: %s, seed %d: failed: %s\n", line, g_case, g_seed, what);
	std::exit(1);
}
#define CHECK(CONDITION) ((CONDITION) ? void() : Fail(__LINE__, #CONDITION))

// All that the presenter's code touches.
struct World {
	double                              now = 1000;
	std::mt19937                        random {1};
	std::vector<std::unique_ptr<Frame>> frames;
	std::vector<const Frame*>           recorded; // those that the commands of the next submission use
	std::map<const Frame*, uint64_t>    used;     // the last submission that uses a frame
	std::vector<Frame*>                 free;
	uint64_t                            serial = 0, tick = 0;
	std::map<uint64_t, double>          done; // when the GPU has finished a submission
	std::array<Presenter::Layer, 2>     layers {};

	Grant    grant; // the stage's, as the presenter may read it
	uint32_t grants     = 0;
	int      generators = 0, made = 0, refuse = 0 /* percent of the frames a generator refuses */;
	bool     held = false, revoked = false; // revoked: the grant ends between being read and a generator being made
	bool     ended = false;                 // MAKO FG's program, by itself
	int      losses = 0;                    // how often the stage was told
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

	// What the display gets, when somebody looks at it (`screen`).
	struct Handed {
		uint64_t serial    = 0;
		bool     generated = false, ahead = false; // ahead: its image was drawn before its time
		double   at = 0, ready = 0, shown = 0;     // handed over; done on the GPU too; on a screen that shows all it gets, in order
	};
	double              screen  = 0;  // its shortest frame in seconds; 0: nobody looks
	bool                newest  = false; // it shows the newest picture it has when it can (mailbox), and nobody waits for it
	double              latency = -1, swing = 0; // from a submission to its end (below 0: any), and so much more for every second one
	double              drawing = 0.0006;        // seconds that the present thread needs for a picture whose image is not drawn yet
	uint64_t            submissions = 0;
	std::vector<Handed> handed;
	uint64_t            ahead   = 0; // the frame whose image is drawn already

	bool Chance(int percent) { return static_cast<int>(random() % 100) < percent; }
	void Allow(const Choice& c) { grant = {c, c.maker == Maker::None ? 0 : ++grants}; }
};
World g;
alignas(64) char g_scheduler[sizeof(CommandScheduler)], g_command[sizeof(CommandBuffer)], g_pool[sizeof(FramePool)]; // (named, never looked into)
FramePool&       Pool() { return reinterpret_cast<FramePool&>(g_pool); }

// A picture goes to the display: that takes the present thread a moment, more when its image is still to be drawn, and it waits for an image while
// two are still to be shown.
void HandOver(const Frame& f) {
	World::Handed h {.serial = f.serial, .generated = g.generated.contains(f.serial), .ahead = std::exchange(g.ahead, 0) == f.serial};
	if (!g.newest && g.handed.size() >= 2) g.now = std::max(g.now, g.handed[g.handed.size() - 2].shown);
	const auto work = g.done.find(f.present_tick);
	g.now += h.ahead ? 0.0001 : g.drawing;
	h.at    = g.now;
	h.ready = std::max(g.now + (h.ahead ? 0 : 0.0004), h.generated && work != g.done.end() ? work->second : 0);
	h.shown = g.handed.empty() ? h.ready : std::max(h.ready, g.handed.back().shown + g.screen);
	g.handed.push_back(h);
}
void Show() { // the layers reach the display
	if (g.screen > 0) HandOver(*g.layers[0].frame);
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
void     FgBroke(const char*) {}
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

// ---- The scheduler: a submission is done a while after it was made ----
CommandBuffer&    CommandScheduler::BeginCommand() { return reinterpret_cast<CommandBuffer&>(g_command); }
vk::CommandBuffer CommandBuffer::Handle() const { return vk::CommandBuffer(reinterpret_cast<VkCommandBuffer>(0x77)); }
uint64_t          CommandScheduler::Submit(SubmitInfo) {
	g.done[++g.tick] = g.now + (g.latency >= 0 ? g.latency + (++g.submissions % 2 == 0 ? g.swing : 0) : 0.001 + 1e-5 * (g.random() % 600));
	for (const Frame* f: std::exchange(g.recorded, {})) g.used[f] = g.tick;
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
	void               Reset() override { reset = true; }
	bool               RecordInput(vk::CommandBuffer, const FrameRef&, SubmitInfo*) override { return true; }
	bool               Schedule() override { return !g.ended && !g.Chance(g.refuse); }
	void               RecordOutput(vk::CommandBuffer, const FrameRef&, SubmitInfo*) override {}
	void               Submitted(uint64_t) override {}
	[[nodiscard]] bool CanDynamic() const override { return true; }
	bool               TakeGuides(GuideFrame* out, uint64_t boundary) override { return GuidesOf(out, boundary); }
	bool               RecordInputDynamic(vk::CommandBuffer, const FrameRef&, const GuideFrame* guides) override {
		if (guides != nullptr) {
			Read(guides->set);
			g.resets += std::exchange(reset, false) ? 1 : 0;
		}
		return true;
	}
	void RecordOutputAt(vk::CommandBuffer, const FrameRef&, float) override {}
};
std::unique_ptr<Generator> MakeProgram(GraphicContext&, Libs::Graphics::CommandScheduler&, ProgramSettings) { return std::make_unique<Fake>(); }
std::unique_ptr<Generator> MakeRuntime(GraphicContext&, Libs::Graphics::CommandScheduler&, RuntimeSettings) { return std::make_unique<Fake>(); }
} // namespace Picture::FrameGen::Mako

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
		                                 CHECK(real.busy);
		                                 g.ahead = real.serial;
	                                 },
	                             .pace = pace}};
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

// ---- A real frame that is given up takes its time with it ----
void GivenUpFrameTakesItsTime() {
	Begin("GivenUpFrameTakesItsTime", 0, {Maker::Mako});
	Side side;
	g.latency = 0.006;
	for (int i = 0; i < 6; i++) {
		g.now += 0.03;
		side.Flip(side.NewFrame());
	}
	CHECK(side.framegen.HoldsReal() && side.framegen.PendingIn(0) < 1); // paced
	side.Clear();
	CHECK(!side.framegen.HoldsReal());
	CHECK(std::isinf(side.framegen.PendingIn(0)));
	g.Allow({Maker::Fsr3}); // the next one is another generator's, and has a time of its own, once its picture is done
	g.now += 0.4;           // no interval is known after a pause, and the game may not flip again for long: it goes out as soon as the display can
	side.Flip(side.NewFrame());
	CHECK(side.framegen.HoldsReal() && side.framegen.PendingIn(1.0 / 120) == 0.0005);
	g.now += 0.007;
	CHECK(side.framegen.PendingIn(1.0 / 120) > 0.007 && side.framegen.PendingIn(1.0 / 120) < 0.009);
	g.now += 0.01;
	CHECK(side.framegen.PendingIn(1.0 / 120) <= 0 && side.framegen.ShowPending() && !side.framegen.HoldsReal());
	for (int i = 0; i < 30; i++) {
		g.now += 0.03;
		side.Flip(side.NewFrame());
	}
	CHECK(side.framegen.PendingIn(0) == 0.0005);
	g.now += 0.007;
	CHECK(std::abs(side.framegen.PendingIn(0) - 0.015) < 0.002);
	side.Clear();
}

// ---- Videoout's present thread (videoOut.cpp) with a display that follows the flips, and a game: `interval` gives how long its frames take. At
// most two flips wait, as with three buffers. ----
constexpr double kNever = std::numeric_limits<double>::infinity();
void             PlayVrr(Side& side, const std::function<double(int)>& interval, int frames, double display_hz = 120) {
	const auto timing = Libs::VideoOut::Vrr::MakeTiming(60, static_cast<uint32_t>(display_hz));
	std::deque<Frame*> flips;
	g.screen       = timing.min_frame;
	double vblank = g.now, flip = g.now - 1, finished = g.now + interval(0);
	int    made = 0;
	while (made < frames || !flips.empty()) {
		for (; made < frames && flips.size() < 2 && g.now >= finished; made++) {
			flips.push_back(&side.NewFrame());
			finished = std::max(finished + interval(made + 1), g.now - 0.001); // (it did not wait long, or it goes on from now)
		}
		const bool   dynamic = side.framegen.Dynamic();
		const double due     = flips.empty() || dynamic ? kNever : Libs::VideoOut::Vrr::FlipDue(flip, -1, timing);
		const double next    = Libs::VideoOut::Vrr::NextVblank(vblank, due, !dynamic, timing);
		if (g.now >= next) {
			vblank = g.now;
			if (!flips.empty() && (dynamic || g.now + 1e-4 >= due)) {
				flip = g.now;
				side.Flip(*flips.front());
				flips.pop_front();
			}
			(void)side.framegen.Vblank();
			continue;
		}
		const double in = side.framegen.PendingIn(timing.min_frame);
		if (in <= 0) {
			CHECK(side.framegen.ShowPending());
			continue;
		}
		const double wakes = std::min({next, g.now + in, flips.size() < 2 && made < frames ? std::max(finished, g.now) : kNever});
		g.now              = std::max(wakes, g.now) + 0.00005; // (a wait ends a little late)
	}
}
// The fixed rate: a tick shows the waiting real frame, else takes a flip.
void PlayFixed(Side& side, double interval, int frames, double hz) {
	std::deque<Frame*> flips;
	g.screen        = 1 / hz;
	double finished = g.now, tick = g.now;
	for (int made = 0; made < frames || !flips.empty();) {
		tick += 1 / hz;
		g.now = std::max(g.now, tick);
		for (; made < frames && flips.size() < 2 && g.now >= finished; made++) {
			flips.push_back(&side.NewFrame());
			finished = std::max(finished + interval, g.now - interval);
		}
		if (!side.framegen.ShowPending() && !flips.empty()) {
			side.Flip(*flips.front());
			flips.pop_front();
		}
		(void)side.framegen.Vblank();
	}
}

// How long the pictures of one kind stood on the screen, the first `skip` pictures left out.
struct Stood {
	double least = kNever, most = 0, sum = 0;
	int    n     = 0;
	void   Add(double s) {
		least = std::min(least, s);
		most  = std::max(most, s);
		sum += s;
		n++;
	}
	[[nodiscard]] double Mean() const { return sum / n; }
};
struct Seen { // (SEEN=1 in the environment prints them)
	Stood  real, generated, lead; // lead: from a real frame's hand-over to the next generated one's
	double rate = 0;              // real frames a second
	double off  = 0;              // the mean of how far a picture's time is from the mean, for both kinds
	int    ahead = 0;
};
Seen Look(size_t skip = 80) {
	Seen  s;
	const auto& h = g.handed;
	CHECK(h.size() > skip + 100);
	Stood all;
	for (size_t i = skip; i + 1 < h.size(); i++) {
		CHECK(h[i].generated != h[i + 1].generated); // in turn
		const double stood = h[i + 1].shown - h[i].shown;
		(h[i].generated ? s.generated : s.real).Add(stood);
		if (!h[i].generated) s.lead.Add(h[i + 1].at - h[i].at);
		s.ahead += h[i].ahead ? 1 : 0;
		all.Add(stood);
	}
	for (size_t i = skip; i + 1 < h.size(); i++) s.off += std::abs(h[i + 1].shown - h[i].shown - all.Mean()) / all.n;
	s.rate = 1 / (2 * all.Mean());
	return s;
}
Seen SeenOnVrr(const char* name, Maker maker, const PaceSettings& pace, const std::function<double(int)>& interval, double latency = 0.005, double hz = 120) {
	Begin(name, 0, {maker});
	g.latency = latency;
	Side side(pace);
	PlayVrr(side, interval, 600, hz);
	const Seen s = Look();
	if (std::getenv("SEEN") != nullptr) {
		std::printf("%-22s %s pace %d: game %5.1f fps; generated %5.2f (%5.2f-%5.2f), real %5.2f (%5.2f-%5.2f) ms, off %.2f; real before next %.2f; ahead %d\n", name,
		            maker == Maker::Mako ? "mako" : "fsr3", static_cast<int>(pace.mode), s.rate, s.generated.Mean() * 1e3, s.generated.least * 1e3,
		            s.generated.most * 1e3, s.real.Mean() * 1e3, s.real.least * 1e3, s.real.most * 1e3, s.off * 1e3, s.lead.Mean() * 1e3, s.ahead);
	}
	side.Clear();
	return s;
}

constexpr PaceSettings kUnpaced {.mode = PaceMode::Off};
// ---- With VRR the real frame stands as long as the generated one, whoever made that; not paced, it goes out right before the next one (I59) ----
void RealFrameMidwayWithVrr() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		for (const double fps: {24.0, 30.0, 40.0, 50.0}) {
			for (const double latency: {0.002, 0.005, 0.009}) {
				const auto   interval = [fps](int) { return 1 / fps; };
				const Seen   s        = SeenOnVrr("RealFrameMidwayWithVrr", maker, {}, interval, latency);
				const double half     = 0.5 / fps;
				CHECK(std::abs(s.rate - fps) < 0.02 * fps);
				CHECK(s.real.least > half - 0.0012 && s.real.most < half + 0.0012 && s.generated.least > half - 0.0012 && s.generated.most < half + 0.0012);
				CHECK(s.ahead > 500); // all of them
				const Seen old = SeenOnVrr("RealFrameMidwayWithVrr", maker, kUnpaced, interval, latency);
				CHECK(old.ahead == 0 && old.lead.most < 0.002 && old.off > 2 * s.off);
			}
		}
	}
}

// ---- The same on a screen that shows the newest picture it has when it can: how many it shows a second, and how far on average a picture's
// time on it is from where its content belongs ----
struct SeenNewest {
	double rate = 0, off = 0;
};
SeenNewest SeenOnMailbox(Maker maker, const PaceSettings& pace, double fps) {
	Begin("SeenOnMailbox", 0, {maker});
	g.latency = 0.005;
	g.newest  = true;
	Side side(pace);
	PlayVrr(side, [fps](int) { return 1 / fps; }, 900);
	side.Clear();
	const auto&         h = g.handed;
	std::vector<double> at, late; // of each picture shown
	double              free = 0, sum = 0;
	for (size_t i = 0; i < h.size();) {
		const double t = std::max(free, h[i].ready);
		while (i + 1 < h.size() && h[i + 1].ready <= t) i++;
		if (i > 100) {
			at.push_back(t);
			late.push_back(t - static_cast<double>(i) * 0.5 / fps);
			sum += late.back();
		}
		free = t + g.screen;
		i++;
	}
	SeenNewest s {static_cast<double>(at.size() - 1) / (at.back() - at.front())};
	for (const double l: late) s.off += std::abs(l - sum / static_cast<double>(late.size())) / static_cast<double>(late.size());
	if (std::getenv("SEEN") != nullptr) {
		std::printf("mailbox %s pace %d: game %5.1f fps: %5.1f pictures a second, off %.2f ms\n", maker == Maker::Mako ? "mako" : "fsr3", static_cast<int>(pace.mode), fps, s.rate, s.off * 1e3);
	}
	return s;
}

// ---- The real frame stays behind the generated one for the shortest refresh of whichever display it is, and no longer when that is the limit ----
void ShortestRefreshOfAnyDisplay() {
	for (const double hz: {60.0, 90.0, 120.0, 144.0}) {
		for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
			for (const double share: {0.5, 0.4}) { // the game at half the display's rate, and slower
				const Seen s = SeenOnVrr("ShortestRefreshOfAnyDisplay", maker, {}, [&](int) { return 1 / (share * hz); }, 0.004, hz);
				CHECK(std::abs(s.rate - share * hz) < 0.02 * hz && s.generated.least > 1 / hz - 1e-6 && s.real.least > 1 / hz - 1e-6);
				CHECK(s.generated.most < 0.5 / (share * hz) + 0.0012 && s.real.most < 0.5 / (share * hz) + 0.0012);
			}
			Begin("ShortestRefreshOfAnyDisplay", 0, {maker}); // a game too fast for it: the wait is that refresh, and 0.1 ms
			g.latency = 0.001;
			Side side({.lead = false});
			for (int i = 0; i < 10; i++) {
				g.now += 0.003;
				side.Flip(side.NewFrame());
				g.now += 0.002;
				(void)side.framegen.PendingIn(1 / hz);
			}
			const double in = side.framegen.PendingIn(1 / hz);
			CHECK(std::abs(in - (1 / hz + 0.0001)) < 1e-9);
			side.Clear();
		}
	}
}

// ---- The main layer gets the waiting real frame from the caller (SetMainLayer): it is his then, and any other waiting one goes back ----
void LeavesTheFrameToTheCaller() {
	for (const bool dynamic: {false, true}) {
		for (const bool same: {false, true}) {
			Begin("LeavesTheFrameToTheCaller", 0, {Maker::Fsr3, dynamic});
			Side side;
			for (int i = 0; i < 4; i++) {
				g.now += 1.0 / 30;
				side.Flip(side.NewFrame());
			}
			Frame* mine = &side.NewFrame();
			if (same) {
				g.now += 1.0 / 30;
				side.Flip(*mine);
			}
			CHECK(side.framegen.HoldsReal());
			side.framegen.Leave(mine);
			CHECK(!side.framegen.HoldsReal() && mine->busy);
			if (g.layers[0].frame != nullptr && g.layers[0].frame != mine) Pool().Release(g.layers[0].frame); // (as SetMainLayer)
			g.layers[0] = {mine, 0, false};
			side.Clear();
			CHECK(g.free.size() == g.frames.size()); // every frame went back, once
		}
	}
}

// ---- Each of the pacing's settings does what it says ----
void EachPaceSettingHolds() {
	const auto   interval = [](int) { return 1.0 / 30; };
	const double half     = 0.5 / 30;
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		const Seen drawn_then = SeenOnVrr("EachPaceSettingHolds", maker, {.draw_ahead = false}, interval);
		CHECK(drawn_then.ahead == 0 && std::abs(drawn_then.real.Mean() - half) < 0.001);
		// What drawing and handing over take is made up for by the lead: half a millisecond of it here.
		const Seen without = SeenOnVrr("EachPaceSettingHolds", maker, {.lead = false, .draw_ahead = false}, interval);
		CHECK(without.generated.Mean() > drawn_then.generated.Mean() + 0.0004 && without.generated.Mean() < drawn_then.generated.Mean() + 0.0008);
	}
	// Generated pictures that take 4 ms and 8 ms in turn: half an interval after each, or the middle between them.
	const auto swings = [&](PaceMode mode) {
		Begin("EachPaceSettingHolds", 0, {Maker::Fsr3});
		g.latency = 0.004;
		g.swing   = 0.004;
		Side side({.mode = mode});
		PlayVrr(side, interval, 400);
		side.Clear();
		return Look();
	};
	const Seen halfway = swings(PaceMode::Halfway), midway = swings(PaceMode::Midway);
	CHECK(halfway.generated.most - halfway.generated.least < 0.001 && halfway.real.most - halfway.real.least > 0.007);
	CHECK(std::abs(midway.generated.most - midway.generated.least - 0.002) < 0.0005 && std::abs(midway.real.most - midway.real.least - 0.006) < 0.0005); // (what cannot be known is what the next one takes)
}

// ---- KYTY_PRESENT_SIG's lines: the pictures in the order and with the time they were handed over, whenever they were drawn ----
void NotedWhenHandedOver() {
	HandedQueue<char>  q;
	uint64_t           done = 0; // the GPU has finished all submissions up to this one
	std::string        lines, dropped;
	std::vector<double> times;
	const auto         collect = [&] {
		q.Collect([&](uint64_t tick) { return tick <= done; },
		          [&](char what, uint64_t serial, double time) {
			          CHECK(serial == static_cast<uint64_t>(what - 'a' + 1));
			          lines += what;
			          times.push_back(time);
		          },
		          [&](char what) { dropped += what; });
	};
	g_case = "NotedWhenHandedOver";
	CHECK(!q.Knows(1));
	q.Drawn(2, 'b'); // a generated picture, handed over, and its real frame (an older number) drawn ahead
	q.Submitted(10);
	q.Handed(2, 5.0);
	q.Handed(2, 5.001); // (shown once more: it keeps its time)
	q.Drawn(1, 'a');
	q.Submitted(11);
	CHECK(q.Knows(1) && q.Knows(2) && !q.Knows(3));
	collect();
	CHECK(lines.empty()); // on the GPU still
	done = 11;
	collect();
	CHECK(lines == "b" && q.Knows(2)); // the real frame waits for its time; the one on screen may be drawn again
	q.Handed(1, 5.016);
	collect();
	CHECK(lines == "ba" && times == (std::vector<double> {5.0, 5.016}) && !q.Knows(2) && q.Knows(1));
	q.Handed(1, 5.02); // shown once more: no line
	q.Drawn(3, 'c');   // drawn ahead for a flip that is never shown
	q.Submitted(12);
	q.Drawn(4, 'd');
	q.Submitted(13);
	q.Handed(4, 5.05);
	q.Handed(9, 5.06); // one that was not noted
	done = 12;
	collect();
	CHECK(dropped == "c" && lines == "ba");
	done = 13;
	collect();
	CHECK(lines == "bad" && times.back() == 5.05);
	q.Drawn(5, 'e'); // handed over before it is known to be submitted: not written
	q.Handed(5, 6.0);
	done = ~uint64_t {0};
	collect();
	CHECK(lines == "bad");
	q.Submitted(14);
	collect();
	CHECK(lines == "bade");
}

// ---- The lines of every 5 seconds tell the one from the other ----
void EvennessIsTold() {
	const std::string path = std::filesystem::temp_directory_path() / ("kyty-told-" + std::to_string(::getpid()));
	double            drawing = 0.0006;
	int               refuse  = 0;
	bool              rushes  = false; // every fifth frame comes long before its time
	const auto        told = [&](const Choice& choice, const PaceSettings& pace, bool vrr) { // the last line of the pacing
		Begin("EvennessIsTold", 0, choice);
		g.latency = 0.005;
		g.drawing = drawing;
		g.refuse  = refuse;
		CHECK(std::freopen(path.c_str(), "w", stderr) != nullptr);
		Side side(pace);
		if (vrr) {
			PlayVrr(side, [&](int i) { return (rushes ? i % 5 == 0 : i == 330 && drawing < 0.001) ? 0.012 : 1.0 / 30; }, rushes ? 600 : 480); // (one frame comes long before its time)
		} else {
			PlayFixed(side, 1.0 / 30, 480, 60);
		}
		side.Clear();
		CHECK(std::freopen("/dev/null", "w", stderr) != nullptr);
		std::ifstream file(path);
		std::string   last;
		for (std::string line; std::getline(file, line);) {
			if (line.starts_with("[frame generation] pacing: ") && line.find("between pictures") != std::string::npos) last = line;
		}
		return last;
	};
	const auto numbers = [](const std::string& line) {
		std::array<double, 3> n {};
		CHECK(std::sscanf(line.c_str(), "[frame generation] pacing: %lf ms between pictures (90 %% within %lf-%lf)", &n[0], &n[1], &n[2]) == 3);
		return n;
	};
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		const std::string line = told({maker}, {}, true), old = told({maker}, kUnpaced, true), fixed = told({maker}, {}, false);
		const auto [mean, low, high] = numbers(line);
		CHECK(std::abs(mean - 16.7) < 0.3 && low > 15.6 && high < 17.8);
		unsigned long long on_time = 0, early = 0, late = 0;
		CHECK(std::sscanf(line.c_str() + line.find("real frames:"), "real frames: %llu at their time, %llu early (the next flip came first), %llu late", &on_time, &early, &late) == 3);
		CHECK(on_time > 140 && early == 1 && late == 0);
		CHECK(numbers(old)[1] < 1 && numbers(old)[2] > 32 && old.find("real frames") == std::string::npos);
		CHECK(numbers(fixed)[1] > 16.1 && numbers(fixed)[2] < 17.3 && fixed.find("real frames") == std::string::npos); // they have no time there
	}
	CHECK(!told({Maker::Fsr3, true}, {}, true).empty());
	drawing = 0.0045; // the present thread needs longer than the lead may be, and draws at the frame's time
	const std::string late = told({Maker::Fsr3}, {.draw_ahead = false}, true);
	CHECK(late.find(" 0 at their time, 0 early (the next flip came first), 1") != std::string::npos); // (over a hundred)
	drawing = 0.0006;
	rushes  = true; // what those taught would undo the lead: it makes up for the drawing all the same
	const std::string rushed = told({Maker::Fsr3}, {.draw_ahead = false}, true);
	double            lead   = 0;
	CHECK(std::sscanf(rushed.c_str() + rushed.find("lead "), "lead %lf ms", &lead) == 1 && lead > 0.5 && rushed.find(" 0 early") == std::string::npos);
	rushes = false;
	refuse = 20; // frames that the generator refuses are shown by themselves: the time to them and from them is not frame generation's
	CHECK(numbers(told({Maker::Fsr3}, {}, true))[2] < 25);
	std::filesystem::remove(path);
}

// ---- A game the display cannot show twice as often, and one whose frames take a fifth more or less: never worse than not paced ----
void GameOfAnyRateWithVrr() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		for (const double fps: {30.0, 40.0, 60.0, 90.0, 120.0}) {
			for (const bool varies: {false, true}) {
				std::mt19937        random(3);
				std::vector<double> takes(700);
				for (double& t: takes) t = (varies ? 0.8 + 0.4 * (random() % 1001) / 1000 : 1.0) / fps;
				const auto interval = [&takes](int i) { return takes[static_cast<size_t>(i)]; };
				const Seen s   = SeenOnVrr(varies ? "varies by a fifth" : "steady", maker, {}, interval);
				const Seen old = SeenOnVrr(varies ? "varies by a fifth" : "steady", maker, kUnpaced, interval);
				CHECK(s.rate > 0.995 * old.rate && s.off < old.off + 0.0001 && s.real.least > 1.0 / 120 - 1e-6 && s.generated.least > 1.0 / 120 - 1e-6);
			}
			const SeenNewest s = SeenOnMailbox(maker, {}, fps), old = SeenOnMailbox(maker, kUnpaced, fps);
			CHECK(s.rate > 0.995 * old.rate && s.off < old.off + 0.0001);
		}
	}
}

// ---- At a fixed refresh rate nothing depends on the pacing ----
void FixedRefreshStays() {
	const auto play = [](Maker maker, const PaceSettings& pace, double hz, double fps) {
		Begin("FixedRefreshStays", 0, {maker});
		g.latency          = 0.005;
		const double start = g.now;
		Side         side(pace);
		PlayFixed(side, 1 / fps, 300, hz);
		side.Clear();
		std::vector<std::pair<uint64_t, long>> ticks; // which picture was handed over after which tick
		for (const auto& h: g.handed) ticks.emplace_back(h.serial, std::lround(std::floor((h.at - start) * hz)));
		return std::pair {ticks, g.handed};
	};
	for (const double hz: {60.0, 120.0}) {
		for (const double fps: {24.0, 30.0, 40.0, 60.0, 120.0}) {
			for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
				const auto [paced, all]     = play(maker, {}, hz, fps);
				const auto [plain, all_too] = play(maker, kUnpaced, hz, fps);
				CHECK(paced.size() > 500 && paced == plain);
				for (size_t i = 0; i + 1 < all.size(); i++) { // the real frame at the tick after its generated one
					CHECK(!all[i].generated || (!all[i + 1].generated && paced[i + 1].second == paced[i].second + 1));
					if (maker == Maker::Fsr3) CHECK(!all[i].ahead && all[i].at == all_too[i].at);
				}
			}
		}
	}
}

// ---- VRR goes off during play: the pacing ends with it ----
void DisplayThatStopsFollowing() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		Begin("DisplayThatStopsFollowing", 0, {maker});
		g.latency = 0.005;
		Side side;
		PlayVrr(side, [](int) { return 1.0 / 30; }, 100);
		CHECK(std::ranges::count_if(g.handed, [](const auto& h) { return h.ahead; }) > 90);
		g.handed.clear();
		PlayFixed(side, 1.0 / 30, 100, 60);
		CHECK(g.handed.size() > 190);
		for (size_t i = 6; i + 1 < g.handed.size(); i++) {
			CHECK(g.handed[i].generated != g.handed[i + 1].generated && std::abs(g.handed[i + 1].shown - g.handed[i].shown - 1.0 / 60) < 0.006);
			if (maker == Maker::Fsr3) CHECK(!g.handed[i].ahead);
		}
		g.handed.clear();
		PlayVrr(side, [](int) { return 1.0 / 30; }, 100); // and on again
		CHECK(std::ranges::count_if(g.handed, [](const auto& h) { return h.ahead; }) > 90);
		side.Clear();
	}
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
	RealFrameMidwayWithVrr();
	ShortestRefreshOfAnyDisplay();
	LeavesTheFrameToTheCaller();
	EachPaceSettingHolds();
	NotedWhenHandedOver();
	EvennessIsTold();
	GameOfAnyRateWithVrr();
	FixedRefreshStays();
	DisplayThatStopsFollowing();
	GeneratorThatMakesNothing();
	GrantThatEnds();
	GeneratorThatEnds();
	FramesOfAnotherSize();
	VblanksBeforeTheDynamicCadence();
	std::printf("PresenterFrameGenTests: ok\n");
}
