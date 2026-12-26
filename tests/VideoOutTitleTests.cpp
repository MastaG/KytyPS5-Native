// What a title is told by video out (its flip events, its vblank events, its flip status, whether a buffer is safe to draw into), and when its frames are on
// the screen, with the frame pacing on and off (KYTY_FRAMEGEN_PACE): the first has to be the same to the nanosecond.
//
// The real videoOut.cpp with its present thread, on a clock that only its sleep moves. The game of these tests waits for what it is told, as a title does,
// so that one difference would become many. With VRR, where the vblanks come with the frames, there is no other way to compare with: there every vblank and
// every frame is held against the rules of vrr.h. What videoOut.cpp names and this never calls is not linked (nativeGpu.cmake).
#define KYTY_COMMON_PROFILER_H_
#define KYTY_PROFILER_BLOCK(...)
#define KYTY_PROFILER_FUNCTION(...)
#define KYTY_PROFILER_THREAD(...)
#include "graphics/presentation/videoOut.cpp"

#include <functional>
#include <map>
#include <random>
#include <string>
#include <sys/syscall.h>
#include <tuple>
#include <unistd.h>

namespace {
using Picture::FrameGen::PaceMode;

struct Told {
	int64_t     at = 0;
	std::string what;
	bool        operator==(const Told&) const = default;
};
struct Shown {
	int64_t at    = 0;
	int     frame = 0;
};
// One run: what differs between two of them is in here, and what came of it.
struct World {
	// The screen and the switch.
	PaceMode mode       = PaceMode::Midway;
	uint32_t display_hz = 120;
	bool     vrr = false, framegen = false;
	bool     follows = false; // from its start the vblanks follow the frames (Vrr::Active); it may change (g_follows)
	uint32_t limit = 0;     // gamescope's, pictures a second
	bool     by_display = true; // KYTY_DISPLAY_PACE
	int      cap = -1; // the player's flip rate, chosen before the port is opened (KYTY_FLIP_RATE); -1: the title's own
	// The game: how long each frame takes (ms), its flip rate (-1: it never asks for one), how many of its flips may wait; what it does besides.
	std::function<double(int)>       cost;
	int                              frames = 300, rate = 0, waiting = 2;
	int                              slow   = 0; // of the frames that go out between two vblanks, one in so many takes 22 ms to hand over
	bool                             gpu    = true; // its flips are released by the GPU, else by a call
	std::map<int, double>            rest;       // before it begins that frame it does nothing for so many milliseconds, and no flip is pending
	std::map<int, std::function<void()>> then;      // before its flip of that number
	std::map<int, std::function<void()>> at;        // after so many milliseconds

	std::vector<Told>  told;
	std::vector<Shown> shown;
	std::vector<int64_t> asked, ready; // when each frame's flip was asked for, and when the frame was done
	int                made = 0, discarded = 0, between = 0;
	std::vector<double> frame_told; // the shortest frame that the title's time step was told of at each vblank (loader/timeStep.h)
	[[nodiscard]] int64_t Refresh(const Shown& s) const { return std::llround(static_cast<double>(s.at - shown[0].at) * 1e-9 * display_hz); } // (the first is at a vblank)
};
World*                         g = nullptr;
std::atomic<int64_t>           g_now {0};
std::atomic<bool>              g_waits {false}, g_go {false}, g_end {false}, g_follows {false};
Libs::VideoOut::VideoOutDriver* g_driver = nullptr;
const char*                    g_case   = "";
alignas(64) std::byte          g_nothing[1 << 16]; // stands for the parts that are only passed on

#define CHECK(x)                                                                                                                                                  \
	do {                                                                                                                                                          \
		if (!(x)) {                                                                                                                                               \
			std::printf("VideoOutTitleTests.cpp:%d: %s: failed: %s\n", __LINE__, g_case, #x);                                                                     \
			std::fflush(stdout);                                                                                                                                  \
			std::_Exit(1);                                                                                                                                        \
		}                                                                                                                                                         \
	} while (false)
} // namespace

extern "C" int clock_gettime(clockid_t, timespec* ts) noexcept { // (steady_clock's too)
	const int64_t now = g_now.load();
	*ts               = {now / 1000000000, now % 1000000000};
	return 0;
}

// ---- The game ----
namespace {
using namespace Libs::VideoOut;
using namespace Libs;
constexpr int64_t kMs = 1000000;

struct Game {
	int      frame = 0;
	int64_t  done  = -1; // when the frame it works on is ready; -1: it waits for a flip
	uint64_t request = 0;
	int64_t  rests   = 0; // until then

