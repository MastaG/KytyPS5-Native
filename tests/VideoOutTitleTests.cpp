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

#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <sys/syscall.h>
#include <sys/wait.h>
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
	bool                             by_vblank = false; // it begins a frame at a vblank, no more than one at each
	bool                             group     = false; // a second port's flips go out with the TV's (sceVideoOutSetFlipMaster), one with each
	std::map<int, double>            rest;       // before it begins that frame it does nothing for so many milliseconds, and no flip is pending
	std::map<int, std::function<void()>> then;      // before its flip of that number
	std::map<int, std::function<void()>> at;        // after so many milliseconds
	int                              early = -1;    // that frame's flip is released while its copy is being recorded
	std::function<int(int)>          copied;        // each frame is copied ahead of its flip, by a GPU that is done with that so many milliseconds after the flip's release

	std::vector<Told>  told;
	std::vector<Shown> shown;
	std::vector<int64_t> asked, ready; // when each frame's flip was asked for, and when the frame was done
	int                made = 0, discarded = 0, between = 0;
	std::vector<double> frame_told; // the shortest frame that the title's time step was told of at each vblank (loader/timeStep.h)
	[[nodiscard]] int64_t Refresh(const Shown& s) const { return std::llround(static_cast<double>(s.at - shown[0].at) * 1e-9 * display_hz); } // (the first is at a vblank)
};
World*                         g = nullptr;
std::atomic<int64_t>           g_now {0};
std::atomic<int64_t>           g_lost {0}; // the thread that next reads the process time loses the CPU for so long just before, once
std::atomic<bool>              g_waits {false}, g_go {false}, g_end {false}, g_follows {false};
std::atomic<bool>              g_sees {false}; // the title is told of VRR (Vrr::Told)
std::atomic<bool>              g_sees_at_120 {true}; // ... in its 120 Hz mode too
std::atomic<int>               g_lowest {0};         // not 0: `clamped`, and the screen's lowest rate
Libs::VideoOut::VideoOutDriver* g_driver = nullptr;
const char*                    g_case   = "";
alignas(64) std::byte          g_nothing[1 << 16]; // stands for the parts that are only passed on
std::vector<Common::UniqueFunction<void>> g_deferred; // what waits for the GPU (CommandScheduler::DeferPresentationCompletion)
int                            g_woken = 0;          // GuestGpu::Wake
std::function<void()>          g_recording;          // while a frame is copied (Presenter::PrepareFrame)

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
	uint64_t vblank  = 0; // the one it began its last frame at
	struct Copy {
		int64_t                      at = 0; // the GPU is done with it then
		int                          index = 0;
		Common::UniqueFunction<void> done;
	};
	std::deque<Copy> copies; // of released flips
	int              held = 0; // milliseconds in which the GPU waited for a buffer

	static VideoOutConfig& Port() { return *g_driver->State().Get(1); }
	static void Say(std::string what) { if (!g_end) g->told.push_back({g_now, std::move(what)}); }
	void Begin() {
		if (done >= 0 || frame >= g->frames || g_now < rests) return;
		VideoOutFlipStatus status;
		CHECK(VideoOutGetFlipStatus(1, &status) == 0);
		if (status.flipPendingNum >= g->waiting) return;
		if (g->by_vblank) {
			VideoOutVblankStatus now;
			CHECK(VideoOutGetVblankStatus(1, &now) == 0);
			if (now.count == vblank) return;
			vblank = now.count;
		}
		if (const auto it = g->rest.find(frame); it != g->rest.end() && status.flipPendingNum == 0) {
			rests = g_now + static_cast<int64_t>(it->second * kMs);
			g->rest.erase(it);
			return;
		}
		if (const auto it = g->then.find(frame); it != g->then.end()) it->second();
		const bool master = Port().slave_count != 0;
		if (uint64_t with = 0; master) { // (it shows black)
			CHECK(ReserveFlipRequest(g_driver->State(), 2, VIDEO_OUT_BUFFER_INDEX_BLACK, VIDEO_OUT_FLIP_MODE_SLAVE, frame, FlipRequestSource::Cpu, with) == 0);
			(void)g_driver->PrepareFlip(with, *reinterpret_cast<Graphics::CommandBuffer*>(g_nothing));
			g_driver->CompleteFlip(with);
		}
		CHECK(ReserveFlipRequest(g_driver->State(), 1, frame % 3, master ? VIDEO_OUT_FLIP_MODE_MASTER : VIDEO_OUT_FLIP_MODE_VSYNC, frame, g->gpu ? FlipRequestSource::GpuEop : FlipRequestSource::Cpu, request) == 0);
		g->asked.push_back(g_now);
		if (g->copied) {
			// The title's work for this frame is with the GPU, and the copy behind it. It holds nothing yet: that work may have to wait for the buffer itself.
			const bool before = g_driver->IsSafeForRendering(1, frame % 3);
			const bool early  = frame == g->early;
			if (early) g_recording = [this] { Release(); };
			CHECK(g_driver->PrepareFlipAhead(EopFlipContext(request), *reinterpret_cast<Graphics::CommandBuffer*>(g_nothing)) && g_deferred.size() == 1);
			g_recording = nullptr;
			CHECK(g_driver->IsSafeForRendering(1, frame % 3) == (before && !early));
			if (early) {
				Released();
				return;
			}
		}
		done = g_now + static_cast<int64_t>(g->cost(frame) * kMs);
	}
	void Release() {
		uint64_t taken = 0;
		CHECK(g_driver->State().GetFlipQueue().TakeEopFlip(EopFlipContext(request), taken) && taken == request);
	}
	void Released() {
		CHECK(g_driver->PrepareFlip(request, *reinterpret_cast<Graphics::CommandBuffer*>(g_nothing)) == !g->copied);
		if (g->copied) {
			copies.push_back({g_now + g->copied(frame) * kMs, frame % 3, std::move(g_deferred.back())});
			g_deferred.pop_back();
		}
		g_driver->CompleteFlip(request);
		g->ready.push_back(g_now);
		done = -1;
		frame++;
	}
	void Work() {
		while (!copies.empty() && copies.front().at <= g_now) {
			const int index = copies.front().index;
			CHECK(!g_driver->IsSafeForRendering(1, index));
			g_woken = 0;
			copies.front().done();
			copies.pop_front();
			CHECK(g_woken == 1);
		}
		for (const Copy& copy: copies) { // whatever is on the screen by now
			CHECK(!g_driver->IsSafeForRendering(1, copy.index) && std::atomic_ref<uint64_t>(Port().labels[static_cast<size_t>(copy.index)]).load() == 1);
		}
		if (done >= 0 && g_now >= done && g->copied && std::atomic_ref<uint64_t>(Port().labels[static_cast<size_t>(frame % 3)]).load() != 0) {
			CHECK(++held < 1000); // (the GPU waits for the label before it draws the frame)
			done = g_now + kMs;
		}
		if (done >= 0 && g_now >= done) {
			if (g->gpu) Release();
			Released();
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
uint64_t KYTY_SYSV_ABI KernelGetProcessTime() {
	g_now += g_lost.exchange(0);
	return static_cast<uint64_t>(g_now / 1000);
}
uint64_t KYTY_SYSV_ABI KernelGetProcessTimeCounter() { return static_cast<uint64_t>(g_now.load()); }
uint64_t KYTY_SYSV_ABI KernelGetProcessTimeCounterFrequency() { return 1000000000; }
namespace Memory {
std::vector<uint64_t> g_plain; // the sizes of what was asked for
uint64_t              AllocateRuntimeMemory(uint64_t, uint64_t size, Common::VirtualMemory::Mode, const char*, bool) {
	g_plain.push_back(size);
	return uint64_t {g_plain.size()} << 32u;
}
} // namespace Memory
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
bool               g_vr = false;
bool               VrEnabled() { return g_vr; }
LogDirection       GetPrintfDirection() { return LogDirection::Silent; }
} // namespace Config
namespace Picture::Control {
FrameGen::PaceSettings ReadPaceSettings() { return {.mode = g->mode}; }
LedgerMode             ReadLedgerMode() { return LedgerMode::Off; }
} // namespace Picture::Control
namespace Picture::Run {
FrameGenMode FrameGen() { return FrameGenMode::Off; }
void         FgNoteFlip(int) {}
void         NoteTitleHdr(bool) {}
void         ModeSizesChanged() {}
uint64_t     FgFlipGuides(uint64_t, int) { return 0; }
void         FgAddDisplayBuffer(uint64_t, uint64_t) {}
} // namespace Picture::Run
namespace Loader {
bool SystemContentParamSfoGetInt(const char*, int32_t*) { return false; }
} // namespace Loader
namespace Loader::RenderModeTable {
bool AtOutputStatus(uint64_t) { return false; }
} // namespace Loader::RenderModeTable
namespace Loader::TimeStep {
bool Active() { return true; }
void Keep(double frame) { g->frame_told.push_back(frame); }
} // namespace Loader::TimeStep
namespace Libs::VideoOut {
namespace Vrr {
void     Start() {}
bool     Active() { return g_follows; }
bool     InUseOnDisplay() { return g->vrr || g_follows; }
Tell     Telling() { return Tell::Clamped; }
TitleRange Told(bool high) { // (vrr.cpp: VideoOutGamescopeTests)
	if (g_sees && g_lowest != 0) return RangeFor(Tell::Clamped, {static_cast<uint16_t>(g_lowest.load()), 120}, 120, high);
	return g_sees && (!high || g_sees_at_120) ? RangeFor(Tell::Console, {40, 120}, 120, high) : TitleRange {};
}
uint32_t DisplayHz() { return g->display_hz; }
bool     ByDisplay() { return g->by_display; }
double   PictureHz() { return PictureHz(g->display_hz, ByDisplay() ? g->limit : 0, InUseOnDisplay()); } // (vrr.cpp: VideoOutGamescopeTests)
void     SetPegged(bool) {}
void     NoteVblankHz(uint32_t) {}
bool     g_headset = false; // vblanks are a headset's
void     SetHeadset(bool on) { g_headset = on; }
} // namespace Vrr
namespace DisplayVblank {
Settings Chosen() { return {.follow = false}; }
bool     Read(Reading*) { return false; }
} // namespace DisplayVblank
} // namespace Libs::VideoOut
// The headset's side: what a title registered and gave for a flip, and what comes out for the headset.
namespace Libs::Hmd2 {
ReprojectionPicture g_registered, g_given;
bool                GetRegisteredPicture(const void*, ReprojectionPicture& out) {
	out = g_registered;
	return true;
}
ReprojectionPicture TakeFlipPicture(int32_t, int64_t, const ReprojectionPicture&) { return g_given; }
void                DropFlipPictures() {}
bool                InVrMode() { return false; }
} // namespace Libs::Hmd2
namespace Libs::Vr {
vk::Extent2D                              g_eye_size;
bool                                      g_spreads_out = false; // a headset app does
int                                       g_black       = 0;
std::shared_ptr<const Hmd2::SpreadTables> g_tables; // what went out with the picture
vk::Extent2D HeadsetEyeSize() { return g_eye_size; }
bool         HeadsetSpreadsOut() { return g_spreads_out; }
HeadReading  ReadHead() { return {}; }
void         PictureHead(const std::optional<HeadReading>&, const std::optional<FieldOfView>&, std::shared_ptr<const Hmd2::SpreadTables> tables) { g_tables = std::move(tables); }
void         ShowInHeadset(Graphics::CommandBuffer&, Graphics::Presenter::Frame* frame, bool) { g_black += frame == nullptr ? 1 : 0; }
void         HeadsetShowsNothing() {}
} // namespace Libs::Vr
namespace Libs::Link {
bool g_asks = false; // an app of KytyLink's has not got the last picture
bool TakesScreen() { return g_asks; }
bool AsksForScreen() { return g_asks; }
} // namespace Libs::Link
namespace Libs::Graphics {
void TileGetTextureTotalSize(Prospero::BufferFormat, uint32_t width, uint32_t height, uint32_t, uint32_t, Prospero::TileMode, bool, TileSizeAlign& total) { total.size = width * height * 4; }
bool PerformanceOverlayEnabled() noexcept { return false; }
void PerformanceOverlayRecordFlip(uint32_t, uint32_t) noexcept {}
void RenderDocOnGuestFlip(RenderContext&) {}
void ImageInfo::UpdateSize() {
	data.size               = 8u << 20u;
	tiling.block.block_size = 65536;
	pitch                   = extent.width;
}
void GuestGpu::Wake() { g_woken++; }
void CommandScheduler::DeferPresentationCompletion(Common::UniqueFunction<void>&& operation) { g_deferred.push_back(std::move(operation)); }
GuestGpu& RenderContext::GetGpu() const { return *reinterpret_cast<GuestGpu*>(g_nothing); }
int  g_graphics_asked = 0;
void CommandScheduler::NeedGraphics() { g_graphics_asked++; }
namespace FrameGen {
bool   Enabled() { return g->framegen; }
double g_held = 0;
double GameHeld() { return g_held; }
void   NoteGameFrame(double, double) {}
} // namespace FrameGen
namespace NativeGpu {
int  DisplayCopyMode() { return 0; }
double ShadowGfxBusySeconds() { return 0; }
void ShadowFlipStats(double) {}
bool PrimaryRendering() { return false; }
bool TiledImportCarveWanted() { return false; }
bool DccCompareCarveWanted() { return false; }
bool ShadowDisplayPlain(uint64_t, uint32_t, uint64_t*) { return false; }
void ShadowYieldGfxRing() {}
bool ShadowShowsNativeFrames() { return g->copied != nullptr; }
int  ShadowDisplayPlainCarried(uint64_t, uint32_t, uint64_t*) { return 0; }
bool ShadowDisplayWithoutDcc(uint64_t, uint64_t) { return false; }
void ShadowNoteFlipContext(uint32_t, uint64_t) {}
void ShadowOnFlip(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
// The copy of a headset picture as it was asked for; the spans are kept beside it.
struct Copied {
	NativeEyePicture                     picture;
	std::vector<std::array<uint32_t, 8>> eyes;
	std::vector<float>                   map;
	std::vector<NativeEyeLayer>          layers;
	std::vector<EyePixelPlace>           places;
} g_copied;
const char* g_copy_fails = nullptr;
const char* ShadowCopyEyes(const NativeEyePicture& p) {
	g_copied = {p, {p.eyes.begin(), p.eyes.end()}, {p.map.begin(), p.map.end()}, {p.layers.begin(), p.layers.end()}, {p.places.begin(), p.places.end()}};
	return g_copy_fails;
}
} // namespace NativeGpu

struct Presenter::Frame {
	int number;
};
struct Presenter::Impl {};
Presenter::Presenter(WindowContext&): m_impl(std::make_unique<Impl>()) {}
Presenter::~Presenter() = default;
void Presenter::Capture(CommandBuffer&, Frame&) {} // (no title asks for a screenshot here)
void Presenter::Mark(CommandBuffer&, Frame&) {} // (nothing is marked here)
bool Presenter::SourceOnGpu(const ImageInfo&) const { return true; }
HeadsetPicture    g_headset_frame = HeadsetPicture::None;
Presenter::Frame& Presenter::PrepareFrame(CommandBuffer&, const ImageInfo&, uint64_t, HeadsetPicture picture) {
	if (g_recording) g_recording();
	if (picture != HeadsetPicture::None) { // (not one of the game's)
		g_headset_frame = picture;
		return *new Frame {-1};
	}
	return *new Frame {g->made++};
}
Presenter::Frame& Presenter::PrepareBlankFrame(uint32_t, uint32_t, bool, CommandBuffer*) { return *new Frame {-1}; }
void              Presenter::SetFrameGuides(Frame&, uint64_t) {}
void              Presenter::Discard(Frame& f) {
	g->discarded += f.number >= 0 ? 1 : 0;
	delete &f;
}
void Presenter::Stream(Frame&, bool) {} // to KytyLink's app
void Presenter::Present(Frame& f) { delete &f; }
void Presenter::Present(std::span<const Layer> layers) {
	CHECK(layers.size() == 1 || (g->group && layers.size() == 2 && layers[1].frame->number < 0)); // (in the order of their buses: the TV's first)
	g->shown.push_back({g_now, layers[0].frame->number});
	if (g->slow != 0 && g->Refresh(g->shown.back()) % 2 != 0 && ++g->between % g->slow == 0) Pass(22 * kMs);
	for (const Layer& layer: layers) delete layer.frame; // (they are the presenter's from now on: ASan sees who touches one after this)
}
int              g_once_more = 0; // so often was the last frame drawn again
bool             Presenter::PresentLastFrame() { return ++g_once_more != 0; }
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
	listen(cfg.events->vrr_status, 14, VideoOutEventKind::VrrStatus);
	if (g->rate >= 0) CHECK(VideoOutSetFlipRate(1, g->rate) == 0);
	if (g->group) {
		CHECK(port.Open(VIDEO_OUT_BUS_TYPE_OVERLAY, 0) == 2 && VideoOutSetFlipMaster(2, 1) == 0);
		auto& second = *port.Get(2);
		second.events->flip.push_back(std::make_shared<VideoOutEventRegistration>(VideoOutEventRegistration {21, second.events, VideoOutEventKind::Flip}));
	}
}
World Play(World w, PaceMode mode) {
	w.mode = mode;
	g      = &w;
	g_game = {};
	g_now  = 1000 * kMs;
	g_waits = g_go = g_end = false;
	g_follows              = w.follows;
	g_sees                 = false;
	g_sees_at_120          = true;
	VideoOutSetFlipRateOverride(w.cap); // (as a start has it: nothing of the run before)
	Graphics::Presenter          presenter(*reinterpret_cast<Graphics::WindowContext*>(g_nothing));
	{
		// (the present thread's first vblank comes at once; it then waits in SleepNano until the port is open)
		g_video_out_driver = std::make_unique<VideoOutDriver>(1280, 720, presenter);
		g_driver           = g_video_out_driver.get();
		const timespec ms {0, 2000000};
		while (!g_waits) syscall(SYS_nanosleep, &ms, nullptr);
		Open();
		g_go = true;
		while (!g_end) syscall(SYS_nanosleep, &ms, nullptr);
		if (w.group) (void)g_driver->State().Close(2);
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
// The next vblank and flip are counted from when the last were due, not from when the thread woke for them, so they may come
// closer to it by its lateness, as far as that is made up for (videoOut.cpp, kVrrAnchorMax). Not with KYTY_VRR_ANCHOR=0.
int64_t CountedEarlier() {
	static const bool off = std::getenv("KYTY_VRR_ANCHOR") != nullptr && std::strcmp(std::getenv("KYTY_VRR_ANCHOR"), "0") == 0;
	return off ? 0 : 500000;
}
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
		CHECK(gap >= kMs - CountedEarlier() - 1000 && gap <= kLongest + kSlack);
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
		CHECK(w.shown[i].at >= turn - 101000 - CountedEarlier());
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
				CHECK(w.shown[i].at >= turn - 101000 - CountedEarlier() && w.shown[i].at <= std::max(turn, w.ready[i]) + kMs + kSlack);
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
// ---- Unlocked (Vrr::UnlockedActs) ----
double PerSecond(const std::vector<int64_t>& at) { return static_cast<double>(at.size() - 1) * 1e9 / static_cast<double>(at.back() - at.front()); }
// No vblank is left out, and from the vblank `from` on they are a period apart.
void VblanksSteady(const World& w, size_t from = 1) {
	const Events vblanks = Of(w, 12);
	CHECK(vblanks.at.size() > 100 && Of(w, 13).at.size() - vblanks.at.size() <= 1);
	for (size_t i = 1; i < vblanks.at.size(); i++) {
		CHECK(vblanks.what[i] == vblanks.what[i - 1] + 1);
		if (i >= from) CHECK(std::abs(vblanks.at[i] - vblanks.at[i - 1] - kPeriod) <= kSlack);
	}
}
void Unlocked() {
	const int64_t frame = 1000000000 / 120;
	for (const bool vrr: {true, false}) {
		const auto play = [vrr](const char* name, World w) {
			g_case    = name;
			w.follows = vrr;
			w.cap     = Vrr::CAP_UNLOCKED;
			return Play(w, PaceMode::Midway);
		};
		// A game that waits for its flips alone draws up to 120, its vblanks stay at 60 a second; whatever flip rate it asks for.
		for (const int rate: {-1, 0, 1}) {
			for (const uint32_t display_hz: {120u, 144u}) {
				const World  w     = play("Unlocked: fast", {.display_hz = display_hz, .cost = Even(3), .frames = 400, .rate = rate});
				const Events flips = Of(w, 11), vblanks = Of(w, 12);
				ShownOnce(w);
				VblanksSteady(w);
				CHECK(PerSecond(flips.at) > 119 && PerSecond(flips.at) < 120.5);
				CHECK(std::abs(PerSecond(vblanks.at) - 60) < 0.05);
				for (size_t i = 1; i < w.shown.size(); i++) CHECK(w.shown[i].at - w.shown[i - 1].at >= frame - 101000);
				for (const double told: w.frame_told) CHECK(std::abs(told - 1.0 / 120) < 1e-9);
			}
		}
		// One that waits for vblanks stays at 60, at its right speed.
		const World paced = play("Unlocked: paced by vblanks", {.cost = Even(3), .by_vblank = true});
		ShownOnce(paced);
		VblanksSteady(paced);
		CHECK(std::abs(PerSecond(Of(paced, 11).at) - 60) < 0.3 && std::abs(PerSecond(Of(paced, 12).at) - 60) < 0.05);
		// Between: each frame when it is ready (at a fixed rate at the next tick), the vblanks as ever.
		for (const auto& [name, cost]: {std::pair {"Unlocked: 45", Even(1000 / 45.0)}, {"Unlocked: 83", Even(1000 / 83.0)}, {"Unlocked: 45 to 250", Between(4, 22, 41)}}) {
			for (const int waiting: {1, 2}) {
				const World w = play(name, {.cost = cost, .waiting = waiting, .gpu = waiting == 1});
				ShownOnce(w);
				VblanksSteady(w);
				CHECK(std::abs(PerSecond(Of(w, 12).at) - 60) < 0.05);
				for (size_t i = 1; i < w.shown.size(); i++) {
					const int64_t turn = std::max(w.shown[i - 1].at + frame, w.ready[i]);
					CHECK(w.shown[i].at >= turn - 101000 - CountedEarlier() && w.shown[i].at <= turn + (vrr ? 0 : frame) + kSlack);
				}
			}
		}
		// Chosen and left again in play, at any point of a vblank, for the game's own rate, 60 and 30.
		World switched {.cost = Between(4, 12, 43), .frames = 500};
		int   on = 0;
		for (int at = 150, i = 0; at < 4000; at += 171, i++) {
			switched.at[at] = [i, &on] {
				on += g_unlocked == Vrr::Unlocked::Acts ? 1 : 0;
				VideoOutSetFlipRateOverride(i % 2 != 0 ? Vrr::CAP_UNLOCKED : i % 3 - 1);
			};
		}
		const World back = play("Unlocked: on and off in play", switched);
		ShownOnce(back, true);
		CHECK(on >= 8);
		if (!vrr) VblanksSteady(back); // (at a fixed rate not one of them moves; with VRR and without Unlocked they follow the flips)
		const Events ticks = Of(back, 12);
		for (size_t i = 1; i < ticks.at.size(); i++) {
			const int64_t gap = ticks.at[i] - ticks.at[i - 1];
			CHECK(ticks.what[i] == ticks.what[i - 1] + 1 && gap >= kMs / 2 && gap <= kLongest + kSlack);
		}
		// The screen takes long over a picture that goes out between two vblanks (a frame limit nobody tells Kyty of): the vblanks behind it are late by no more
		// than that, the ones after them are not, and none is lost.
		{
			const World  w       = play("Unlocked: a present that takes long", {.cost = Even(3), .frames = 400, .slow = 5});
			const Events vblanks = Of(w, 12), flips = Of(w, 11);
			size_t       late    = 0;
			CHECK(static_cast<int>(w.shown.size()) == w.frames && w.discarded == 0 && flips.at.size() == w.shown.size());
			for (size_t i = 0; i < w.shown.size(); i++) { // (it is told of a flip when the screen has it)
				CHECK(w.shown[i].frame == static_cast<int>(i) && flips.what[i] == i && w.shown[i].at >= w.ready[i] && flips.at[i] >= w.shown[i].at && flips.at[i] <= w.shown[i].at + 22 * kMs);
			}
			for (size_t i = 1; i < vblanks.at.size(); i++) {
				const int64_t behind = vblanks.at[i] - vblanks.at[1] - static_cast<int64_t>(i - 1) * kPeriod;
				CHECK(vblanks.what[i] == vblanks.what[i - 1] + 1 && behind >= -kSlack && behind <= 22 * kMs + kSlack);
				late += behind > kSlack ? 1 : 0;
			}
			CHECK(w.between >= 50 && late >= 10 && late < vblanks.at.size() / 2);
		}
		// Another port's flips go out with the TV's, and are not faster than its vblanks; once it is on its own again the TV's port is freed.
		{
			World group {.cost = Even(3), .frames = 400, .waiting = 1, .group = true};
			group.then[150]    = [] { CHECK(VideoOutClearFlipMaster(2) == 0); };
			const World  w     = play("Unlocked: a flip master", group);
			const Events flips = Of(w, 11), with = Of(w, 21);
			ShownOnce(w);
			VblanksSteady(w, 160);
			CHECK(with.at.size() == 150);
			for (size_t i = 1; i < with.at.size(); i++) {
				CHECK(with.at[i] == flips.at[i]);
				// (the present thread looks once a round, and the ports were joined within its first)
				CHECK(with.at[i] - with.at[i - 1] >= (i == 1 ? frame : kPeriod) - kSlack);
			}
			CHECK(PerSecond({flips.at.begin() + 160, flips.at.end()}) > 119);
		}
		// The thread loses the CPU: what it missed of 60 ms comes at once, so that none is lost; after 300 ms with VRR it begins again.
		for (const int lost: {60, 300}) {
			World late {.cost = Even(3), .frames = 400};
			late.at[1000]        = [lost] { g_now += lost * kMs; };
			const World  w       = play("Unlocked: lost the CPU", late);
			const Events vblanks = Of(w, 12);
			ShownOnce(w);
			const double missed = static_cast<double>(vblanks.at.back() - vblanks.at.front()) / kPeriod - static_cast<double>(vblanks.at.size() - 1);
			CHECK(vrr && lost > 100 ? std::abs(missed - lost * 0.06) < 1.5 : std::abs(missed) < 0.1);
		}
	}
	// A frame limit between 60 and 120, with VRR.
	g_case          = "Unlocked: a limit of 90";
	const World ninety = Play({.follows = true, .limit = 90, .cap = Vrr::CAP_UNLOCKED, .cost = Even(3)}, PaceMode::Midway);
	ShownOnce(ninety);
	VblanksSteady(ninety);
	CHECK(PerSecond(Of(ninety, 11).at) > 89 && PerSecond(Of(ninety, 11).at) < 90.5);
	for (const double told: ninety.frame_told) CHECK(std::abs(told - 1.0 / 90) < 1e-9);
	// Where it cannot act the title is told, and shown, what a cap of 60 gives, to the nanosecond: a 60 or 90 Hz screen, one that is not known, a limit, frame
	// generation, a headset's port beside the TV's, one whose flips go out with the TV's.
	using Is = Vrr::Unlocked;
	for (const auto& [name, w, why]: {std::tuple {"Unlocked on a 60 Hz screen", World {.display_hz = 60}, Is::Screen}, {"Unlocked on a 90 Hz screen", World {.display_hz = 90}, Is::Screen},
	                                  {"Unlocked: a limit of 60", World {.limit = 60}, Is::FrameLimit}, {"Unlocked: a limit of 40", World {.limit = 40}, Is::FrameLimit},
	                                  {"Unlocked: frame generation", World {.framegen = true}, Is::FrameGeneration}, {"Unlocked: a headset's port", World {.rate = -2}, Is::OwnHighRate},
	                                  {"Unlocked: a second port with the TV's", World {.group = true}, Is::FlipGroup}}) {
		for (const bool vrr: {true, false}) {
			for (const bool fast: {true, false}) {
				World chosen     = w;
				const bool beside = w.rate == -2;
				chosen.follows   = vrr && !beside;
				chosen.cost      = fast ? Even(3) : Between(12, 24, 47);
				chosen.rate      = fast ? 0 : 1;
				chosen.cap       = Vrr::CAP_UNLOCKED;
				World sixty      = chosen;
				sixty.cap        = 0;
				if (w.group) { // (chosen in play: at the start the thread's first look comes before the ports are joined)
					chosen.cap     = 0;
					chosen.at[100] = [] { VideoOutSetFlipRateOverride(Vrr::CAP_UNLOCKED); };
				}
				// The menu's row is told the same reason, chosen or not (of the second port only while it is chosen).
				int asked        = 0;
				chosen.at[1500]  = [&asked, why] { asked += VideoOutUnlocked() == why ? 1 : 0; };
				sixty.at[1500]   = [&asked, why] { asked += VideoOutUnlocked() == (why == Is::FlipGroup ? Is::Acts : why) ? 1 : 0; };
				g_case           = name;
				g_high_rate_ports = beside ? 1 : 0;
				const World a = Play(chosen, PaceMode::Midway), b = Play(sixty, PaceMode::Midway);
				g_high_rate_ports = 0;
				CHECK(asked == 2);
				SameTold(name, a, b);
				CHECK(a.shown.size() == b.shown.size());
				for (const World* run: {&a, &b}) { // (how many there are depends on when the driver is taken down)
					CHECK(run->frame_told.size() > 200);
					for (const double told: run->frame_told) CHECK(told == 1.0 / 60);
				}
				for (size_t i = 0; i < a.shown.size(); i++) CHECK(a.shown[i].at == b.shown[i].at && a.shown[i].frame == b.shown[i].frame);
			}
		}
	}
	// A title's own 120 Hz mode keeps its 120 vblanks.
	for (const bool vrr: {true, false}) {
		World own {.follows = vrr, .cap = Vrr::CAP_UNLOCKED, .cost = Even(3), .frames = 400};
		own.then[0]   = [] { CHECK(VideoOutConfigureOutput(1, 15, nullptr, nullptr, 0) == 0); };
		g_case        = "Unlocked: a title's own 120 Hz mode";
		const World w = Play(own, PaceMode::Midway);
		ShownOnce(w);
		CHECK(std::abs(PerSecond(Of(w, 11).at) - 119.6) < 1 && std::abs(PerSecond(Of(w, 12).at) - 119.6) < 1);
	}
	// VRR comes and goes while it acts: every frame once, and a vblank and a half after a change they are a period apart again, with VRR as without.
	for (unsigned seed = 0; seed < 8; seed++) {
		g_case = "Unlocked: VRR comes and goes";
		World                w {.follows = seed % 2 != 0, .cap = Vrr::CAP_UNLOCKED, .cost = seed % 3 == 0 ? Even(3) : Between(4, 24, 60 + seed), .waiting = 1 + static_cast<int>(seed % 2)};
		std::vector<int64_t> changes {0};
		for (int at = 200; at < 9000; at += 230 + static_cast<int>(std::mt19937(seed * 100 + static_cast<unsigned>(at))() % 97)) {
			w.at[at] = [&changes] {
				g_follows = !g_follows;
				changes.push_back(g_now);
			};
		}
		const World played = Play(w, PaceMode::Midway);
		ShownOnce(played);
		const Events vblanks = Of(played, 12);
		int          even    = 0;
		for (size_t i = 2; i < vblanks.at.size(); i++) {
			const int64_t gap = vblanks.at[i] - vblanks.at[i - 1];
			CHECK(vblanks.what[i] == vblanks.what[i - 1] + 1 && gap <= 2 * kPeriod + kSlack);
			if (*(std::upper_bound(changes.begin(), changes.end(), vblanks.at[i]) - 1) >= vblanks.at[i - 2]) continue;
			CHECK(std::abs(gap - kPeriod) <= kSlack);
			even++;
		}
		CHECK(even > 80);
	}
	// Only the TV's port is freed.
	{
		g_case = "Unlocked: the other ports";
		World w {.display_hz = 120, .cap = Vrr::CAP_UNLOCKED};
		g = &w;
		VideoOutSetFlipRateOverride(w.cap);
		g_unlocked = Vrr::Unlocked::Acts;
		VideoOutConfig tv, other;
		other.bus      = VIDEO_OUT_BUS_TYPE_OVERLAY;
		const auto due = [](const VideoOutConfig& port, double ms) { return IsFlipDueLocked(port, ms / 1000.0, VrrTimingNow()); };
		CHECK(!due(tv, 8.1) && due(tv, 8.4) && !due(other, 16.4) && due(other, 16.7));
		tv.on_vblank = other.on_vblank = false;
		CHECK(IsFlipDueLocked(tv) && !IsFlipDueLocked(other));
		CHECK(ShortestFrame(other) == 1.0 / 60 && std::abs(ShortestFrame(tv) - 1.0 / 120) < 1e-12);
		g_unlocked = Vrr::Unlocked::NotChosen;
		VideoOutSetFlipRateOverride(-1);
		g = nullptr;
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
// The title is told of VRR as it comes and goes (KYTY_VRR_TELL_TITLE): the event once a change, both flags and the range with it, in the refresh of the
// port's output mode. A title that pegs the output (its vblanks then no longer follow the frames) is told the same as before: it has to find VRR to let go.
void VrrIsTold() {
	g_case = "VRR is told";
	struct Answer {
		uint64_t               flags = 0;
		std::array<uint16_t, 4> range {};
		uint8_t                vblank = 0;
	};
	const auto ask = [] {
		Answer                    a;
		std::array<uint8_t, 0x40> with;
		with.fill(0xee);
		VideoOutOutputStatus status;
		VideoOutVblankStatus vblank;
		CHECK(VideoOutGetOutputStatus(1, &status) == 0 && VideoOutGetOutputStatusWithVrr(1, with.data()) == 0 && VideoOutGetVblankStatus(1, &vblank) == 0);
		CHECK(std::memcmp(&status, with.data(), sizeof(status)) == 0 && with[0x38] == 0xee); // (nothing is written behind the range)
		std::memcpy(a.range.data(), with.data() + 0x30, sizeof(a.range));
		a.flags  = status.flags;
		a.vblank = vblank.flags;
		return a;
	};
	const auto is = [&ask](bool sees, uint16_t hz) {
		const Answer a = ask();
		CHECK(a.flags == (sees ? 0x10u : 0u) && a.vblank == (sees ? 0x04 : 0));
		CHECK((a.range == std::array<uint16_t, 4> {static_cast<uint16_t>(sees ? 48 : 0), static_cast<uint16_t>(sees ? hz : 0), static_cast<uint16_t>(sees ? hz : 0), 0}));
	};
	int   asked = 0;
	World w {.follows = true, .cost = Even(12)};
	w.at[100]  = [&] { is(false, 60), asked++; };
	w.at[500]  = [&] { g_sees = true, is(true, 60), asked++; };
	w.at[900]  = [&] { g_follows = false, is(true, 60), asked++; }; // it pegs
	w.at[1200] = [&] {
		CHECK(VideoOutConfigureOutput(1, 15, nullptr, nullptr, 0) == 0);
		is(true, 120), asked++;
	};
	w.at[1500] = [&] {
		CHECK(VideoOutConfigureOutput(1, 1, nullptr, nullptr, 0) == 0);
		is(true, 60), asked++;
	};
	w.at[1900] = [&] { g_sees = false, is(false, 60), asked++; };
	const Events events = Of(Play(w, PaceMode::Midway), 14);
	CHECK(asked == 6 && events.at.size() == 2);
	CHECK(events.what[0] == 1 && events.at[0] - 1500 * kMs < 2 * kPeriod && events.what[1] == 0);
	// A screen whose range holds the console's 60 Hz one only: the title's own change to the 120 Hz mode ends VRR for it, and the change back brings it again.
	World narrow {.follows = true, .cost = Even(12)};
	narrow.at[100] = [&] { g_sees_at_120 = false, g_sees = true; };
	narrow.at[500] = [&] {
		is(true, 60), asked++;
		CHECK(VideoOutConfigureOutput(1, 15, nullptr, nullptr, 0) == 0);
		is(false, 120), asked++;
	};
	narrow.at[1000] = [&] {
		CHECK(VideoOutConfigureOutput(1, 1, nullptr, nullptr, 0) == 0);
		is(true, 60), asked++;
	};
	const Events changes = Of(Play(narrow, PaceMode::Midway), 14);
	CHECK(asked == 9 && changes.at.size() == 3 && changes.what[0] == 1 && changes.what[1] == 0 && changes.what[2] == 1);
	// VRR stays, and its range becomes another one: that is news too.
	World other {.follows = true, .cost = Even(12)};
	other.at[100] = [&] { g_lowest = 50, g_sees = true; };
	other.at[500] = [&] { g_lowest = 55; };
	const Events ranges = Of(Play(other, PaceMode::Midway), 14);
	g_lowest = 0;
	CHECK(ranges.at.size() == 2 && ranges.what[0] == 1 && ranges.what[1] == 1);
	EventQueue::KernelEvent ev {};
	ev.ident  = VideoOutEventId(VideoOutEventKind::VrrStatus);
	ev.filter = EventQueue::KERNEL_EVFILT_VIDEO_OUT;
	CHECK(VideoOutGetEventId(&ev) == 16);
	CHECK(VideoOutGetOutputStatusWithVrr(1, nullptr) == VIDEO_OUT_ERROR_INVALID_ADDRESS);
}
// Answers a console was measured to give.
void Answers() {
	g_case = "answers";
	int   asked = 0;
	World w {.cost = Even(12)};
	w.at[100] = [&] {
		asked++;
		// The output options as the library initializes them are taken back, and so are cleared ones; any value of word 3; nothing else.
		VideoOutOutputOptions options;
		std::memset(&options, 0xee, sizeof(options));
		CHECK(VideoOutInitializeOutputOptions(&options) == 0 && options.internalData[0] == 0x00FF0000u);
		for (int i = 1; i < 16; i++) CHECK(options.internalData[i] == 0);
		const auto supported = [&options] { return VideoOutIsOutputSupported(1, 15, &options, nullptr, 0); };
		CHECK(supported() == 1);
		options.internalData[3] = 0x12345678u;
		CHECK(supported() == 1);
		options.internalData[0] = 0;
		CHECK(supported() == 1);
		for (const int i: {0, 1, 2, 4, 15}) {
			options                 = {};
			options.internalData[i] = 1;
			CHECK(supported() == VIDEO_OUT_ERROR_INVALID_OPTION);
		}
		// Modes a console knows but does not have, and numbers that are none.
		for (uint64_t mode = 0; mode < 64; mode++) {
			const bool known = mode == 4 || mode == 7 || mode == 8 || (mode >= 12 && mode <= 14) || mode == 16 || mode == 17 || mode == 19;
			const int  is    = mode == 1 || mode == 15 ? 1 : static_cast<int>(known ? 0x80290016u : 0x8029001Eu);
			CHECK(VideoOutIsOutputSupported(1, mode, nullptr, nullptr, 0) == is);
			if (is != 1) CHECK(VideoOutConfigureOutput(1, mode, nullptr, nullptr, 0) == is);
		}
		CHECK(VideoOutIsOutputSupported(1, 0xd000000a, nullptr, nullptr, 0) == static_cast<int>(0x8029001Eu));
		// Registering over what is registered: set 0 holds buffers 0 to 2 here.
		const auto refusal = [](int set, int first, int count) { return RegisterRefusalLocked(Game::Port(), set, first, count); };
		CHECK(refusal(0, 0, 3) == static_cast<int>(0x80290010u) && refusal(0, 2, 2) == static_cast<int>(0x80290010u) && refusal(1, 0, 3) == static_cast<int>(0x80290010u));
		CHECK(refusal(0, 3, 1) == static_cast<int>(0x80290001u) && refusal(1, 3, 2) == 0);
	};
	(void)Play(w, PaceMode::Midway);
	CHECK(asked == 1);
	CHECK(OutputResolutionClass(1280, 720) == 1 && OutputResolutionClass(1920, 1080) == 1 && OutputResolutionClass(2560, 1080) == 1 && OutputResolutionClass(1440, 2560) == 1);
	CHECK(OutputResolutionClass(2560, 1440) == 2 && OutputResolutionClass(3440, 1440) == 2 && OutputResolutionClass(3840, 2160) == 2);
}
// The times of vblanks and flips (KYTY_VIDEO_OUT_STAMP_DUE): with it a vblank's is the one it was due, whatever the thread's lateness (kLate here, and a frame that
// takes 22 ms to hand over); they never go back, a flip's is not before its frame was done, a vblank's not before a title began to wait for it. Without it they are
// the times read. The TSC fields are there either way.
void Stamps() {
	for (const bool due: {true, false}) {
		for (const bool vrr: {false, true}) {
			for (const int slow: {0, 5}) {
				if (vrr && slow != 0) continue;
				g_case      = "stamps";
				g_stamp_due = due;
				std::vector<VideoOutVblankStatus> vblanks;
				std::vector<VideoOutFlipStatus>   flips;
				World w {.follows = vrr, .cost = Between(12, 24, 31), .slow = slow};
				for (int at = 1; at < 5000; at++) {
					w.at[at] = [&] {
						VideoOutVblankStatus v;
						VideoOutFlipStatus   f;
						CHECK(VideoOutGetVblankStatus(1, &v) == 0 && VideoOutGetFlipStatus(1, &f) == 0);
						if (v.count != 0 && (vblanks.empty() || vblanks.back().count != v.count)) vblanks.push_back(v);
						if (f.count != 0 && (flips.empty() || flips.back().count != f.count)) flips.push_back(f);
						CHECK(v.reserved == v.processTimeCounter && f.tsc == f.processTimeCounter); // (one clock here)
						CHECK(v.processTimeCounter <= static_cast<uint64_t>(g_now.load()) && f.processTimeCounter <= static_cast<uint64_t>(g_now.load()));
					};
				}
				const World played = Play(w, PaceMode::Midway);
				CHECK(vblanks.size() > 200 && flips.size() > 100);
				int uneven = 0;
				for (size_t i = 1; i < vblanks.size(); i++) {
					CHECK(vblanks[i].processTimeCounter >= vblanks[i - 1].processTimeCounter && vblanks[i].processTime >= vblanks[i - 1].processTime);
					const auto gap = static_cast<double>(vblanks[i].processTimeCounter - vblanks[i - 1].processTimeCounter) / static_cast<double>(vblanks[i].count - vblanks[i - 1].count);
					uneven += std::abs(gap - 1e9 / 60) > 2000 ? 1 : 0;
				}
				if (!vrr) CHECK(due ? uneven == 0 : slow == 0 || uneven > 10);
				for (size_t i = 0; i < flips.size(); i++) {
					const auto& f = flips[i];
					CHECK(f.submitTsc != 0 && f.submitTsc <= f.tsc);
					CHECK(f.tsc + 1 >= static_cast<uint64_t>(played.ready[static_cast<size_t>(f.flipArg)]));
					CHECK(i == 0 || f.tsc >= flips[i - 1].tsc);
				}
			}
		}
	}
	// A title that began to wait after the vblank was due, before the thread got to it.
	g_stamp_due = true;
	for (const int64_t before: {kLate / 2, 3 * kLate}) {
		g_case     = "waited";
		int  asked = 0;
		World w {.cost = Even(12)};
		w.at[500]  = [&] {
			auto&        port = Game::Port();
			const double now  = DirectNow();
			auto&        impl = g_driver->State();
			port.waited_from  = now - static_cast<double>(before) * 1e-9;
			const auto   due  = now - static_cast<double>(kLate) * 1e-9;
			impl.VblankEnd(due, 1.0 / 60);
			const auto given = static_cast<int64_t>(port.vblank_status.processTimeCounter);
			CHECK(std::abs(given - (g_now - std::min(before, kLate))) < 1000);
			asked++;
		};
		(void)Play(w, PaceMode::Midway);
		CHECK(asked == 1);
	}
	// The thread loses the CPU for 25 ms between the look at how late it is and the title's clocks: that vblank's times are 25 ms late, and the next vblank, which was
	// due before them, is not given earlier ones.
	{
		g_case     = "lost the CPU";
		int  asked = 0;
		World w {.cost = Even(12)};
		w.at[500]  = [&] {
			constexpr int64_t    lost   = 25 * kMs;
			auto&                port   = Game::Port();
			auto&                impl   = g_driver->State();
			const int64_t        before = g_now;
			const double         due    = DirectNow() - static_cast<double>(kLate) * 1e-9;
			g_lost                      = lost;
			impl.VblankEnd(due, 1.0 / 60);
			const VideoOutVblankStatus first = port.vblank_status;
			CHECK(g_lost == 0 && g_now == before + lost);
			CHECK(std::abs(static_cast<int64_t>(first.processTimeCounter) - (before + lost - kLate)) < 1000);
			impl.VblankEnd(due + 1.0 / 60, 1.0 / 60);
			const VideoOutVblankStatus second = port.vblank_status;
			CHECK(second.count == first.count + 1);
			CHECK(second.processTimeCounter >= first.processTimeCounter && second.processTime >= first.processTime && second.reserved >= first.reserved);
			asked++;
		};
		(void)Play(w, PaceMode::Midway);
		CHECK(asked == 1);
	}
	g_stamp_due = false;
}
// sceVideoOutClearFlipMaster: what a console answers without a master, and that the ports are free of each other after it.
void FlipMaster() {
	g_case = "flip master";
	int   asked = 0;
	World w {.cost = Even(12), .waiting = 1};
	w.then[30] = [&] { // (no flip is pending)
		asked++;
		constexpr int no_master = static_cast<int>(0x8029001Cu);
		CHECK(VideoOutIsFlipPending(1) == 0);
		CHECK(VideoOutClearFlipMaster(-1) == VIDEO_OUT_ERROR_INVALID_HANDLE && VideoOutClearFlipMaster(2) == VIDEO_OUT_ERROR_INVALID_HANDLE);
		CHECK(VideoOutClearFlipMaster(1) == no_master);
		CHECK(g_driver->State().Open(VIDEO_OUT_BUS_TYPE_OVERLAY, 0) == 2);
		for (int again = 0; again < 2; again++) {
			CHECK(VideoOutSetFlipMaster(2, 1) == 0 && VideoOutSetFlipMaster(2, 1) == no_master);
			CHECK(VideoOutClearFlipMaster(1) == no_master && VideoOutClearFlipMaster(2) == 0 && VideoOutClearFlipMaster(2) == no_master);
		}
		// With a flip waiting on the slave it is refused.
		CHECK(VideoOutSetFlipMaster(2, 1) == 0);
		g_driver->State().Get(2)->flip_status.flipPendingNum = 1;
		CHECK(VideoOutClearFlipMaster(2) == VIDEO_OUT_ERROR_RESOURCE_BUSY);
		g_driver->State().Get(2)->flip_status.flipPendingNum = 0;
		CHECK(VideoOutClearFlipMaster(2) == 0);
		CHECK(Game::Port().slave_count == 0 && g_driver->State().Close(2));
	};
	(void)Play(w, PaceMode::Midway);
	CHECK(asked == 1);
}

// A flip queued ahead goes on the screen when it is due, and the GPU may not have read the buffer then: until it has, the title does not draw into it.
void CopiesThatAreLate() {
	g_case = "copies that are late";
	const auto play = [](std::function<int(int)> copied, int early = -1) {
		World w {.cost = Even(4), .frames = 60, .waiting = 3};
		w.early  = early;
		w.copied = std::move(copied);
		return Play(w, PaceMode::Off);
	};
	const World swift = play([](int) { return 0; });
	CHECK(swift.shown.size() == 60);
	const int usual = std::exchange(g_game.held, 0);
	const World late = play([](int frame) { return frame == 10 ? 300 : 0; });
	const int  waited = g_game.held;
	std::printf("copies that are late: the title's GPU waited %d ms for a buffer, and %d with one copy 300 ms late\n", usual, waited);
	CHECK(late.shown.size() == 60 && waited > usual + 200);
	for (size_t i = 0; i <= 12; i++) CHECK(late.shown[i].at == swift.shown[i].at); // no flip waits for a copy
	CHECK(late.shown[13].at - late.shown[12].at > 200 * kMs);                      // the next frame in that buffer does
	for (size_t i = 0; i < 60; i++) CHECK(late.shown[i].frame == static_cast<int>(i));
	// Released before its copy was even listed: held all the same (the third frame, the first in its buffer: that is free then).
	const World early = play([](int frame) { return frame == 2 ? 300 : 0; }, 2);
	CHECK(early.shown.size() == 60 && early.shown[5].at - early.shown[4].at > 200 * kMs);
}

// A title that opens the headset's port while nobody has a headset does not end the TV's VRR.
void HeadsetPort() {
	g_case = "the headset's port";
	VideoOutConfig port;
	port.bus = VIDEO_OUT_BUS_TYPE_HMD2_MAIN;
	for (const bool vr : {false, true}) {
		Config::g_vr = vr;
		SetOutputModeLocked(port, VIDEO_OUT_OUTPUT_MODE_DEFAULT + 1);
		CHECK(Vrr::g_headset == vr && g_high_rate_ports == 1);
		SetOutputModeLocked(port, VIDEO_OUT_OUTPUT_MODE_DEFAULT);
		CHECK(!Vrr::g_headset && g_high_rate_ports == 0);
	}
	Config::g_vr = false;
}

// The plain copy of a headset buffer: registered for its eyes it also holds them foveated, with the map; what is outgrown stays bounded.
void HeadsetPlainCopies() {
	g_case = "the plain copies";
	auto&                     asked = LibKernel::Memory::g_plain;
	Hmd2::ReprojectionPicture eyes;
	eyes.count        = 2;
	eyes.stereo       = true;
	eyes.width        = 2400;
	eyes.height       = 2040;
	eyes.pixel_format = Graphics::VIDEO_OUT_FORMAT_POLICIES[0].pixel_format;
	ReserveHeadsetPlain(3, eyes);
	CHECK(asked.size() == 1 && asked[0] >= 2 * 2400 * 2040 * 4);
	eyes.spread_from.emplace();
	ReserveHeadsetPlain(3, eyes);
	eyes.spread = std::make_shared<Hmd2::SpreadTables>();
	CHECK(asked.size() == 1 && g_headset_plains[3].size >= HeadsetPixelsSize(eyes) + HeadsetMapSize(eyes) && HeadsetMapSize(eyes) == 2 * 4440 * sizeof(float));
	// A title that wants a little more at every flip.
	eyes.spread = nullptr;
	for (; eyes.height < 4096; eyes.height += 8) ReserveHeadsetPlain(3, eyes);
	uint64_t outgrown = 0;
	for (size_t i = 0; i + 1 < asked.size(); i++) outgrown += asked[i];
	CHECK(asked.size() == 3 && outgrown < 2 * asked.back());
}

// A headset flip from the title's words to the GPU's copy: eyes that share a texture, foveated, with layers over them, as PPSA01556 gives them; squeezed
// for an app that spreads them out itself, and spread out here.
void HeadsetFlips() {
	g_case = "headset flips";
	int   asked = 0;
	World w {.cost = Even(12), .waiting = 1};
	w.then[30] = [&] {
		asked++;
		const int port = static_cast<int>(std::ranges::find(VideoOutDriver::Impl::VIDEO_OUT_BUSES, VIDEO_OUT_BUS_TYPE_HMD2_MAIN) - VideoOutDriver::Impl::VIDEO_OUT_BUSES.begin()) + 1;
		CHECK(g_driver->State().Open(VIDEO_OUT_BUS_TYPE_HMD2_MAIN, 0) == port);
		constexpr uint32_t        width = 4000, height = 2040;
		Hmd2::ReprojectionPicture eyes;
		eyes.count        = 1;
		eyes.stereo       = true;
		eyes.width        = width;
		eyes.height       = height;
		eyes.pixel_format = Graphics::VIDEO_OUT_FORMAT_POLICIES[2].pixel_format;
		eyes.textures[0]  = {0x1203c000, 0xc3200000, 0x01fdc3e7, 0xd1b00fac, 0, 0x00700000, 0x207b0000, 0x00120017};
		eyes.spread_from.emplace();
		eyes.drawn = Vr::FieldOfView {1.376f, 0.839f, 1.0f, 1.1f};
		eyes.head.emplace().optics.eye_offset_m = 0.03f;
		auto& panel       = eyes.layers[0];
		panel.type        = Hmd2::REPROJECTION_LAYER_TYPE_PANEL;
		panel.width       = 1920;
		panel.height      = 1080;
		panel.bytes       = 1920 * 1080 * 4;
		panel.textures[0] = panel.textures[1] = {0x00200000, 130u << 20u, 0, 0x91b00fac, 0, 0, 0, 0};
		panel.part[0] = panel.part[1] = {0, 0, 1920, 1080};
		panel.blend                   = 2;
		panel.metres[0]               = 3.2f;
		panel.metres[1]               = 1.8f;
		panel.pose                    = {true, {0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -2.0f}};
		auto& second                  = eyes.layers[1];
		second                        = panel;
		second.type                   = Hmd2::REPROJECTION_LAYER_TYPE_VR3D;
		second.width                  = width;
		second.height                 = height;
		second.blend                  = 1;
		second.part                   = {{{0, 0, 2000, 2040}, {2000, 0, 2000, 2040}}};
		eyes.layer_count              = 2;
		Hmd2::g_registered            = eyes;
		VideoOutBuffers          buffers {};
		VideoOutBufferAttribute2 attribute {};
		constexpr int            index = 5;
		const size_t             before = LibKernel::Memory::g_plain.size();
		CHECK(VideoOutRegisterBuffers2(port, 0, index, &buffers, 1, &attribute, VIDEO_OUT_BUFFER_ATTRIBUTE_CATEGORY_HMD2, nullptr) == 0);
		CHECK(LibKernel::Memory::g_plain.size() == before + 1); // (room for all below: nothing is allocated at a flip)
		// The tables the title wrote until the flip: the middle of the view gets most of the picture.
		auto tables = std::make_shared<Hmd2::SpreadTables>();
		for (int eye = 0; eye < 2; eye++) {
			for (auto* table: {&tables->columns[eye], &tables->rows[eye]}) {
				for (int i = 0; i < 1000; i++) {
					const double s = (i + 0.5) / 500.0 - 1.0;
					table->push_back(static_cast<float>(0.5 + 0.5 * (1.3 * s - 0.3 * s * s * s)));
				}
			}
		}
		eyes.spread     = tables;
		Hmd2::g_given   = eyes;
		auto&      copy = Graphics::NativeGpu::g_copied;
		const auto flip = [&] {
			uint64_t request          = 0;
			copy                      = {};
			Vr::g_tables              = nullptr;
			Graphics::g_headset_frame = Graphics::HeadsetPicture::None;
			CHECK(ReserveFlipRequest(g_driver->State(), port, index, VIDEO_OUT_FLIP_MODE_VSYNC, 7, FlipRequestSource::Cpu, request) == 0);
			(void)g_driver->PrepareFlip(request, *reinterpret_cast<Graphics::CommandBuffer*>(g_nothing));
			CHECK(LibKernel::Memory::g_plain.size() == before + 1);
		};
		const auto over = [&] { // the layers, for the picture that was copied
			const auto& p = copy.picture;
			CHECK(copy.layers.size() == 2 && Graphics::NativeGpu::ValidEyeLayers(copy.layers));
			const uint32_t eye = p.plain.width / 2;
			CHECK(copy.places.size() == 2 * (size_t {eye} + p.plain.height) && (p.layers_at & 255u) == 0 && p.layers_at >= p.plain.plain + size_t {p.plain.width} * p.plain.height * 4 &&
			      p.layers_at >= p.map_at + copy.map.size() * sizeof(float) &&
			      p.layers_at + Graphics::NativeGpu::EyeLayersRoom(eye, p.plain.height) <= p.plain.plain + p.plain.size);
			CHECK(!copy.layers[0].in_eye && copy.layers[0].blend == Graphics::NativeGpu::EyeLayerBlend::Add && copy.layers[1].in_eye && copy.layers[1].eyes[1].part[0] == 2000);
			CHECK((copy.layers[0].eyes[0].texture[1] >> 20u & 0x1ffu) == 56u);                      // sRGB is read as it lies in memory
			CHECK(std::abs(copy.layers[0].eyes[0].map[2] - (0.5f - 0.03f / 3.2f)) < 1e-6f && std::abs(copy.layers[0].eyes[1].map[2] - (0.5f + 0.03f / 3.2f)) < 1e-6f); // each eye from its place
			CHECK(copy.layers[1].eyes[1].map[0] == 0.5f && copy.layers[1].eyes[1].map[2] == 0.5f);
			// The left edge of the left eye looks to its temple, of the right one to its nose; the top row up.
			const auto* right = copy.places.data() + eye + p.plain.height;
			CHECK(std::abs(copy.places[0].tangent + 1.376f) < 0.02f && std::abs(right[0].tangent + 0.839f) < 0.02f && std::abs(right[eye - 1].tangent - 1.376f) < 0.02f);
			CHECK(std::abs(copy.places[eye].tangent - 1.0f) < 0.02f && std::abs(right[eye + p.plain.height - 1].tangent + 1.1f) < 0.02f);
		};
		// For the app: as the title drew it, the tables beside it.
		Vr::g_spreads_out = true;
		Vr::g_eye_size    = {};
		flip();
		CHECK(copy.eyes.size() == 1 && copy.eyes[0] == eyes.textures[0] && copy.picture.width == width && copy.picture.plain.width == width && copy.picture.plain.height == height && copy.map.empty());
		CHECK(Vr::g_tables == tables && Graphics::g_headset_frame == Graphics::HeadsetPicture::SideBySide);
		over();
		CHECK(copy.places[1000].width < 0.8f * 2.215f / 2000.0f && copy.places[0].width > 2.0f * 2.215f / 2000.0f && std::abs(copy.places[500].place - 500.5f / 2000.0f) < 1e-6f); // squeezed
		// Without one: spread out here, one eye after the other, at the size the headset asks for.
		Vr::g_spreads_out = false;
		for (const auto size: {vk::Extent2D {}, vk::Extent2D {1500, 1600}}) {
			Vr::g_eye_size   = size;
			const uint32_t w = size.width != 0 ? size.width : width / 2, h = size.height != 0 ? size.height : height;
			flip();
			CHECK(copy.eyes.size() == 2 && copy.eyes[0] == eyes.textures[0] && copy.eyes[1] == eyes.textures[0] && copy.picture.width == w && copy.picture.plain.width == 2 * w && copy.picture.plain.height == h);
			CHECK(copy.map.size() == 2 * (size_t {w} + h) && copy.map[0] < 0.001f && copy.map[w - 1] > 0.499f && copy.map[w - 1] <= 0.5f && copy.map[w + h] >= 0.5f && copy.map[w + h + w - 1] > 0.999f);
			CHECK(Vr::g_tables == nullptr);
			over();
			CHECK(std::abs(copy.places[w / 2].width - 2.215f / static_cast<float>(w)) < 1e-5f && std::abs(copy.places[w / 4].place - 2.0f * copy.map[w / 4]) < 1e-3f);
		}
		// One layer: as before, and nothing is worked out for more.
		Hmd2::g_given.layer_count = 0;
		flip();
		CHECK(copy.eyes.size() == 2 && copy.layers.empty() && copy.places.empty() && copy.picture.layers_at == 0);
		// A copy that fails is black, for the headset too.
		CHECK(Vr::g_black == 0);
		Graphics::NativeGpu::g_copy_fails = "a test";
		flip();
		CHECK(Vr::g_black == 1 && Graphics::g_headset_frame == Graphics::HeadsetPicture::None);
		CHECK(Graphics::g_graphics_asked == 1); // (black is drawn: not on a compute queue)
		Graphics::NativeGpu::g_copy_fails = nullptr;
		CHECK(g_driver->State().Close(port));
		Vr::g_eye_size = {};
	};
	(void)Play(w, PaceMode::Midway);
	CHECK(asked == 1);
	// The room for layers is only there for a buffer that has some.
	auto one = Hmd2::g_registered;
	CHECK(HeadsetLayersRoom(one) == 256 + Graphics::NativeGpu::EyeLayersRoom(2000, 2040));
	one.layer_count = 0;
	CHECK(HeadsetLayersRoom(one) == 0);
	one             = Hmd2::g_registered;
	one.stereo      = false;
	CHECK(HeadsetLayersRoom(one) == 0);
}

// Frame generation at 2x holds the game: the flips of the TV's port alone, with VRR by time and at a fixed rate by its vblanks.
void HeldGame() {
	g_case = "held game";
	World w {.display_hz = 120};
	g = &w;
	VideoOutConfig tv, other;
	other.bus      = VIDEO_OUT_BUS_TYPE_HMD2_MAIN;
	const auto due = [](const VideoOutConfig& port, double ms) { return IsFlipDueLocked(port, ms / 1000.0, VrrTimingNow()); };
	Graphics::FrameGen::g_held = 2.0 / 60; // a frame limit of 60
	CHECK(!due(tv, 33.1) && due(tv, 33.4) && !due(other, 16.4) && due(other, 16.7));
	const auto taken = [&](VideoOutConfig& port, int vblanks) { // at a fixed rate, by a title that always has one ready
		int flips = 0;
		for (int i = 0; i < vblanks; i++) {
			port.vblank_status.count++;
			if (!IsFlipDueLocked(port)) continue;
			port.flip_vblank = port.vblank_status.count;
			port.held.Flipped(port.flip_vblank, HeldVblanks(port));
			flips++;
		}
		return flips;
	};
	CHECK(taken(tv, 600) == 300 && taken(other, 600) == 600);
	Graphics::FrameGen::g_held = 2.0 / 120; // no limit: a title of 60 a second has room as it is
	CHECK(!due(tv, 16.4) && due(tv, 16.7));
	(void)taken(tv, 10);
	CHECK(taken(tv, 600) == 600);
	Graphics::FrameGen::g_held = 2.0 / 90; // half of 90 is 45, by vblanks of 60
	(void)taken(tv, 10);
	CHECK(std::abs(taken(tv, 600) - 450) <= 1);
	tv.title_flip_rate = 1; // the title's own rate holds as well
	(void)taken(tv, 10);
	CHECK(std::abs(taken(tv, 600) - 300) <= 1 && !due(tv, 33.1) && due(tv, 33.4));
	Graphics::FrameGen::g_held = 0;
	g                = nullptr;
}

// With VRR a port's flips are due by its own vblank rate, not by the fastest port's.
void PortsOfTwoRates() {
	g_case = "ports of two rates";
	World w {.display_hz = 120};
	g = &w;
	VideoOutConfig fast, slow;
	const auto     due = [](const VideoOutConfig& port, double ms) { return IsFlipDueLocked(port, ms / 1000.0, VrrTimingNow()); };
	CHECK(!due(slow, 16.4) && due(slow, 16.7));
	SetOutputModeLocked(fast, VIDEO_OUT_OUTPUT_MODE_DEFAULT + 1);
	CHECK(!due(fast, 8.1) && due(fast, 8.4));
	CHECK(!due(slow, 16.4) && due(slow, 16.7));
	slow.title_flip_rate = 1;
	CHECK(!due(slow, 33.1) && due(slow, 33.4));
	SetOutputModeLocked(fast, VIDEO_OUT_OUTPUT_MODE_DEFAULT);
	g = nullptr;
}
} // namespace

int main() {
	setvbuf(stdout, nullptr, _IOLBF, 0);
	// All of it once more, at the same time, with the vblanks counted from when the thread woke (the switch is read once).
	pid_t anchor_off = -1;
	if (std::getenv("KYTY_VRR_ANCHOR") == nullptr && (anchor_off = fork()) == 0) setenv("KYTY_VRR_ANCHOR", "0", 1);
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
	// A title that stands still for a while: an app that asks for its picture gets the last one again, and neither the title nor its frames notice.
	{
		const World rests {.cost = Even(9), .waiting = 1, .rest = {{100, 500.0}}};
		for (const PaceMode mode: {PaceMode::Midway, PaceMode::Off}) {
			g_case             = "an app asks";
			const World plain  = Play(rests, mode);
			CHECK(Graphics::g_once_more == 0);
			Libs::Link::g_asks = true;
			const World asked  = Play(rests, mode);
			Libs::Link::g_asks = false;
			SameTold("an app asks", asked, plain);
			const int again = std::exchange(Graphics::g_once_more, 0);
			std::printf("an app asks: %zu frames, without it %zu, the last one drawn again %d times\n", asked.shown.size(), plain.shown.size(), again);
			CHECK(asked.shown.size() == plain.shown.size() && again >= 25);
		}
	}
	VrrFollowsTheFrames();
	VrrAndTheLimit();
	VrrComesAndGoes();
	Unlocked();
	VrrAndAClosedPort();
	VrrIsTold();
	Answers();
	Stamps();
	FlipMaster();
	CopiesThatAreLate();
	HeadsetPort();
	PortsOfTwoRates();
	HeldGame();
	HeadsetPlainCopies();
	HeadsetFlips();
	if (anchor_off > 0) {
		int status = 0;
		CHECK(waitpid(anchor_off, &status, 0) == anchor_off && status == 0);
	}
	std::puts("VideoOutTitleTests: ok");
	return 0;
}