	static VideoOutConfig& Port() { return *g_driver->State().Get(1); }
	static void Say(std::string what) { if (!g_end) g->told.push_back({g_now, std::move(what)}); }
	void Begin() {
		if (done >= 0 || frame >= g->frames || g_now < rests) return;
		VideoOutFlipStatus status;
		CHECK(VideoOutGetFlipStatus(1, &status) == 0);
		if (status.flipPendingNum >= g->waiting) return;
		if (const auto it = g->rest.find(frame); it != g->rest.end() && status.flipPendingNum == 0) {
			rests = g_now + static_cast<int64_t>(it->second * kMs);
			g->rest.erase(it);
			return;
		}
		if (const auto it = g->then.find(frame); it != g->then.end()) it->second();
		CHECK(ReserveFlipRequest(g_driver->State(), 1, frame % 3, VIDEO_OUT_FLIP_MODE_VSYNC, frame, g->gpu ? FlipRequestSource::GpuEop : FlipRequestSource::Cpu, request) == 0);
		g->asked.push_back(g_now);
		done = g_now + static_cast<int64_t>(g->cost(frame) * kMs);
	}
	void Work() {
		if (done >= 0 && g_now >= done) {
			auto& buffer = *reinterpret_cast<Graphics::CommandBuffer*>(g_nothing);
			if (g->gpu) {
				uint64_t taken = 0;
				CHECK(g_driver->State().GetFlipQueue().TakeEopFlip(EopFlipContext(request), taken) && taken == request);
			}
			(void)g_driver->PrepareFlip(request, buffer);
			g_driver->CompleteFlip(request);
			g->ready.push_back(g_now);
			done = -1;
			frame++;
		}
		Begin();
	}
	void Look() { // what a title can ask, every so often
		VideoOutFlipStatus   f;
		VideoOutVblankStatus v;
		CHECK(VideoOutGetFlipStatus(1, &f) == 0 && VideoOutGetVblankStatus(1, &v) == 0);
		Say(fmt::format("flips {} arg {} pending {} gc {} buffer {} at {} submitted {} vblanks {} at {} pending? {} safe {}{}{} labels {}{}{}", f.count, f.flipArg, f.flipPendingNum, f.gcQueueNum,
		                f.currentBuffer, f.processTime, f.submitProcessTimeCounter, v.count, v.processTime, VideoOutIsFlipPending(1), g_driver->IsSafeForRendering(1, 0),
		                g_driver->IsSafeForRendering(1, 1), g_driver->IsSafeForRendering(1, 2), Port().labels[0], Port().labels[1], Port().labels[2]));
	}
};
Game g_game;
void Step(int64_t until) { // to the next moment at which the game has something to do, `until` at the latest
	int64_t next = std::min(until, (g_now / kMs + 1) * kMs);
	if (g_game.done >= 0) next = std::clamp<int64_t>(g_game.done, g_now, next);
	g_now = next;
	g_game.Work();
	if (g_now % kMs == 0) {
		if (const auto it = g->at.find(static_cast<int>(g_now / kMs) - 1000); it != g->at.end()) it->second();
		g_game.Look();
	}
	if (g_game.frame >= g->frames && g_game.Port().flip_status.flipPendingNum == 0) g_end = true;
}
void Pass(int64_t nanos) { // the time passes, and the game with it
	const int64_t until = g_now + nanos;
	while (!g_end && g_now < until) Step(until);
}
void Pause() { // of the real time
	const timespec some {0, 200000};
	syscall(SYS_nanosleep, &some, nullptr);
}
void WaitForTheGame() { // until the port is open
	g_waits = true;
	while (!g_go) Pause();
}
constexpr int64_t kLate = 50000; // so much later than asked for a wait ends
} // namespace

namespace Common {
void DbgExitIfHandler(const char* what, const char*, int line) { std::printf("EXIT_IF %s:%d\n", what, line), std::_Exit(1); }
void DbgNotImplementedHandler(const char* what, const char*, int line) { std::printf("not implemented %s:%d\n", what, line), std::_Exit(1); }
namespace Thread {
bool IsMainThread() { return true; }
int  GetThreadIdUnique() { return 1; }
void SleepNano(uint64_t nanos) { // the present thread's
	WaitForTheGame();
	Pass(static_cast<int64_t>(nanos) + kLate);
	if (g_end) Pause(); // (until the driver is taken down)
}
} // namespace Thread
// The present thread's with VRR, for the queue or the time. It returns whenever the game may have done something, as a condition variable may.
bool CondVar::WaitFor(Mutex* mutex, uint32_t micros) {
	mutex->Unlock();
	WaitForTheGame();
	if (const int64_t until = g_now + static_cast<int64_t>(micros) * 1000; !g_end) {
		Step(until);
		if (g_now == until) Pass(kLate);
	} else { // (until the driver is taken down: the present thread looks for that when its time is over)
		Pause();
		g_now = until;
	}
	mutex->Lock();
	return true;
}
} // namespace Common

namespace Libs::LibKernel {
uint64_t KYTY_SYSV_ABI KernelReadTsc() { return static_cast<uint64_t>(g_now.load()); }
uint64_t KYTY_SYSV_ABI KernelGetProcessTime() { return static_cast<uint64_t>(g_now / 1000); }
uint64_t KYTY_SYSV_ABI KernelGetProcessTimeCounter() { return static_cast<uint64_t>(g_now.load()); }
namespace EventQueue {
int KYTY_SYSV_ABI KernelTriggerEvent(KernelEqueue eq, uintptr_t ident, int16_t, void* data) {
	Game::Say(fmt::format("event {} of queue {}: {}", ident, eq, reinterpret_cast<uintptr_t>(data)));
	return OK;
}
int KYTY_SYSV_ABI KernelDeleteEvent(KernelEqueue, uintptr_t, int16_t) { return OK; }
} // namespace EventQueue
} // namespace Libs::LibKernel

// ---- The screen, and the rest of the emulator ----
namespace Log {
bool IsSilent() { return true; }
} // namespace Log
namespace Config {
uint32_t           GetVblankFrequency() { return 60; }
bool               VblankFrequencyAuto() { return true; }
bool               GraphicsDebugDumpEnabled() { return false; }
LogDirection       GetPrintfDirection() { return LogDirection::Silent; }
} // namespace Config
namespace Picture::Control {
FrameGen::PaceSettings ReadPaceSettings() { return {.mode = g->mode}; }
LedgerMode             ReadLedgerMode() { return LedgerMode::Off; }
} // namespace Picture::Control
namespace Picture::Run {
FrameGenMode FrameGen() { return FrameGenMode::Off; }
void         FgNoteFlip(int) {}
uint64_t     FgFlipGuides(uint64_t, int) { return 0; }
void         FgAddDisplayBuffer(uint64_t, uint64_t) {}
} // namespace Picture::Run
namespace Loader::TimeStep {
bool Active() { return true; }
void Keep(double frame) { g->frame_told.push_back(frame); }
} // namespace Loader::TimeStep
namespace Libs::VideoOut {
namespace Vrr {
void     Start() {}
bool     Active() { return g_follows; }
bool     InUseOnDisplay() { return g->vrr || g_follows; }
uint32_t DisplayHz() { return g->display_hz; }
bool     ByDisplay() { return g->by_display; }
double   PictureHz() { return PictureHz(g->display_hz, ByDisplay() ? g->limit : 0, InUseOnDisplay()); } // (vrr.cpp: VideoOutGamescopeTests)
void     SetPegged(bool) {}
} // namespace Vrr
namespace DisplayVblank {
Settings Chosen() { return {.follow = false}; }
bool     Read(Reading*) { return false; }
} // namespace DisplayVblank
} // namespace Libs::VideoOut
namespace Libs::Graphics {
bool PerformanceOverlayEnabled() noexcept { return false; }
void PerformanceOverlayRecordFlip(uint32_t, uint32_t) noexcept {}
void RenderDocOnGuestFlip(RenderContext&) {}
void ImageInfo::UpdateSize() {
	data.size               = 8u << 20u;
	tiling.block.block_size = 65536;
}
void ImageOps::Validate(const ImageInfo&) {}
void GuestGpu::Wake() {}
GuestGpu& RenderContext::GetGpu() const { return *reinterpret_cast<GuestGpu*>(g_nothing); }
bool      RenderContext::InvalidateMemory(uint64_t, uint64_t, bool) { return false; }
namespace FrameGen {
bool Enabled() { return g->framegen; }
} // namespace FrameGen
namespace NativeGpu {
int  DisplayCopyMode() { return 0; }
void ShadowFlipStats(double) {}
bool PrimaryRendering() { return false; }
bool ShadowDisplayPlain(uint64_t, uint32_t, uint64_t*) { return false; }
void ShadowYieldGfxRing() {}
bool ShadowShowsNativeFrames() { return false; }
bool ShadowDisplayWithoutDcc(uint64_t, uint64_t) { return false; }
void ShadowNoteFlipContext(uint32_t, uint64_t) {}
void ShadowOnFlip(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const std::function<uint32_t(uint64_t, uint64_t)>&) {}
} // namespace NativeGpu

struct Presenter::Frame {
	int number;
};
struct Presenter::Impl {};
Presenter::Presenter(WindowContext&): m_impl(std::make_unique<Impl>()) {}
Presenter::~Presenter() = default;
Presenter::Frame& Presenter::PrepareFrame(CommandBuffer&, const ImageInfo&, uint64_t, bool) { return *new Frame {g->made++}; }
Presenter::Frame& Presenter::PrepareBlankFrame(uint32_t, uint32_t, bool, CommandBuffer*) { return *new Frame {-1}; }
void              Presenter::SetFrameGuides(Frame&, uint64_t) {}
void              Presenter::Discard(Frame& f) {
	g->discarded++;
	delete &f;
}
void Presenter::Present(Frame& f) { delete &f; }
void Presenter::Present(std::span<const Layer> layers) {
	CHECK(layers.size() == 1);
	g->shown.push_back({g_now, layers[0].frame->number});
	if (g->slow != 0 && g->Refresh(g->shown.back()) % 2 != 0 && ++g->between % g->slow == 0) Pass(22 * kMs);
	delete layers[0].frame; // (it is the presenter's from now on: ASan sees who touches it after this)
}
bool             Presenter::PresentLastFrame() { return true; }
bool             Presenter::IsHdrSupported() const noexcept { return false; }
bool             Presenter::NeedsSystemOverlayRefresh() const noexcept { return false; }
RenderContext&   Presenter::Renderer() const noexcept { return *reinterpret_cast<RenderContext*>(g_nothing); }
bool             Presenter::PresentPendingFrame() { return false; }
bool             Presenter::FixedRefresh(const VideoOut::FixedVblank&) { return false; }
double           Presenter::PendingSlotIn() { return std::numeric_limits<double>::infinity(); }
double           Presenter::PendingFrameIn(double) { return std::numeric_limits<double>::infinity(); }
bool             Presenter::FrameGenDynamic() { return false; }
bool             Presenter::FrameGenTick() { return false; }
void             Presenter::ClearLayer(int) {}
DirectPresenter* Presenter::Direct() const noexcept { return nullptr; }
} // namespace Libs::Graphics

namespace {
void Open() {
	auto& port = g_driver->State();
	CHECK(port.Open(VIDEO_OUT_BUS_TYPE_MAIN, 0) == 1);
	auto& cfg     = Game::Port();
	auto& group   = cfg.groups[0];
	group         = {};
	group.occupied = true;
	group.attribute.width  = 1280;
	group.attribute.height = 720;
	group.attribute.pixel_format = 0x8000000000000000ULL;
	for (int i = 0; i < 3; i++) cfg.buffers[static_cast<size_t>(i)] = {0, 0x10000000ull + 0x1000000ull * static_cast<uint64_t>(i), 0};
	const auto listen = [&cfg](VideoOutEventQueues& queues, EventQueue::KernelEqueue eq, VideoOutEventKind kind) {
		queues.push_back(std::make_shared<VideoOutEventRegistration>(VideoOutEventRegistration {eq, cfg.events, kind}));
	};
	listen(cfg.events->flip, 11, VideoOutEventKind::Flip);
	listen(cfg.events->vblank, 12, VideoOutEventKind::Vblank);
	listen(cfg.events->pre_vblank, 13, VideoOutEventKind::PreVblankStart);
	if (g->rate >= 0) CHECK(VideoOutSetFlipRate(1, g->rate) == 0);
}
World Play(World w, PaceMode mode) {
	w.mode = mode;
	g      = &w;
	g_game = {};
	g_now  = 1000 * kMs;
	g_waits = g_go = g_end = false;
	g_follows              = w.follows;
	Graphics::Presenter          presenter(*reinterpret_cast<Graphics::WindowContext*>(g_nothing));
	{
		// (the present thread's first vblank comes at once; it then waits in SleepNano until the port is open)
		g_video_out_driver = std::make_unique<VideoOutDriver>(1280, 720, presenter);
		g_driver           = g_video_out_driver.get();
		const timespec ms {0, 2000000};
		while (!g_waits) syscall(SYS_nanosleep, &ms, nullptr);
		VideoOutSetFlipRateOverride(w.cap);
		Open();
		g_go = true;
		while (!g_end) syscall(SYS_nanosleep, &ms, nullptr);
		(void)g_driver->State().Close(1);
		g_video_out_driver.reset();
	}
	CHECK(w.made == static_cast<int>(w.shown.size()) + w.discarded && w.made == static_cast<int>(w.ready.size()));
	return w;
}

void SameTold(const char* name, const World& paced, const World& before) {
	for (size_t i = 0; i < std::min(paced.told.size(), before.told.size()); i++) {
		if (paced.told[i] == before.told[i]) continue;
		std::printf("%s: at %.3f \"%s\", before at %.3f \"%s\"\n", name, static_cast<double>(paced.told[i].at) / kMs, paced.told[i].what.c_str(), static_cast<double>(before.told[i].at) / kMs,
		            before.told[i].what.c_str());
		CHECK(!"the title is told the same");
	}
	CHECK(paced.told.size() == before.told.size() && before.told.size() > 1000);
}

// The same game with and without. How many of its frames were on the screen a refresh earlier.
int Compare(const char* name, const World& w, bool may_be_earlier = true) {
	g_case            = name;
	const World paced = Play(w, PaceMode::Midway), before = Play(w, PaceMode::Off);
	SameTold(name, paced, before);
	CHECK(paced.shown.size() == before.shown.size() && paced.discarded == before.discarded);
	const int64_t refresh = 1000000000 / w.display_hz;
	int           earlier = 0;
	int64_t       longest = 0, longest_before = 0;
	for (size_t i = 0; i < paced.shown.size(); i++) {
		CHECK(paced.shown[i].frame == before.shown[i].frame && (i == 0 || paced.shown[i].frame > paced.shown[i - 1].frame)); // all of them, in order, once
		const int64_t by = before.shown[i].at - paced.shown[i].at;
		CHECK(by == 0 || std::abs(by - refresh) < 1000); // at its vblank, or the refresh before that
		earlier += by != 0 ? 1 : 0;
		if (i < 20) continue;
		CHECK(w.rate == 0 || paced.shown[i].at - paced.shown[i - 1].at > (w.rate + 1) * 16600000ll); // never for less than its flip rate says
		CHECK(paced.shown[i].at - paced.shown[i - 1].at > 16600000);
		longest        = std::max(longest, paced.shown[i].at - paced.shown[i - 1].at);
		longest_before = std::max(longest_before, before.shown[i].at - before.shown[i - 1].at);
	}
	CHECK(longest < longest_before + refresh + 1000); // (one that came early and is followed by one that did not)
	CHECK(may_be_earlier || earlier == 0);
	if (std::getenv("TABLE") != nullptr) {
		std::printf("%-46s %4d of %4zu frames a refresh earlier, the longest held %5.1f ms, before %5.1f; told %zu things, the same\n", name, earlier, paced.shown.size(),
		            static_cast<double>(longest) / kMs, static_cast<double>(longest_before) / kMs, paced.told.size());
	}
	return earlier;
}
std::function<double(int)> Even(double ms) {
	return [ms](int) { return ms; };
}
std::function<double(int)> Between(double low, double high, unsigned seed) {
	return [=](int i) { return low + (high - low) * static_cast<double>(std::mt19937(seed + static_cast<unsigned>(i))()) / 4294967295.0; };
}

// ---- VRR (vrr.h) ----
struct Events {
	std::vector<int64_t>  at;
	std::vector<uint64_t> what; // the flip's argument, the vblank's number
};
Events Of(const World& w, int queue) {
	Events e;
	for (const Told& t: w.told) {
		uint64_t what = 0;
		int      of   = 0;
		if (std::sscanf(t.what.c_str(), "event %*u of queue %d: %" SCNu64, &of, &what) != 2 || of != queue) continue;
		e.at.push_back(t.at);
		e.what.push_back(what);
	}
	return e;
}
constexpr int64_t kPeriod = 1000000000 / 60, kLongest = 1000000000 / 48;
constexpr int64_t kSlack  = 2 * kLate + 100000; // (videoOut.cpp allows a tenth of a millisecond itself)

// All frames, in order, once, and the title is told of each when it is on the screen.
void ShownOnce(const World& w, bool early = false) { // `early`: one may be there before its flip (earlyFrame.h)
	const Events flips = Of(w, 11);
	CHECK(static_cast<int>(w.shown.size()) == w.frames && w.discarded == 0 && flips.at.size() == w.shown.size());
	for (size_t i = 0; i < w.shown.size(); i++) {
		CHECK(w.shown[i].frame == static_cast<int>(i) && flips.what[i] == i);
		CHECK(w.shown[i].at >= w.ready[i] && (flips.at[i] == w.shown[i].at || (early && flips.at[i] > w.shown[i].at && flips.at[i] - w.shown[i].at < kPeriod)));
	}
}
// The vblanks: numbered without a gap, a millisecond apart at least, a period at most, or, while a flip is pending, the longest that the display holds a picture.
int VblanksKeep(const World& w) {
	const Events vblanks = Of(w, 12);
	int          held    = 0;
	CHECK(vblanks.at.size() > 100 && Of(w, 13).at.size() - vblanks.at.size() <= 1);
	for (size_t i = 1; i < vblanks.at.size(); i++) {
		const int64_t gap = vblanks.at[i] - vblanks.at[i - 1], due = vblanks.at[i - 1] + kPeriod;
		CHECK(vblanks.what[i] == vblanks.what[i - 1] + 1);
		CHECK(gap >= kMs - 1000 && gap <= kLongest + kSlack);
		if (gap <= kPeriod + kSlack) continue;
		held++;
		bool pending = false;
		for (size_t f = 0; f < w.shown.size() && w.asked[f] <= due + kSlack; f++) pending = pending || w.shown[f].at > due;
		CHECK(pending);
	}
	return held;
}
// A frame is on the screen as soon as it is ready and its turn has come: after the one before it, by the flip rate and by the display's highest refresh.
void ShownWhenReady(const World& w, const std::function<int(size_t)>& rate) {
	for (size_t i = 1; i < w.shown.size(); i++) {
		const int64_t turn = w.shown[i - 1].at + std::max((rate(i) + 1) * kPeriod, static_cast<int64_t>(1000000000 / w.display_hz));
		CHECK(w.shown[i].at >= turn - 101000);
		CHECK(w.shown[i].at <= std::max(turn, w.ready[i]) + kMs + kSlack); // (two vblanks are a millisecond apart)
	}
}
World Follow(const char* name, World w) {
	g_case    = name;
	w.follows = true;
	return Play(w, PaceMode::Midway);
}
void VrrFollowsTheFrames() {
	int held = 0;
	for (const auto& [name, cost]: {std::pair {"VRR: 52 frames a second", Even(1000 / 52.0)}, {"VRR: 45 to 61", Between(16.4, 22.2, 1)}, {"VRR: faster than the title's vblanks", Even(5)},
	                                {"VRR: 25 to 125", Between(8, 40, 3)}}) {
		for (const int waiting: {1, 2, 3}) {
			for (const int rate: {0, 1, 2}) {
				const World w = Follow(name, {.cost = cost, .rate = rate, .waiting = waiting, .gpu = waiting != 2});
				ShownOnce(w);
				ShownWhenReady(w, [rate](size_t) { return rate; });
				held += VblanksKeep(w);
			}
		}
	}
	CHECK(held > 100);
	// A display that takes no two pictures so close as the title's vblanks: a vblank may come between, and shows nothing.
	const World slow = Follow("VRR: a 40 Hz display", {.display_hz = 40, .cost = Even(5)});
	ShownOnce(slow);
	ShownWhenReady(slow, [](size_t) { return 0; });
	// A title that asks for no flip has its vblanks a period apart.
	World rests {.cost = Even(12)};
	for (int i = 5; i < 300; i += 20) rests.rest[i] = 90;
	const World rested = Follow("VRR: nothing pending", rests);
	ShownOnce(rested);
	(void)VblanksKeep(rested);
	const Events vblanks = Of(rested, 12);
	for (size_t f = 1; f < rested.shown.size(); f++) {
		if (rested.asked[f] - rested.shown[f - 1].at < 80 * kMs) continue;
		CHECK(std::count_if(vblanks.at.begin(), vblanks.at.end(), [&](int64_t at) { return at > rested.shown[f - 1].at && at <= rested.shown[f - 1].at + 84 * kMs; }) == 5);
	}
	// The player's cap of 40 (KYTY_FLIP_RATE=40): 25 ms by time, whatever the title asks for; every frame, and its vblanks as ever.
	for (const auto& [name, cost]: {std::pair {"VRR: 40 of more", Even(9)}, {"VRR: 40 of 45 to 61", Between(16.4, 22.2, 1)}, {"VRR: 40 of 25 to 125", Between(8, 40, 3)}}) {
		for (const int rate: {-1, 0, 1}) {
			const World w = Follow(name, {.cap = Vrr::CAP_40, .cost = cost, .rate = rate});
			ShownOnce(w);
			(void)VblanksKeep(w);
			for (size_t i = 1; i < w.shown.size(); i++) {
				const int64_t turn = w.shown[i - 1].at + 25 * kMs;
				CHECK(w.shown[i].at >= turn - 101000 && w.shown[i].at <= std::max(turn, w.ready[i]) + kMs + kSlack);
			}
			for (const double told: w.frame_told) CHECK(std::abs(told - 0.025) < 1e-9);
		}
	}
	// On a screen that cannot: every second vblank, as with a cap of 30.
	for (const bool vrr: {true, false}) {
		World no {.display_hz = vrr ? 60u : 120u, .follows = vrr, .cap = Vrr::CAP_40, .cost = Even(9), .rate = 0}, thirty = no;
		thirty.cap = 1;
		g_case     = "40 on a screen that cannot";
		const World a = Play(no, PaceMode::Midway), b = Play(thirty, PaceMode::Midway);
		SameTold(g_case, a, b);
		for (const double told: a.frame_told) CHECK(std::abs(told - 2 / 60.0) < 1e-9);
	}
	// The flip rate changes while frames wait. (A frame has the rate that holds when it goes out.)
	World            changes {.cost = Between(14, 24, 5), .waiting = 2};
	std::vector<std::pair<int64_t, int>> rates {{0, 0}};
	for (int i = 10; i < 300; i += 13) {
		changes.then[i] = [i, &rates] {
			CHECK(VideoOutSetFlipRate(1, i % 3) == 0);
			rates.emplace_back(g_now, i % 3);
		};
	}
	const World changed = Follow("VRR: the flip rate changes", changes);
	ShownOnce(changed);
	(void)VblanksKeep(changed);
	ShownWhenReady(changed, [&](size_t i) {
		int rate = 0;
		for (const auto& [at, to]: rates) rate = at < changed.shown[i].at ? to : rate;
		return rate;
	});
}
// Steam's frame limit, without frame generation. Without one, or with KYTY_DISPLAY_PACE=0, a game is shown and told to the nanosecond what it was before Kyty
// knew of it: by the display's highest rate alone. With one no picture is on the screen for a shorter time than the limit says.
void VrrAndTheLimit() {
	for (const auto& [name, cost]: {std::pair {"VRR and a limit: 52 a second", Even(1000 / 52.0)}, {"VRR and a limit: 45 to 61", Between(16.4, 22.2, 1)}, {"VRR and a limit: fast", Even(5)},
	                                {"VRR and a limit: 25 to 125", Between(8, 40, 3)}}) {
		for (const uint32_t display_hz: {60u, 90u, 120u, 144u}) {
			const World plain = Follow(name, {.display_hz = display_hz, .by_display = false, .cost = cost});
			ShownOnce(plain);
			ShownWhenReady(plain, [](size_t) { return 0; });
			for (const uint32_t limit: {0u, 30u, 60u, 120u, 4000000000u}) {
				for (const bool by_display: {true, false}) {
					const World w = Follow(name, {.display_hz = display_hz, .limit = limit, .by_display = by_display, .cost = cost});
					ShownOnce(w);
					if (!by_display || limit == 0 || limit >= 60) { // (60 is what the title's vblanks allow anyway)
						SameTold(name, w, plain);
						for (size_t i = 0; i < w.shown.size(); i++) CHECK(w.shown[i].at == plain.shown[i].at);
						continue;
					}
					for (size_t i = 1; i < w.shown.size(); i++) CHECK(w.shown[i].at - w.shown[i - 1].at >= 1000000000 / limit - 101000);
				}
			}
		}
	}
}
// VRR comes and goes while the title runs, at any point of a vblank: every frame is shown once, in order, no vblank is left out, and without VRR they come a
// period apart again, whatever the frames do.
void VrrComesAndGoes() {
	for (const bool pace: {true, false}) {
		for (unsigned seed = 0; seed < 12; seed++) {
			g_case = "VRR comes and goes";
			World w {.follows = seed % 2 != 0, .cost = seed % 3 == 0 ? Even(9) : Between(12, 30, 20 + seed), .rate = static_cast<int>(seed % 4 == 3), .waiting = 1 + static_cast<int>(seed % 3)};
			std::vector<int64_t> changes {0};
			for (int at = 200; at < 9000; at += 230 + static_cast<int>(std::mt19937(seed * 100 + static_cast<unsigned>(at))() % 97)) {
				w.at[at] = [&changes] {
					g_follows = !g_follows;
					changes.push_back(g_now);
				};
			}
			const World played = Play(w, pace ? PaceMode::Midway : PaceMode::Off);
			ShownOnce(played, pace);
			const Events vblanks = Of(played, 12);
			int          even    = 0;
			for (size_t i = 2; i < vblanks.at.size(); i++) {
				const int64_t gap = vblanks.at[i] - vblanks.at[i - 1];
				CHECK(vblanks.what[i] == vblanks.what[i - 1] + 1 && gap <= kLongest + kPeriod);
				const auto last    = std::upper_bound(changes.begin(), changes.end(), vblanks.at[i]) - 1; // the change before it; the first is the start
				const bool follows = w.follows != ((last - changes.begin()) % 2 != 0);
				if (follows || *last >= vblanks.at[i - 2]) continue;
				CHECK(std::abs(gap - kPeriod) <= kSlack);
				even++;
			}
			CHECK(even > 100);
		}
	}
}
// The port is closed while frames wait: nothing of the former port is shown or told, and the vblanks go on. (Closed between a vblank and its flip, by another
// thread, is not played: for that there is m_vrr_skip_serial.)
void VrrAndAClosedPort() {
	for (int at = 1000; at < 1060; at++) {
		g_case = "VRR: closed";
		World w {.follows = true, .cost = Between(16.4, 22.2, 9), .waiting = 2};
		w.at[at] = [] {
			(void)g_driver->State().Close(1);
			Open();
			g_game.done = -1; // (what it was at is lost)
			g_game.Begin();
		};
		const World  played = Play(w, PaceMode::Midway);
		const Events flips  = Of(played, 11);
		CHECK(flips.at.size() == played.shown.size());
		for (size_t i = 1; i < played.shown.size(); i++) CHECK(played.shown[i].frame > played.shown[i - 1].frame);
		const Events vblanks = Of(played, 12);
		for (size_t i = 5; i < vblanks.at.size(); i++) CHECK(vblanks.at[i] - vblanks.at[i - 5] > 2 * kPeriod);
	}
}
} // namespace

int main() {
	setvbuf(stdout, nullptr, _IOLBF, 0);
	// Uneven against the vblanks: it is used, and the title does not know.
	CHECK(Compare("52 frames a second", {.cost = Even(1000 / 52.0)}) > 40);
	CHECK(Compare("31.6 frames a second", {.cost = Even(1000 / 31.6)}) > 40);
	CHECK(Compare("45 to 61", {.cost = Between(16.4, 22.2, 1)}) > 40);
	CHECK(Compare("45 to 61, flips by call", {.cost = Between(16.4, 22.2, 2), .gpu = false}) > 40);
	CHECK(Compare("one flip waits", {.cost = Between(8, 30, 3), .waiting = 1}) > 20);
	CHECK(Compare("three wait", {.cost = Between(8, 30, 4), .waiting = 3}) > 20);
	CHECK(Compare("flip rate 1, 27 a second", {.cost = Even(1000 / 27.0), .rate = 1}) > 40);
	for (unsigned seed = 10; seed < 40; seed++) (void)Compare("anything", {.cost = Between(2, 60, seed), .rate = static_cast<int>(seed % 3), .waiting = 1 + static_cast<int>(seed % 2), .gpu = seed % 5 != 0});
	// The flip rate changes while frames wait.
	World changes {.cost = Between(14, 24, 5), .waiting = 2};
	for (int i = 10; i < 300; i += 13) changes.then[i] = [i] { CHECK(VideoOutSetFlipRate(1, i % 3) == 0); };
	(void)Compare("the flip rate changes", changes);
	// The player's cap holds in a title that never sets a flip rate, from its first frame and after it has closed its port and opened it again; one that
	// asks for every vblank is capped too, and both are told what a title is that asks for that rate itself.
	{
		World asks {.cost = Even(9), .rate = 1};
		asks.at[1500] = [] {
			(void)g_driver->State().Close(1);
			Open();
			g_game.done = -1; // (what it was at is lost)
			g_game.Begin();
		};
		World never = asks, wants_all = asks;
		never.cap = wants_all.cap = 1;
		never.rate                = -1;
		wants_all.rate            = 0;
		for (const PaceMode mode: {PaceMode::Midway, PaceMode::Off}) {
			g_case                = "capped at the start";
			const World own       = Play(asks, mode);
			for (const World& w: {Play(never, mode), Play(wants_all, mode)}) {
				SameTold("capped at the start", w, own);
				CHECK(w.shown.size() == own.shown.size() && w.shown.size() > 200);
				int closer = 0; // (the port's first frame is due at once)
				for (size_t i = 1; i < w.shown.size(); i++) closer += w.shown[i].at - w.shown[i - 1].at < 2 * 16600000ll ? 1 : 0;
				CHECK(closer <= 1);
			}
		}
	}
	// The title's time step is told how short a frame may be: by the cap, by the title's own rate without one, 0 while it has named none.
	for (const auto& [cap, rate, vblanks]: {std::tuple {-1, 1, 2}, {-1, 0, 1}, {-1, -1, 0}, {0, 1, 1}, {1, 0, 2}, {2, -1, 3}}) {
		for (const bool vrr: {false, true}) {
			g_case        = "the shortest frame";
			const World w = Play({.follows = vrr, .cap = cap, .cost = Even(9), .rate = rate}, PaceMode::Midway);
			CHECK(w.frame_told.size() > 200);
			for (const double told: w.frame_told) CHECK(std::abs(told - vblanks / 60.0) < 1e-9);
		}
	}
	// Even ones stay as they are.
	CHECK(Compare("60, ready in good time", {.cost = Even(9), .waiting = 1}) == 0);
	CHECK(Compare("30 by its flip rate", {.cost = Between(18, 26, 6), .rate = 1, .waiting = 1}) == 0);
	const auto mid = Compare("30, ready about the middle of a vblank", {.cost = Between(22, 28, 7), .waiting = 1});
	CHECK(mid <= 20); // (until it is known to be even)
	// Where there is nothing between two vblanks, or somebody else's turn.
	const auto uneven = Between(16.4, 22.2, 8);
	(void)Compare("a 60 Hz screen", {.display_hz = 60, .cost = uneven}, false);
	(void)Compare("a 144 Hz screen", {.display_hz = 144, .cost = uneven}, false);
	(void)Compare("VRR in use on the display", {.vrr = true, .cost = uneven}, false);
	(void)Compare("frame generation", {.framegen = true, .cost = uneven}, false);
	CHECK(Compare("a 240 Hz screen", {.display_hz = 240, .cost = uneven}) > 20);
	// A vblank whose work took so long that the refresh before the next one has passed: no frame goes out between two refreshes.
	{
		g_case        = "slow";
		const World w = Play({.cost = Between(16.4, 22.2, 11), .slow = 5}, PaceMode::Midway);
		int         early = 0;
		for (const Shown& s: w.shown) {
			const int64_t refresh = w.Refresh(s);
			CHECK(std::abs(s.at - w.shown[0].at - refresh * 1000000000 / 120) < 1000);
			early += refresh % 2 != 0 ? 1 : 0;
		}
		CHECK(early > 40);
	}
	// The port is closed while frames wait, at any point of a vblank: one of them may be on the screen already. Nothing is shown or freed twice, or kept.
	int on_screen = 0;
	for (int at = 1000; at < 1060; at++) {
		g_case = "closed";
		World w {.cost = Between(16.4, 22.2, 9), .waiting = 2};
		w.at[at] = [] {
			(void)g_driver->State().Close(1);
			Open();
			g_game.done = -1; // (what it was at is lost)
			g_game.Begin();
		};
		const World paced = Play(w, PaceMode::Midway), before = Play(w, PaceMode::Off);
		SameTold("closed", paced, before);
		CHECK(paced.shown.size() >= before.shown.size() && paced.shown.size() <= before.shown.size() + 1);
		on_screen += static_cast<int>(paced.shown.size() - before.shown.size());
	}
	CHECK(on_screen > 5);
	VrrFollowsTheFrames();
	VrrAndTheLimit();
	VrrComesAndGoes();
	VrrAndAClosedPort();
	std::puts("VideoOutTitleTests: ok");
	return 0;
}
