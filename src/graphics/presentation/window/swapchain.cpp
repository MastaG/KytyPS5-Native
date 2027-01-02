#include "libs/hdrCalibrationStore.h"
#include "common/assert.h"
#include "common/liveFlags.h"
#include "common/common.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/threads.h"
#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "gpu_blit_shaders/gpu_video_out_overlay_spv.h"
#include "graphics/presentation/window/copyRoute.h"
#include "graphics/presentation/window/detours.h"
#include "graphics/presentation/window/markPass.h"
#include "graphics/presentation/window/ownQueueWatch.h"
#include "graphics/presentation/window/passTimes.h"
#include "graphics/presentation/window/presentQueue.h"
#include "graphics/presentation/window/presentPass.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/picture/control/cadenceSwitches.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/fallbacks.h"
#include "graphics/native_gpu/nativeOnly.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/presentation/gameMenu.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/headset.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/sdrScreen.h"
#include "graphics/presentation/presenter.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/presentation/vrr.h"
#include "graphics/presentation/window/directPresent.h"
#include "graphics/presentation/window/displaySource.h"
#include "graphics/presentation/window/frameGenPresenter.h"
#include "graphics/presentation/window/frameGenSetting.h"
#include "graphics/presentation/window/handedQueue.h"
#include "graphics/presentation/postFx.h"
#include "graphics/presentation/window/postFxPass.h"
#include "graphics/presentation/window/presenterFrames.h"
#include "graphics/presentation/window/presentGpuTimes.h"
#include "graphics/presentation/window/windowInternal.h"
#include "libs/shareCapture.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <memory>
#include <bit>
#include <cerrno>
#include <cinttypes>
#include <sys/stat.h>
#include <unistd.h>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fmt/format.h>

// IWYU pragma: no_include <intrin.h>

namespace Libs::Graphics {

std::atomic<bool> g_presentation_hdr {false}; // (PresentationHdr: the last swapchain made is HDR10)

class Swapchain final {
public:
	enum class Status : uint8_t { Success, Recreate, SurfaceLost, NotReady };
	// An acquired image and the semaphore of its acquisition.
	struct Slot {
		uint32_t image = 0;
		uint32_t sync  = 0;
	};

	explicit Swapchain(WindowContext& window): m_window(window) {}
	~Swapchain();
	KYTY_CLASS_NO_COPY(Swapchain);

	void                 Create();
	void                 Recreate(bool surface_lost = false);
	// Destroys the swapchain, its images and semaphores once the last present that used them is done,
	// and keeps the surface, the overlay pipeline and the system overlay's Vulkan state for the next
	// Create(). Used while direct flips show the guest's own buffers: the swapchain is then only VRAM
	// and, under gamescope's WSI layer, an override that hides the window's own (Present) content.
	void                 Release(CommandScheduler& scheduler);
	[[nodiscard]] bool   Exists() const noexcept { return m_handle != nullptr; }
	[[nodiscard]] bool   NeedsResize() const;
	// Without `wait` it never blocks: NotReady when no image is free right now.
	[[nodiscard]] Status AcquireNextImage(CommandScheduler& scheduler, bool wait = true);
	// The image AcquireNextImage gave last, and the one the calls below work on.
	[[nodiscard]] Slot Current() const noexcept { return {m_image_index, m_frame_index}; }
	void               Select(const Slot& slot) noexcept {
		m_image_index = slot.image;
		m_frame_index = slot.sync;
	}
	[[nodiscard]] bool   PrepareSystemOverlay();
	// After RecordPresentCommands with the overlay: the same once more for a headset. True: it wants the tick (Submitted).
	[[nodiscard]] bool   RecordHeadsetOverlay(CommandBuffer& command, Vr::HeadsetOverlay& headset);
	void     RecordPresentCommands(CommandBuffer& command, Presenter::Frame* source,
	                               const Presenter::Layer& overlay, bool draw_system_overlay);
	// The picture alone, by a compute pass; for the presenter's own queue. TakesPass: whether the display's images can be written so.
	void RecordPresentPass(CommandBuffer& command, Presenter::Frame& source, const std::optional<OverlayPanel::Shown>& panel, const MarkPass* marks);
	[[nodiscard]] SystemOverlay* Overlay() noexcept { return m_system_overlay.get(); }
	[[nodiscard]] vk::Extent2D   Extent() const noexcept { return m_extent; }
	[[nodiscard]] bool TakesPass() const noexcept { return m_storage; }
	// `again`: the image already carries a submitted pass (drawn ahead, then its layers changed), which this one
	// follows and replaces.
	uint64_t Submit(CommandScheduler& scheduler, bool again = false);
	[[nodiscard]] Status Present();

	[[nodiscard]] uint32_t ImageCount() const noexcept {
		return static_cast<uint32_t>(m_images.size());
	}
	[[nodiscard]] vk::Format Format() const noexcept { return m_format; }
	[[nodiscard]] bool IsHdrSupported() const noexcept { return m_hdr_supported.load(); }
	[[nodiscard]] bool HdrActive() const noexcept { return m_hdr_active; }
	[[nodiscard]] bool HdrChanges(bool hdr) const noexcept { return m_hdr_active != (hdr && IsHdrSupported()); }
	bool SetHdr(bool hdr) {
		const bool changed = HdrChanges(hdr);
		m_hdr_requested = hdr;
		return changed;
	}

private:
	vk::SurfaceFormatKHR SelectFormat();
	void Destroy();
	void DestroyOverlayObjects();
	void DestroySwapchainObjects();
	void DrawLayer(vk::CommandBuffer command, const Presenter::Layer& layer,
	               const vk::Rect2D& rect);

	WindowContext&   m_window;
	vk::SwapchainKHR m_handle = nullptr;
	vk::Format       m_format = vk::Format::eUndefined;
	std::atomic_bool m_hdr_supported {false};
	bool             m_hdr_requested = false;
	bool             m_hdr_active    = false;
	vk::Extent2D     m_extent {};
	// Drawable pixel size observed when this swapchain was created.
	vk::Extent2D                   m_window_extent {};
	std::vector<vk::Image>         m_images;
	std::vector<vk::ImageView>     m_image_views;
	std::vector<vk::Semaphore>     m_image_acquired;
	std::vector<uint64_t>          m_image_acquired_ticks;
	std::vector<vk::Semaphore>     m_render_complete;
	// Takes the place of an image's render-complete semaphore when the image is drawn again (Submit).
	vk::Semaphore                  m_render_spare = nullptr;
	std::unique_ptr<SystemOverlay> m_system_overlay;
	vk::DescriptorSetLayout        m_overlay_descriptors = nullptr;
	vk::PipelineLayout             m_overlay_layout      = nullptr;
	vk::Pipeline                   m_overlay_pipeline    = nullptr;
	vk::Sampler                    m_overlay_sampler     = nullptr;
	// Post-processing (KYTY_POSTFX_*): made at the first frame that needs it, gone with the overlay objects.
	std::unique_ptr<PostFxPass>    m_postfx;
	// For the presenter's own queue (KYTY_PRESENT_QUEUE).
	std::unique_ptr<PresentPass>   m_present_pass;
	bool                           m_storage = false; // the images can be written by it
	uint32_t                       m_image_index         = 0;
	uint32_t                       m_frame_index         = 0;
	// The next acquisition's semaphore: images drawn ahead keep theirs until they are presented.
	uint32_t                       m_next_sync           = 0;
	// Image count of a released swapchain whose overlay objects were kept (0: none kept).
	uint32_t                       m_kept_image_count    = 0;
};

// Frame generation makes no pictures while the display has no refresh for them (FrameGenHost::room): the player reads it.
static void TellRoom(FrameGenHost::Room room) {
	namespace PC = Picture::Control;
	namespace Vrr          = VideoOut::Vrr;
	const uint32_t display = Vrr::DisplayHz(), limit = Vrr::LimitShown(display, Vrr::FrameLimit(), Vrr::InUseOnDisplay(), Vrr::PictureHz());
	const auto     report  = [&](PC::FallbackState state, PC::Because of_limit, PC::Because of_display) {
		PC::ReportFallback("framegen_room", {.asked = NativeUpscaler::FrameGenName(NativeUpscaler::FrameGen()),
		                                     .why   = limit != 0 ? PC::Cause {of_limit, std::to_string(limit)} : PC::Cause {of_display, std::to_string(display)},
		                                     .state = state});
	};
	switch (room) {
		case FrameGenHost::Room::There: PC::ClearFallback("framegen_room"); break;
		case FrameGenHost::Room::None: report(PC::FallbackState::Paused, PC::Because::Limit, PC::Because::Screen); break;
		case FrameGenHost::Room::Full: report(PC::FallbackState::NotNeeded, PC::Because::LimitReached, PC::Because::ScreenReached); break;
	}
}
// 2x holds the game for its pictures (FrameGenHost::hold). VideoOut takes the title's flips by it.
static void TellHold(double seconds) {
	static int said = 0;
	FrameGen::HoldGame(seconds);
	if (++said > 100) return; // (a game that goes to and fro between its menu and the scene)
	if (seconds > 0) {
		std::fprintf(stderr, "[frame generation] 2x: the game is held at %.1f frames a second, half of what the display takes\n", 1 / seconds);
	} else {
		std::fprintf(stderr, "[frame generation] 2x: the game is not held\n");
	}
}

struct Presenter::Impl {
	explicit Impl(WindowContext& owner)
	    : renderer(*owner.render_context), window(owner), swapchain(owner),
	      present_scheduler(renderer, owner.graphic_ctx, CommandScheduler::Work::Presents), frames(owner, present_scheduler),
	      display(owner.graphic_ctx, renderer.GetCommandScheduler()) {
		swapchain.Create();
		frames.Initialize(swapchain.ImageCount(), swapchain.Format());
		NoteSwapchain();
		direct = DirectPresenter::Create(owner.window);
		if (direct != nullptr && hdr_ever.load()) {
			direct->Disable("HDR");
		}
	}

	void RecoverSwapchain(Swapchain::Status status) {
		LOGF("Recovering Vulkan swapchain%s\n",
		     status == Swapchain::Status::SurfaceLost ? " and surface" : "");
		Common::DebugCounters::Add(Common::DebugCounters::Counter::SwapchainRecreations);
		swapchain.Recreate(status == Swapchain::Status::SurfaceLost);
		frames.SetFormat(swapchain.Format());
		NoteSwapchain();
		ahead.clear(); // its images went with the swapchain, once their passes had run
	}

	// An HDR10 swapchain ends direct flips for the session: gamescope stops taking the X window's own
	// commits once the window has had a non-sRGB colour space, and a DRI3 pixmap carries no HDR metadata.
	void NoteSwapchain() {
		g_presentation_hdr.store(swapchain.HdrActive(), std::memory_order_relaxed);
		if (swapchain.HdrActive() && !hdr_ever.exchange(true) && direct != nullptr) {
			direct->Disable("HDR");
		}
	}

	void Present();

	// A swapchain image drawn before its vblank (RenderAhead), and what it shows.
	struct Ahead {
		Swapchain::Slot slot;
		Frame*          main             = nullptr; // null: the flip it was drawn for is gone
		uint64_t        main_serial      = 0;
		Layer           overlay {};
		uint64_t        overlay_serial   = 0;
		bool            overlay_wanted   = false;
		uint64_t        overlay_revision = 0;
	};
	// Two images held at once is what a swapchain of minImageCount + 1 always allows.
	static constexpr size_t kAheadImages = 2;

	static bool SameFrame(const Frame* now, const Frame* then, uint64_t serial) {
		return now == then && (now == nullptr || now->serial == serial);
	}
	// The image shows exactly what a present of the current layers would draw.
	[[nodiscard]] bool Shows(const Ahead& a, bool overlay_wanted, const SystemOverlayVisualState& visual) const {
		return a.main != nullptr && SameFrame(layers[0].frame, a.main, a.main_serial) &&
		       SameFrame(layers[1].frame, a.overlay.frame, a.overlay_serial) &&
		       layers[1].premultiplied_alpha == a.overlay.premultiplied_alpha && overlay_wanted == a.overlay_wanted &&
		       !visual.active && visual.revision == a.overlay_revision;
	}
	// Its frame went back to the pool unshown (a cancelled flip), or a later flip was shown first.
	[[nodiscard]] static bool Stale(const Ahead& a) {
		return a.main == nullptr || !a.main->busy || a.main->serial != a.main_serial;
	}
	void RenderAhead(Frame& frame);
	// Frame generation at fixed 2x (Picture::FrameGen::PaceSettings::draw_ahead): the real frame's swapchain image, drawn right
	// after the generated frame was presented. It uses the images of RenderAhead. Left out when none can be had without
	// waiting, for an animating overlay, a direct flip, an HDR or size change: Present then draws it at its time.
	void DrawRealAhead(Frame& real);
	// A frame whose swapchain image is still to be drawn ahead.
	struct Wanted {
		Frame*   frame  = nullptr;
		uint64_t serial = 0;
	};
	// Draws the images of the frames in `wanted`, oldest first, for as long as an image can be had without
	// waiting: a title that queues flips deeper than the images that can be held gets them as images come free,
	// and never a later flip's image before an earlier one's.
	void DrawWanted();
	// Draws the layers (`main` in place of the main one's frame) into the swapchain's current image.
	// TitleAhead, FrameGenAhead: before its vblank.
	enum class DrawnFor : uint8_t { Now, TitleAhead, FrameGenAhead };
	uint64_t Draw(Frame* main, bool overlay_wanted, bool again, DrawnFor what = DrawnFor::Now);
	// Behind Draw, and behind the call that shows its picture if that follows at once: the same picture for KytyLink's app, where that goes by the compute pass (ForApp::BehindIt).
	void     StreamBehind(Frame* main);
	[[nodiscard]] Link::Comes ComesAs(DrawnFor what) const;
	// KYTY_FKAT: which picture it is, into the frame itself, when it is first drawn to be put up, for the display or KytyLink's app: they are drawn in the order in which they are shown.
	void     PutMark(CommandBuffer& command, Frame& frame);
	[[nodiscard]] bool DrawsMarks(vk::Format format) const;
	mutable SeenOnce<8> marks_drawn; // formats in which they are though the pass was asked for
	void               PutInto(CommandBuffer& command, Frame& frame, Fkat::Part part) const;
	uint64_t marks = 0; // so many were
	std::unique_ptr<OverlayPanel> panel; // KYTY_PRESENT_QUEUE: the performance overlay
	// The present thread's; the line at the end of the process reads them from another.
	std::atomic<uint64_t> pass_pictures {0}, drawn_pictures {0}, slow_pictures {0}; // pictures by the compute pass (KYTY_PRESENT_QUEUE), drawn, and passes that were slow
	// Which way each went, with a queue of the presenter's own, and why not by it: the pictures for the display, the title's frames that come for KytyLink's app (Stream; what became of the app's
	// pictures says Link::GetScreenWays), and the copies of the title's display buffers.
	Detours<WhyDrawn>     picture_ways, stream_ways;
	Detours<WhyCopyDrawn> copy_ways;
	void                  TellWays(const char* when, const std::string& times) const;
	// Once more when it goes or the process ends, which is by quick_exit, without a destructor.
	void                  TellAtTheEnd() const;
	void                  Gone() const; // the end
	static inline std::atomic<const Impl*> to_tell {nullptr};
	bool                  app_there  = false; // when the ways were told last: they are told when that changes too, so that the times with and without an app can be told apart
	std::optional<Link::Comes> app_behind;    // StreamBehind has one to do
	StreamOrder           stream_order;
	void     NotePresented(const Frame* main); // (diagnostic, KYTY_PRESENT_SIG)

	RenderContext&        renderer;
	WindowContext&        window;
	PassTimes             pass_times {window.graphic_ctx}; // (goes after the scheduler)
	// Null: KYTY_FKAT's marks are drawn, or there are none. The GPU's thread and those that present record it. (Goes after the scheduler and the frames.)
	const std::unique_ptr<const MarkPass> mark_pass = MarkPass::Wanted() ? std::make_unique<const MarkPass>(window.graphic_ctx) : nullptr;
	Swapchain             swapchain;
	CommandScheduler      present_scheduler;
	FramePool             frames;
	DisplaySource         display;
	std::unique_ptr<Frame> display_convert; // the display buffer's own format, where the frame has another
	Common::Mutex         present_mutex;
	std::array<Layer, 2>  layers {};
	std::deque<Ahead>     ahead; // oldest first; every frame in it is shown before those in `wanted`
	std::deque<Wanted>    wanted; // oldest first
	CopyRoute             copy_route; // the renderer's mutex is held
	OwnQueueWatch         own_queue {[] {
		const char* v = std::getenv("KYTY_PRESENT_QUEUE_SLOW_MS"); // (for tests; 25: with 0 every pass is slow, and the own queue is left after a second)
		return v != nullptr && v[0] >= '0' && v[0] <= '9' ? std::strtod(v, nullptr) / 1e3 : 0.025;
	}()};
	void                       WatchOwnQueue();
	DetourNeeds                detour_needs {std::getenv("KYTY_PRESENT_DETOUR_NEEDS")};
	std::optional<bool>        detours_name; // as the scheduler has it
	void                       ChooseDetourWaits(); // before frame generation submits anything
	[[nodiscard]] PictureNeeds NeedsOf(const Frame* main) const;
	const char*                queue_told = nullptr; // what the player was told of it: null while pictures go to the own queue
	bool                       display_takes_pass = true;
	std::atomic<uint64_t> presented_overlay_revision {0};
	std::atomic_bool      overlay_behind {false}; // the last picture had an older panel than the overlay's newest
	std::atomic<double>   new_frame_time {0};     // Picture::MonoSec, of the last picture of the title's
	uint64_t              new_frame_serial = 0;
	// Direct flips completed as FLIP since the last Vulkan present.
	std::atomic<uint32_t> direct_streak {0};
	std::atomic_bool      hdr_ever {false};
	FrameGenPresenter     framegen {{.graphics   = window.graphic_ctx,
	                                 .scheduler  = present_scheduler,
	                                 .frames     = frames,
	                                 .main       = layers[0],
	                                 .present    = [this] { Present(); },
	                                 .draw_ahead = [this](Frame& real) { DrawRealAhead(real); },
	                                 .pace       = Picture::Control::ReadPaceSettings(),
	                                 .room       = TellRoom,
	                                 .hold       = TellHold,
	                                 .vblank     = [] { return 1.0 / VideoOut::VideoOutVblankHz(); },
	                                 .work       = FrameGen::GameWork,
	                                 .menu       = GameMenuOpen,
	                                 .finished   = PerformanceOverlayRecordFinished}};
	// Last, so it is destroyed first: its event thread stops before anything else goes.
	std::unique_ptr<DirectPresenter> direct;
};

vk::SurfaceFormatKHR Swapchain::SelectFormat() {
	const auto& formats    = m_window.surface_capabilities.formats;
	auto&       graphics   = m_window.graphic_ctx;
	const auto  hdr_format = std::ranges::find_if(formats, [&](const auto& candidate) {
		return candidate.colorSpace == vk::ColorSpaceKHR::eHdr10St2084EXT &&
		       IsHdrSwapchainFormat(candidate.format) &&
		       static_cast<bool>(
		           graphics.GetFormatProperties(candidate.format).optimalTilingFeatures &
		           vk::FormatFeatureFlagBits::eBlitDst);
	});
	m_hdr_supported        = Config::HdrEnabled() && hdr_format != formats.end();
	m_hdr_active           = m_hdr_requested && IsHdrSupported();
	if (m_hdr_active) {
		Picture::Control::ClearFallback("hdr"); // (an earlier swapchain may have had none)
		return *hdr_format;
	}
	if (Config::HdrEnabled() && !IsHdrSupported()) {
		LOGF("HDR10 surface unavailable; using SDR output\n");
	}
	if (m_hdr_requested && !m_hdr_active) { // (G47 E2: the status line, a notice, the plan file)
		// The run script asks for HDR only on a screen that is in HDR: then the surface is what is missing. Without its --hdr
		// Kyty can't tell a player's switch from an SDR screen; a reason the script gave at the start knows more and stays.
		using Picture::Control::Because;
		const auto start = Picture::Control::ParseFallbacks(std::getenv("KYTY_FALLBACKS"));
		const auto sdr   = [](Because why) { Picture::Control::ReportFallback("hdr", {.asked = "HDR", .runs = {"sdr", "SDR"}, .why = {why}}); };
		if (Config::HdrEnabled()) {
			sdr(Because::HdrUnreached);
		} else if (std::none_of(start.begin(), start.end(), [](const auto& f) { return f.row == "hdr"; })) {
			sdr(Because::HdrWasOff);
		}
	}
	if (formats.size() == 1 && formats.front().format == vk::Format::eUndefined) {
		return {vk::Format::eR8G8B8A8Unorm, vk::ColorSpaceKHR::eSrgbNonlinear};
	}
	for (const auto& candidate: formats) {
		if (candidate.colorSpace != vk::ColorSpaceKHR::eSrgbNonlinear) {
			continue;
		}
		switch (candidate.format) {
			case vk::Format::eB8G8R8A8Unorm:
			case vk::Format::eR8G8B8A8Unorm: return candidate;
			default: break;
		}
	}
	EXIT("no supported UNORM swapchain format\n");
}

void Swapchain::Create() {
	auto& graphics = m_window.graphic_ctx;
	EXIT_IF(graphics.device == nullptr);
	EXIT_IF(m_window.surface == nullptr);
	const vk::Format kept_format = m_format;

	// Capture the size before querying surface capabilities. If the window changes
	// during creation, the next presentation will detect the newer size.
	{
		Common::LockGuard lock(m_window.mutex);
		m_window_extent = {graphics.screen_width, graphics.screen_height};
	}
	EXIT_IF(m_window_extent.width == 0);
	EXIT_IF(m_window_extent.height == 0);
	m_window.RefreshSurfaceCapabilities();
	const auto& surface = m_window.surface_capabilities;
	EXIT_NOT_IMPLEMENTED(surface.formats.empty());

	m_extent = surface.capabilities.currentExtent;
	if (m_extent.width == std::numeric_limits<uint32_t>::max()) {
		m_extent.width =
		    std::clamp(m_window_extent.width, surface.capabilities.minImageExtent.width,
		               surface.capabilities.maxImageExtent.width);
		m_extent.height =
		    std::clamp(m_window_extent.height, surface.capabilities.minImageExtent.height,
		               surface.capabilities.maxImageExtent.height);
	}
	uint32_t image_count = surface.capabilities.minImageCount + 1;
	if (surface.capabilities.maxImageCount != 0) {
		image_count = std::min(image_count, surface.capabilities.maxImageCount);
	}
	const auto transform =
	    surface.capabilities.supportedTransforms & vk::SurfaceTransformFlagBitsKHR::eIdentity
	        ? vk::SurfaceTransformFlagBitsKHR::eIdentity
	        : surface.capabilities.currentTransform;
	const auto composite =
	    surface.capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque
	        ? vk::CompositeAlphaFlagBitsKHR::eOpaque
	        : vk::CompositeAlphaFlagBitsKHR::eInherit;

	const auto format = SelectFormat();
	m_format                      = format.format;
	const auto swapchain_features = graphics.GetFormatProperties(m_format).optimalTilingFeatures;
	if (!static_cast<bool>(swapchain_features & vk::FormatFeatureFlagBits::eBlitDst)) {
		EXIT("swapchain format cannot be a blit destination: format=%d\n",
		     static_cast<int>(m_format));
	}
	// A minimized window's surface has no area; presentation creates the swapchain once it has one.
	if (m_extent.width == 0 || m_extent.height == 0) {
		return;
	}

	vk::SwapchainCreateInfoKHR create_info {};
	create_info.sType            = vk::StructureType::eSwapchainCreateInfoKHR;
	create_info.surface          = m_window.surface;
	create_info.minImageCount    = image_count;
	create_info.imageFormat      = format.format;
	create_info.imageColorSpace  = format.colorSpace;
	create_info.imageExtent      = m_extent;
	create_info.imageArrayLayers = 1;
	create_info.imageUsage =
	    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst;
	create_info.imageSharingMode = vk::SharingMode::eExclusive;
	m_storage = false;
	if (graphics.present_queue != nullptr) {
		create_info.imageSharingMode      = vk::SharingMode::eConcurrent; // (pictures that need draws are drawn on the graphics queue)
		create_info.queueFamilyIndexCount = static_cast<uint32_t>(graphics.both_queue_families.size());
		create_info.pQueueFamilyIndices   = graphics.both_queue_families.data();
		m_storage = (surface.capabilities.supportedUsageFlags & vk::ImageUsageFlagBits::eStorage) && (swapchain_features & vk::FormatFeatureFlagBits::eStorageImage) &&
		            graphics.WritesWithoutFormat(format.format); // (the pass names no format)
		if (m_storage) {
			create_info.imageUsage |= vk::ImageUsageFlagBits::eStorage;
		} else {
			std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: the display's images (format %d) can't be written by a compute pass: every picture is drawn, on the "
			             "graphics queue\n", static_cast<int>(m_format));
		}
	}
	create_info.preTransform     = transform;
	create_info.compositeAlpha   = composite;
	switch (Config::GetPresentMode()) {
		case Config::PresentMode::Mailbox:
			create_info.presentMode = vk::PresentModeKHR::eMailbox;
			break;
		case Config::PresentMode::Immediate:
			create_info.presentMode = vk::PresentModeKHR::eImmediate;
			break;
		case Config::PresentMode::Fifo:
		default: create_info.presentMode = vk::PresentModeKHR::eFifo; break;
	}
	if (std::find(surface.present_modes.begin(), surface.present_modes.end(),
	              create_info.presentMode) == surface.present_modes.end()) {
		LOGF("warning: requested present mode is unavailable; falling back to Fifo\n");
		const std::string asked = create_info.presentMode == vk::PresentModeKHR::eMailbox ? "Mailbox" : "Immediate"; // (the Present mode row's names)
		Picture::Control::ReportFallback("present_mode", {.asked = asked, .runs = {"fifo", "FIFO"}, .why = {Picture::Control::Because::NotByScreen, asked}}); // (G47 E4)
		create_info.presentMode = vk::PresentModeKHR::eFifo;
	}
	create_info.clipped = VK_TRUE;
	RequireVulkanSuccess(graphics.device.createSwapchainKHR(&create_info, nullptr, &m_handle),
	                     "vkCreateSwapchainKHR");
	EXIT_IF(m_handle == nullptr);
	LOGF("Vulkan presentation: %s\n", m_hdr_active ? "HDR10 (PQ)" : "SDR");
	// KYTY_HDR_METADATA=1 (libs/hdrCalibrationStore.h): the calibration a game is answered goes on the HDR10 swapchain
	// as HDR metadata. BT.2020 primaries, D65 white. Set once per swapchain: a later Adjust HDR result is carried by
	// the next swapchain.
	if (m_hdr_active && Libs::SystemService::HdrCalibration::Store::MetadataWanted()) {
		if (VULKAN_HPP_DEFAULT_DISPATCHER.vkSetHdrMetadataEXT == nullptr) {
			Common::Live::Stat("[hdr] HDR metadata asked (KYTY_HDR_METADATA=1), not set: the device has no VK_EXT_hdr_metadata");
		} else {
			const auto          l = Libs::SystemService::HdrCalibration::Store::Current();
			vk::HdrMetadataEXT  md {};
			md.sType                     = vk::StructureType::eHdrMetadataEXT;
			md.displayPrimaryRed         = vk::XYColorEXT {0.708f, 0.292f};
			md.displayPrimaryGreen       = vk::XYColorEXT {0.170f, 0.797f};
			md.displayPrimaryBlue        = vk::XYColorEXT {0.131f, 0.046f};
			md.whitePoint                = vk::XYColorEXT {0.3127f, 0.3290f};
			md.maxLuminance              = l.peak;
			md.minLuminance              = l.min;
			md.maxContentLightLevel      = l.peak;
			md.maxFrameAverageLightLevel = l.frame;
			graphics.device.setHdrMetadataEXT(1, &m_handle, &md);
			char line[200];
			std::snprintf(line, sizeof(line), "[hdr] HDR metadata set on the swapchain (KYTY_HDR_METADATA=1): mastering %.0f / %.4f nits, content peak %.0f, frame average %.0f",
			              static_cast<double>(l.peak), static_cast<double>(l.min), static_cast<double>(l.peak), static_cast<double>(l.frame));
			Common::Live::Stat(line);
		}
	}

	m_images = EnumerateVulkan<vk::Image>(
	    "vkGetSwapchainImagesKHR", [&](uint32_t* count, vk::Image* images) {
		    return graphics.device.getSwapchainImagesKHR(m_handle, count, images);
	    });
	EXIT_NOT_IMPLEMENTED(m_images.empty());

	m_image_views.resize(m_images.size());
	for (size_t i = 0; i < m_images.size(); i++) {
		vk::ImageViewCreateInfo view {};
		view.sType                           = vk::StructureType::eImageViewCreateInfo;
		view.image                           = m_images[i];
		view.viewType                        = vk::ImageViewType::e2D;
		view.format                          = m_format;
		view.components                      = {};
		view.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
		view.subresourceRange.baseArrayLayer = 0;
		view.subresourceRange.baseMipLevel   = 0;
		view.subresourceRange.layerCount     = 1;
		view.subresourceRange.levelCount     = 1;
		RequireVulkanSuccess(graphics.device.createImageView(&view, nullptr, &m_image_views[i]),
		                     "vkCreateImageView");
		EXIT_IF(m_image_views[i] == nullptr);
	}

	vk::SemaphoreCreateInfo semaphore_info {};
	semaphore_info.sType = vk::StructureType::eSemaphoreCreateInfo;
	m_image_acquired.resize(m_images.size());
	m_image_acquired_ticks.assign(m_images.size(), 0);
	m_render_complete.resize(m_images.size());
	for (size_t i = 0; i < m_images.size(); i++) {
		RequireVulkanSuccess(
		    graphics.device.createSemaphore(&semaphore_info, nullptr, &m_image_acquired[i]),
		    "create swapchain image-acquired semaphore");
		RequireVulkanSuccess(
		    graphics.device.createSemaphore(&semaphore_info, nullptr, &m_render_complete[i]),
		    "create swapchain render-complete semaphore");
	}
	RequireVulkanSuccess(graphics.device.createSemaphore(&semaphore_info, nullptr, &m_render_spare),
	                     "create swapchain render-complete semaphore");

	// After Release(), the overlay pipeline and the system overlay were built for the released
	// swapchain's format and image count; they stay only if this one has the same.
	if (m_kept_image_count != 0) {
		if (kept_format != m_format || m_kept_image_count != m_images.size()) {
			DestroyOverlayObjects();
		}
		m_kept_image_count = 0;
	}
}

Swapchain::~Swapchain() {
	Destroy();
}

static void DrainPresentQueue(GraphicContext& graphics) {
	if (graphics.present_queue == nullptr) return;
	Common::LockGuard lock(graphics.present_queue_mutex);
	RequireVulkanSuccess(graphics.present_queue.waitIdle(), "wait for the presenter's queue");
}

void Swapchain::Destroy() {
	if (m_handle == nullptr && m_image_acquired.empty() && m_render_complete.empty() &&
	    m_image_views.empty() && m_kept_image_count == 0) {
		return;
	}
	auto& graphics = m_window.graphic_ctx;

	{
		Common::LockGuard queue_lock(graphics.queue_mutex);
		RequireVulkanSuccess(graphics.queue.waitIdle(), "wait for swapchain queue");
	}
	DrainPresentQueue(graphics);
	DestroyOverlayObjects();
	m_present_pass.reset();
	DestroySwapchainObjects();
	m_format           = vk::Format::eUndefined;
	m_kept_image_count = 0;
}

void Swapchain::Release(CommandScheduler& scheduler) {
	if (m_handle == nullptr) {
		return;
	}
	auto& graphics = m_window.graphic_ctx;
	// The last present command buffer has run once its tick is done. The presentation engine's wait on
	// the render-complete semaphores is queue work too, so the queue is drained as well before the
	// semaphores and the swapchain go; this happens once per switch to direct flips.
	scheduler.Wait(scheduler.CurrentTick() - 1);
	{
		Common::LockGuard queue_lock(graphics.queue_mutex);
		RequireVulkanSuccess(graphics.queue.waitIdle(), "wait for swapchain queue");
	}
	DrainPresentQueue(graphics);
	m_kept_image_count = ImageCount();
	DestroySwapchainObjects();
}

void Swapchain::DestroyOverlayObjects() {
	auto& graphics = m_window.graphic_ctx;
	if (m_system_overlay != nullptr) {
		m_system_overlay->ReleaseVulkan();
	}
	m_postfx.reset();
	graphics.device.destroyPipeline(m_overlay_pipeline, nullptr);
	graphics.device.destroyPipelineLayout(m_overlay_layout, nullptr);
	graphics.device.destroyDescriptorSetLayout(m_overlay_descriptors, nullptr);
	graphics.device.destroySampler(m_overlay_sampler, nullptr);
	m_overlay_pipeline    = nullptr;
	m_overlay_layout      = nullptr;
	m_overlay_descriptors = nullptr;
	m_overlay_sampler     = nullptr;
}

void Swapchain::DestroySwapchainObjects() {
	auto& graphics = m_window.graphic_ctx;
	for (const auto semaphore: m_image_acquired) {
		if (semaphore != nullptr) {
			graphics.device.destroySemaphore(semaphore, nullptr);
		}
	}
	for (const auto semaphore: m_render_complete) {
		if (semaphore != nullptr) {
			graphics.device.destroySemaphore(semaphore, nullptr);
		}
	}
	if (m_render_spare != nullptr) {
		graphics.device.destroySemaphore(m_render_spare, nullptr);
		m_render_spare = nullptr;
	}
	for (const auto view: m_image_views) {
		if (view != nullptr) {
			graphics.device.destroyImageView(view, nullptr);
		}
	}
	if (m_handle != nullptr) {
		graphics.device.destroySwapchainKHR(m_handle, nullptr);
	}

	m_handle        = nullptr;
	m_extent        = {};
	m_window_extent = {};
	m_frame_index   = 0;
	m_next_sync     = 0;
	m_images.clear();
	m_image_views.clear();
	m_image_acquired.clear();
	m_image_acquired_ticks.clear();
	m_render_complete.clear();
}

void Swapchain::Recreate(bool surface_lost) {
	Destroy();
	if (surface_lost) {
#if defined(__APPLE__)
		// Surface recreation goes through SDL_Vulkan_CreateSurface, which touches the
		// window's view/layer and must run on the main thread on macOS.
		EXIT_IF(!SDL_RunOnMainThread(
		    [](void* window) { static_cast<WindowContext*>(window)->RecreateSurface(); }, &m_window,
		    true));
#else
		m_window.RecreateSurface();
#endif
	}
	Create();
}

bool Swapchain::NeedsResize() const {
	Common::LockGuard lock(m_window.mutex);
	return m_handle == nullptr || m_window_extent.width != m_window.graphic_ctx.screen_width ||
	       m_window_extent.height != m_window.graphic_ctx.screen_height;
}

Swapchain::Status Swapchain::AcquireNextImage(CommandScheduler& scheduler, bool wait) {
	// Repeated frames can wrap the semaphore ring without acquiring a new source frame.
	// Wait for the submission that consumed this slot before signaling it again.
	if (!wait && !scheduler.IsFree(m_image_acquired_ticks[m_next_sync])) {
		return Status::NotReady;
	}
	scheduler.Wait(m_image_acquired_ticks[m_next_sync]);
	uint32_t   image  = 0;
	const auto result = m_window.graphic_ctx.device.acquireNextImageKHR(
	    m_handle, wait ? std::numeric_limits<uint64_t>::max() : 0, m_image_acquired[m_next_sync], nullptr, &image);
	switch (result) {
		case vk::Result::eSuccess:
			m_image_index = image;
			m_frame_index = m_next_sync;
			m_next_sync   = (m_next_sync + 1u) % static_cast<uint32_t>(m_images.size());
			break;
		case vk::Result::eNotReady:
		case vk::Result::eTimeout: return Status::NotReady;
		case vk::Result::eSuboptimalKHR:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eSuboptimalKHR\n");
			return Status::Recreate;
		case vk::Result::eErrorOutOfDateKHR:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eErrorOutOfDateKHR\n");
			return Status::Recreate;
		case vk::Result::eErrorUnknown:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eErrorUnknown\n");
			return Status::Recreate;
		case vk::Result::eErrorSurfaceLostKHR:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eErrorSurfaceLostKHR\n");
			return Status::SurfaceLost;
		default: EXIT("vkAcquireNextImageKHR failed: %s\n", vk::to_string(result).c_str());
	}
	return Status::Success;
}

bool Swapchain::PrepareSystemOverlay() {
	if (m_system_overlay == nullptr) {
		m_system_overlay = std::make_unique<SystemOverlay>(m_window.graphic_ctx);
	}
	return m_system_overlay->PrepareFrame(m_extent, m_format, ImageCount());
}

bool Swapchain::RecordHeadsetOverlay(CommandBuffer& command, Vr::HeadsetOverlay& headset) {
	return m_system_overlay->RecordForHeadset(command.Handle(), headset);
}

static vk::Rect2D FitAspect(const vk::Extent3D& source, const vk::Extent2D& target) {
	const uint64_t src_w = std::max(source.width, 1u);
	const uint64_t src_h = std::max(source.height, 1u);
	uint32_t       w     = target.width;
	uint32_t       h     = target.height;
	if (src_w * h > src_h * w) {
		h = std::max<uint32_t>(1, static_cast<uint32_t>(src_h * w / src_w));
	} else {
		w = std::max<uint32_t>(1, static_cast<uint32_t>(src_w * h / src_h));
	}
	return {{static_cast<int32_t>((target.width - w) / 2),
	         static_cast<int32_t>((target.height - h) / 2)},
	        {w, h}};
}

void Swapchain::DrawLayer(vk::CommandBuffer command, const Presenter::Layer& layer,
                          const vk::Rect2D& rect) {
	auto device = m_window.graphic_ctx.device;
	if (m_overlay_pipeline == nullptr) {
		vk::SamplerCreateInfo sampler {};
		sampler.magFilter    = vk::Filter::eLinear;
		sampler.minFilter    = vk::Filter::eLinear;
		sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
		RequireVulkanSuccess(device.createSampler(&sampler, nullptr, &m_overlay_sampler),
		                     "create video-out overlay sampler");
		const vk::DescriptorSetLayoutBinding binding {0, vk::DescriptorType::eCombinedImageSampler,
		                                              1, vk::ShaderStageFlagBits::eFragment};
		vk::DescriptorSetLayoutCreateInfo    descriptors {};
		descriptors.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
		descriptors.bindingCount = 1;
		descriptors.pBindings    = &binding;
		RequireVulkanSuccess(
		    device.createDescriptorSetLayout(&descriptors, nullptr, &m_overlay_descriptors),
		    "create video-out overlay descriptor layout");
		const vk::PushConstantRange alpha {vk::ShaderStageFlagBits::eFragment, 0, sizeof(uint32_t)};
		vk::PipelineLayoutCreateInfo layout {};
		layout.setLayoutCount         = 1;
		layout.pSetLayouts            = &m_overlay_descriptors;
		layout.pushConstantRangeCount = 1;
		layout.pPushConstantRanges    = &alpha;
		RequireVulkanSuccess(device.createPipelineLayout(&layout, nullptr, &m_overlay_layout),
		                     "create video-out overlay pipeline layout");
		const auto vertex   = CompileSPV(GPU_BLIT_FS_TRIANGLE_SPV, device);
		const auto fragment = CompileSPV(GPU_VIDEO_OUT_OVERLAY_SPV, device);
		std::array<vk::PipelineShaderStageCreateInfo, 2> stages {};
		stages[0].stage  = vk::ShaderStageFlagBits::eVertex;
		stages[0].module = vertex;
		stages[0].pName  = "main";
		stages[1].stage  = vk::ShaderStageFlagBits::eFragment;
		stages[1].module = fragment;
		stages[1].pName  = "main";
		vk::PipelineVertexInputStateCreateInfo   vertex_input {};
		vk::PipelineInputAssemblyStateCreateInfo assembly {};
		assembly.topology = vk::PrimitiveTopology::eTriangleList;
		vk::PipelineViewportStateCreateInfo viewport {};
		viewport.viewportCount = 1;
		viewport.scissorCount  = 1;
		vk::PipelineRasterizationStateCreateInfo rasterization {};
		rasterization.lineWidth = 1.0f;
		vk::PipelineMultisampleStateCreateInfo multisample {};
		multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;
		vk::PipelineColorBlendAttachmentState attachment {};
		attachment.blendEnable         = VK_TRUE;
		attachment.srcColorBlendFactor = vk::BlendFactor::eOne;
		attachment.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
		attachment.srcAlphaBlendFactor = vk::BlendFactor::eOne;
		attachment.dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
		attachment.colorWriteMask = vk::ColorComponentFlagBits::eR |
		                            vk::ColorComponentFlagBits::eG |
		                            vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
		vk::PipelineColorBlendStateCreateInfo blend {};
		blend.attachmentCount = 1;
		blend.pAttachments    = &attachment;
		const std::array dynamic_states {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
		vk::PipelineDynamicStateCreateInfo dynamic {};
		dynamic.dynamicStateCount = static_cast<uint32_t>(dynamic_states.size());
		dynamic.pDynamicStates    = dynamic_states.data();
		vk::PipelineRenderingCreateInfo rendering {};
		rendering.colorAttachmentCount    = 1;
		rendering.pColorAttachmentFormats = &m_format;
		vk::GraphicsPipelineCreateInfo create {};
		create.pNext               = &rendering;
		create.stageCount          = static_cast<uint32_t>(stages.size());
		create.pStages             = stages.data();
		create.pVertexInputState   = &vertex_input;
		create.pInputAssemblyState = &assembly;
		create.pViewportState      = &viewport;
		create.pRasterizationState = &rasterization;
		create.pMultisampleState   = &multisample;
		create.pColorBlendState    = &blend;
		create.pDynamicState       = &dynamic;
		create.layout              = m_overlay_layout;
		RequireVulkanSuccess(
		    device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &m_overlay_pipeline),
		    "create video-out overlay pipeline");
		device.destroyShaderModule(fragment, nullptr);
		device.destroyShaderModule(vertex, nullptr);
	}
	auto& frame = *layer.frame;
	if (frame.view == nullptr) {
		vk::ImageViewCreateInfo view {};
		view.image            = frame.image.image;
		view.viewType         = vk::ImageViewType::e2D;
		view.format           = frame.image.format;
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		RequireVulkanSuccess(device.createImageView(&view, nullptr, &frame.view),
		                     "create video-out overlay image view");
	}
	const vk::DescriptorImageInfo image {m_overlay_sampler, frame.view,
	                                     vk::ImageLayout::eShaderReadOnlyOptimal};
	vk::WriteDescriptorSet        write {};
	write.dstBinding      = 0;
	write.descriptorCount = 1;
	write.descriptorType  = vk::DescriptorType::eCombinedImageSampler;
	write.pImageInfo      = &image;
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, m_overlay_layout, 0, 1, &write);
	// The main bus ignores alpha.
	const uint32_t flags = (layer.premultiplied_alpha ? 1u : 0u) | (m_hdr_active ? 2u : 0u) |
	                       frame.source_flags | (layer.bus == 0 ? 16u : 0u) | HdrToSdrFlag();
	command.pushConstants(m_overlay_layout, vk::ShaderStageFlagBits::eFragment, 0,
	                      sizeof(flags), &flags);
	command.bindPipeline(vk::PipelineBindPoint::eGraphics, m_overlay_pipeline);
	vk::RenderingAttachmentInfo attachment {};
	attachment.imageView   = m_image_views[m_image_index];
	attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
	attachment.loadOp      = vk::AttachmentLoadOp::eLoad;
	attachment.storeOp     = vk::AttachmentStoreOp::eStore;
	vk::RenderingInfo rendering {};
	rendering.renderArea.extent    = m_extent;
	rendering.layerCount           = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments    = &attachment;
	command.beginRendering(&rendering);
	const vk::Viewport viewport {static_cast<float>(rect.offset.x),
	                             static_cast<float>(rect.offset.y),
	                             static_cast<float>(rect.extent.width),
	                             static_cast<float>(rect.extent.height),
	                             0.0f,
	                             1.0f};
	command.setViewport(0, 1, &viewport);
	command.setScissor(0, 1, &rect);
	command.draw(3, 1, 0, 0);
	command.endRendering();
}

void Swapchain::RecordPresentCommands(CommandBuffer& command, Presenter::Frame* source,
                                      const Presenter::Layer& overlay, bool draw_system_overlay) {
	auto       vk_command      = command.Handle();
	const bool convert_source =
	    source != nullptr && VideoOutSourceNeedsDraw(source->source_flags, m_hdr_active);
	// Post-processing (KYTY_POSTFX_*, presentation/postFx.h) draws the frame through its pass where it would be blitted.
	const bool postfx_source   = source != nullptr && !convert_source && PostFx::Active();
	const bool blit_source     = source != nullptr && !convert_source && !postfx_source;
	const bool draw_overlay    = overlay.frame != nullptr;
	const bool draw_attachment = convert_source || postfx_source || draw_overlay || draw_system_overlay;
	if (blit_source) {
		source->Transit(vk_command, vk::ImageLayout::eTransferSrcOptimal,
		                vk::AccessFlagBits2::eTransferRead);
	}
	if (convert_source || postfx_source) {
		source->Transit(vk_command, vk::ImageLayout::eShaderReadOnlyOptimal,
		                vk::AccessFlagBits2::eShaderRead);
	}
	if (draw_overlay) {
		overlay.frame->Transit(vk_command, vk::ImageLayout::eShaderReadOnlyOptimal,
		                       vk::AccessFlagBits2::eShaderRead);
	}

	vk::ImageMemoryBarrier to_transfer {};
	to_transfer.sType                           = vk::StructureType::eImageMemoryBarrier;
	to_transfer.dstAccessMask                   = vk::AccessFlagBits::eTransferWrite;
	to_transfer.oldLayout                       = vk::ImageLayout::eUndefined;
	to_transfer.newLayout                       = vk::ImageLayout::eTransferDstOptimal;
	to_transfer.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	to_transfer.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	to_transfer.image                           = m_images[m_image_index];
	to_transfer.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
	to_transfer.subresourceRange.baseMipLevel   = 0;
	to_transfer.subresourceRange.levelCount     = 1;
	to_transfer.subresourceRange.baseArrayLayer = 0;
	to_transfer.subresourceRange.layerCount     = 1;
	// Match the acquire wait stage so the layout transition cannot precede acquisition.
	vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
	                           vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlags {}, 0,
	                           nullptr, 0, nullptr, 1, &to_transfer);

	const auto* aspect_source = source != nullptr ? source : overlay.frame;
	const auto  game_rect     = !Config::StretchEnabled() && aspect_source != nullptr
	                               ? FitAspect(aspect_source->image.extent, m_extent)
	                               : vk::Rect2D {{0, 0}, m_extent};
	if (source == nullptr || game_rect.extent != m_extent) {
		const vk::ClearColorValue black {};
		vk_command.clearColorImage(m_images[m_image_index], vk::ImageLayout::eTransferDstOptimal,
		                           &black, 1, &to_transfer.subresourceRange);
		if (blit_source) {
			vk::ImageMemoryBarrier after_clear = to_transfer;
			after_clear.srcAccessMask          = vk::AccessFlagBits::eTransferWrite;
			after_clear.oldLayout              = vk::ImageLayout::eTransferDstOptimal;
			vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
			                           vk::PipelineStageFlagBits::eTransfer,
			                           vk::DependencyFlags {}, 0, nullptr, 0, nullptr, 1,
			                           &after_clear);
		}
	}
	if (blit_source) {
		vk::ImageBlit region {};
		region.srcSubresource.aspectMask     = vk::ImageAspectFlagBits::eColor;
		region.srcSubresource.mipLevel       = 0;
		region.srcSubresource.baseArrayLayer = 0;
		region.srcSubresource.layerCount     = 1;
		region.srcOffsets[1].x               = static_cast<int>(source->image.extent.width);
		region.srcOffsets[1].y               = static_cast<int>(source->image.extent.height);
		region.srcOffsets[1].z               = 1;
		region.dstSubresource.aspectMask     = vk::ImageAspectFlagBits::eColor;
		region.dstSubresource.mipLevel       = 0;
		region.dstSubresource.baseArrayLayer = 0;
		region.dstSubresource.layerCount     = 1;
		region.dstOffsets[0].x = game_rect.offset.x;
		region.dstOffsets[0].y = game_rect.offset.y;
		region.dstOffsets[1].x = game_rect.offset.x + static_cast<int>(game_rect.extent.width);
		region.dstOffsets[1].y = game_rect.offset.y + static_cast<int>(game_rect.extent.height);
		region.dstOffsets[1].z               = 1;
		vk_command.blitImage(source->image.image, vk::ImageLayout::eTransferSrcOptimal,
		                     m_images[m_image_index], vk::ImageLayout::eTransferDstOptimal, 1,
		                     &region, vk::Filter::eLinear);
	}

	vk::ImageMemoryBarrier to_present {};
	to_present.sType               = vk::StructureType::eImageMemoryBarrier;
	to_present.srcAccessMask       = vk::AccessFlagBits::eTransferWrite;
	to_present.dstAccessMask       = draw_attachment ? vk::AccessFlagBits::eColorAttachmentRead |
	                                                       vk::AccessFlagBits::eColorAttachmentWrite
	                                                 : vk::AccessFlagBits::eMemoryRead;
	to_present.oldLayout           = vk::ImageLayout::eTransferDstOptimal;
	to_present.newLayout           = draw_attachment ? vk::ImageLayout::eColorAttachmentOptimal
	                                                 : vk::ImageLayout::ePresentSrcKHR;
	to_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	to_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	to_present.image               = m_images[m_image_index];
	to_present.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
	to_present.subresourceRange.baseMipLevel   = 0;
	to_present.subresourceRange.levelCount     = 1;
	to_present.subresourceRange.baseArrayLayer = 0;
	to_present.subresourceRange.layerCount     = 1;
	vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
	                           draw_attachment ? vk::PipelineStageFlagBits::eColorAttachmentOutput
	                                           : vk::PipelineStageFlagBits::eAllCommands,
	                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0, nullptr, 1,
	                           &to_present);
	if (draw_attachment) {
		// Each pass blends over the color writes of the previous one.
		to_present.srcAccessMask      = vk::AccessFlagBits::eColorAttachmentWrite;
		to_present.oldLayout          = vk::ImageLayout::eColorAttachmentOptimal;
		const auto attachment_barrier = [&] {
			vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
			                           vk::PipelineStageFlagBits::eColorAttachmentOutput,
			                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0, nullptr, 1,
			                           &to_present);
		};
		if (postfx_source) {
			if (source->view == nullptr) {
				vk::ImageViewCreateInfo view {};
				view.image            = source->image.image;
				view.viewType         = vk::ImageViewType::e2D;
				view.format           = source->image.format;
				view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
				RequireVulkanSuccess(m_window.graphic_ctx.device.createImageView(&view, nullptr, &source->view),
				                     "create post-processing source view");
			}
			if (m_postfx == nullptr) {
				m_postfx = std::make_unique<PostFxPass>(m_window.graphic_ctx);
				// (stderr, not LOGF: the box runs with Kyty's printf log off, and this is what says the pass is in use)
				std::fprintf(stderr, "PostFx: active, source %ux%u format %d, output %ux%u%s\n", source->image.extent.width,
				             source->image.extent.height, static_cast<int>(source->image.format), m_extent.width, m_extent.height,
				             m_hdr_active ? " HDR10" : "");
			}
			if (!m_postfx->Record(vk_command, source->view, {source->image.extent.width, source->image.extent.height},
			                      (source->source_flags & 4u) != 0, m_image_views[m_image_index], m_format, m_extent, game_rect)) {
				EXIT("no memory for the post-processing of %ux%u\n", source->image.extent.width, source->image.extent.height);
			}
			if (draw_overlay || draw_system_overlay) {
				attachment_barrier();
			}
		}
		if (convert_source) {
			DrawLayer(vk_command, {source, 0, false}, game_rect);
			if (draw_overlay || draw_system_overlay) {
				attachment_barrier();
			}
		}
		if (draw_overlay) {
			DrawLayer(vk_command, overlay, game_rect);
			if (draw_system_overlay) {
				attachment_barrier();
			}
		}
		if (draw_system_overlay) {
			m_system_overlay->Record(vk_command, m_image_views[m_image_index]);
		}
		if ((draw_overlay || draw_system_overlay) && source != nullptr && source->mark.Is()) { // (once more, over what was laid on the picture)
			attachment_barrier();
			Fkat::Draw(vk_command, m_image_views[m_image_index], game_rect, m_hdr_active ? 4u : 0u, source->mark, Fkat::Part::Blocks);
		}
		to_present.dstAccessMask = vk::AccessFlagBits::eMemoryRead;
		to_present.newLayout     = vk::ImageLayout::ePresentSrcKHR;
		vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
		                           vk::PipelineStageFlagBits::eAllCommands,
		                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0, nullptr, 1,
		                           &to_present);
	}
}

void Swapchain::RecordPresentPass(CommandBuffer& command, Presenter::Frame& source, const std::optional<OverlayPanel::Shown>& panel, const MarkPass* marks) {
	if (m_present_pass == nullptr) m_present_pass = std::make_unique<PresentPass>(m_window.graphic_ctx);
	source.EnsureView(m_window.graphic_ctx);
	source.Transit(command.Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	const auto rect = Config::StretchEnabled() ? vk::Rect2D {{0, 0}, m_extent} : FitAspect(source.image.extent, m_extent);
	// As RecordPresentCommands and DrawLayer have it: a picture that needs no conversion is shown as it is.
	const uint32_t flags = VideoOutSourceNeedsDraw(source.source_flags, m_hdr_active) ? (m_hdr_active ? 2u : 0u) | source.source_flags | 16u | HdrToSdrFlag() : 16u;
	if (!panel || !source.mark.Is()) marks = nullptr; // (they are in the picture; over what is laid on it they come once more)
	std::optional<Fkat::Fills> fills; // (4 KB: only where there are marks)
	if (marks != nullptr) fills = Fkat::FillsOf(rect, m_hdr_active ? 4u : 0u, source.mark, Fkat::Part::Blocks);
	m_present_pass->Record(command.Handle(), source.view, m_images[m_image_index], m_image_views[m_image_index], m_extent, rect, flags, panel, marks, fills ? &*fills : nullptr);
}

uint64_t Swapchain::Submit(CommandScheduler& scheduler, bool again) {
	SubmitInfo submit;
	if (again) {
		// The first pass took the acquisition's semaphore and signals the image's own, which no present has
		// waited for: this pass waits for it instead and signals another, which becomes the image's.
		submit.AddWait(m_render_complete[m_image_index], 1, vk::PipelineStageFlagBits::eTransfer);
		std::swap(m_render_complete[m_image_index], m_render_spare);
	} else {
		submit.AddWait(m_image_acquired[m_frame_index], 1, vk::PipelineStageFlagBits::eTransfer);
	}
	submit.AddSignal(m_render_complete[m_image_index]);
	const auto tick                       = scheduler.Submit(submit);
	m_image_acquired_ticks[m_frame_index] = tick;
	return tick;
}

Swapchain::Status Swapchain::Present() {
	const auto         ready = m_render_complete[m_image_index];
	vk::PresentInfoKHR present {};
	present.sType              = vk::StructureType::ePresentInfoKHR;
	present.swapchainCount     = 1;
	present.pSwapchains        = &m_handle;
	present.pImageIndices      = &m_image_index;
	present.pWaitSemaphores    = &ready;
	present.waitSemaphoreCount = 1;

	vk::Result result;
	if (auto& graphics = m_window.graphic_ctx; graphics.present_queue != nullptr) {
		Common::LockGuard lock(graphics.present_queue_mutex);
		result = graphics.present_queue.presentKHR(&present);
	} else {
		Common::LockGuard lock(graphics.queue_mutex);
		result = graphics.queue.presentKHR(&present);
	}
	switch (result) {
		case vk::Result::eSuccess: break;
		case vk::Result::eSuboptimalKHR:
			LOGF("vkQueuePresentKHR returned vk::Result::eSuboptimalKHR\n");
			return Status::Recreate;
		case vk::Result::eErrorOutOfDateKHR:
			LOGF("vkQueuePresentKHR returned vk::Result::eErrorOutOfDateKHR\n");
			return Status::Recreate;
		case vk::Result::eErrorSurfaceLostKHR:
			LOGF("vkQueuePresentKHR returned vk::Result::eErrorSurfaceLostKHR\n");
			return Status::SurfaceLost;
		default: EXIT("vkQueuePresentKHR failed: %s\n", vk::to_string(result).c_str());
	}
	return Status::Success;
}

// KYTY_PRESENT_TILED_IMPORT=1 (read once; on by default since 2026-12-17, =0 off; needs VK_EXT_image_drm_format_modifier, enabled at device
// creation only with this switch): native primary mode, a flip's display buffer in the PS5's render-target layout
// (TileMode::kRenderTarget, 4 bytes a pixel, single dma-buf piece, no compression or colour transform) is imported as
// a Vulkan image with the matching DRM format modifier (AMD GFX10 SW_64KB_R_X, PIPE_XOR_BITS 4, no DCC: the one
// directPresent.cpp shows display buffers with) and copied into the frame in one pass: no detile into scratch and no
// copy of the scratch. Anything not eligible, or an import that fails, is read by DisplaySource.
// Imports are cached per (dma-buf inode, offset, size, format): at most kMax, the least recently used one is evicted
// and destroyed once the GPU is past its last use (scheduler deferral).
static bool PresentTiledImport() {
	static const bool on = [] {
		const char* v = Libs::Graphics::NativeGpu::PresentTiledImportSetting();
		return v != nullptr && v[0] == '1' && v[1] == '\0';
	}();
	return on;
}

class TiledImports {
public:
	static constexpr uint64_t kModifier = 0x0200000000801b02ull;
	static constexpr size_t   kMax      = 8;

	// The imported image of the display buffer `info`, or null (not eligible / failed: the caller takes another path).
	// `fresh`: imported now, still in UNDEFINED layout.
	vk::Image Get(GraphicContext& ctx, CommandScheduler& scheduler, const ImageInfo& info, vk::Format format, bool* fresh) {
		*fresh = false;
		if (!ctx.drm_modifier_import_enabled) return Refuse(0, "VK_EXT_image_drm_format_modifier not enabled", info);
		if (m_failed) return nullptr;
		if (info.tile_mode != Prospero::TileMode::kRenderTarget) return Refuse(1, "tile mode", info);
		if (info.bytes_per_block != 4) return Refuse(2, "bytes per block", info);
		if (info.samples > 1 || info.resources.layers != 1) return Refuse(3, "samples / layers", info);
		if (info.metadata.compression != VideoOutCompression::Uncompressed || info.HasMetadata()) {
			return Refuse(4, "compression / metadata", info);
		}
		if (info.GetColorTransform() != ColorTransform::None) return Refuse(5, "colour transform", info);
		if (format != vk::Format::eA2B10G10R10UnormPack32 && format != vk::Format::eA2R10G10B10UnormPack32 &&
		    format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eB8G8R8A8Unorm) {
			return Refuse(6, "format", info);
		}
		std::vector<NativeGpu::NativeDmabufPiece> pieces;
		if (!NativeGpu::ShadowDmabufPieces(info.data.address, info.data.size, pieces)) return Refuse(7, "no dma-buf pieces", info);
		if (pieces.size() != 1 || pieces[0].len < info.data.size) return Refuse(8, "not one dma-buf piece", info);
		const auto& piece = pieces[0];
		struct stat st {};
		if (::fstat(piece.fd, &st) != 0) return Refuse(9, "fstat", info);
		std::lock_guard lock(m_mutex);
		m_tick++;
		for (auto& e: m_entries) {
			if (e.ino == st.st_ino && e.offset == piece.bo_offset && e.width == info.extent.width &&
			    e.height == info.extent.height && e.format == format) {
				e.last_use = m_tick;
				*fresh     = e.fresh;
				e.fresh    = false;
				return e.image;
			}
		}
		Entry e {st.st_ino, piece.bo_offset, info.extent.width, info.extent.height, format};
		if (!Import(ctx, piece, e)) return nullptr;
		if (m_entries.size() >= kMax) {
			auto lru = std::min_element(m_entries.begin(), m_entries.end(),
			                            [](const Entry& a, const Entry& b) { return a.last_use < b.last_use; });
			scheduler.DeferOperation([device = ctx.device, image = lru->image, memory = lru->memory]() {
				device.destroyImage(image);
				device.freeMemory(memory);
			});
			m_entries.erase(lru);
			m_evicted++;
		}
		e.last_use = m_tick;
		e.fresh    = false;
		m_entries.push_back(e);
		m_imported++;
		std::fprintf(stderr, "presenter: KYTY_PRESENT_TILED_IMPORT: imported %ux%u display buffer (format %d, dma-buf offset "
		             "0x%llx of 0x%llx), %zu cached, %llu imported, %llu evicted\n", info.extent.width, info.extent.height,
		             static_cast<int>(format), static_cast<unsigned long long>(piece.bo_offset),
		             static_cast<unsigned long long>(piece.bo_size), m_entries.size(),
		             static_cast<unsigned long long>(m_imported), static_cast<unsigned long long>(m_evicted));
		*fresh = true;
		return e.image;
	}

private:
	struct Entry {
		ino_t            ino      = 0;
		uint64_t         offset   = 0;
		uint32_t         width    = 0;
		uint32_t         height   = 0;
		vk::Format       format   = vk::Format::eUndefined;
		vk::Image        image    = nullptr;
		vk::DeviceMemory memory   = nullptr;
		uint64_t         last_use = 0;
		bool             fresh    = false;
	};

	// Each reason is logged once a session.
	vk::Image Refuse(int bit, const char* why, const ImageInfo& info) {
		if ((m_refused.fetch_or(1u << bit) & (1u << bit)) == 0) {
			std::fprintf(stderr, "presenter: KYTY_PRESENT_TILED_IMPORT: %ux%u display buffer (format %d, tile mode %d, %u bytes "
			             "a block) not imported: %s\n", info.extent.width, info.extent.height, static_cast<int>(info.pixel_format),
			             static_cast<int>(info.tile_mode), static_cast<unsigned>(info.bytes_per_block), why);
		}
		return nullptr;
	}

	bool Fail(const char* what, int code) {
		std::fprintf(stderr, "presenter: KYTY_PRESENT_TILED_IMPORT: %s failed (%d); display buffers take the detile path "
		             "for the rest of the session\n", what, code);
		m_failed = true;
		return false;
	}

	bool Import(GraphicContext& ctx, const NativeGpu::NativeDmabufPiece& piece, Entry& e) {
		const auto& device = ctx.device;
		// The pitch RADV computes for SW_64KB_R_X at 4 bytes a pixel: 128-pixel blocks (it must match exactly).
		vk::SubresourceLayout plane {};
		plane.offset   = piece.bo_offset;
		plane.rowPitch = static_cast<uint64_t>((e.width + 127u) & ~127u) * 4u;
		vk::ImageDrmFormatModifierExplicitCreateInfoEXT modifier {};
		modifier.drmFormatModifier           = kModifier;
		modifier.drmFormatModifierPlaneCount = 1;
		modifier.pPlaneLayouts               = &plane;
		vk::ExternalMemoryImageCreateInfo external {};
		external.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
		external.pNext       = &modifier;
		vk::ImageCreateInfo ci {};
		ci.pNext         = &external;
		ci.imageType     = vk::ImageType::e2D;
		ci.format        = e.format;
		ci.extent        = vk::Extent3D {e.width, e.height, 1};
		ci.mipLevels     = 1;
		ci.arrayLayers   = 1;
		ci.samples       = vk::SampleCountFlagBits::e1;
		ci.tiling        = vk::ImageTiling::eDrmFormatModifierEXT;
		ci.usage         = vk::ImageUsageFlagBits::eTransferSrc;
		ci.sharingMode   = vk::SharingMode::eExclusive;
		ci.initialLayout = vk::ImageLayout::eUndefined;
		ctx.ShareWithPresentQueue(ci);
		const auto created = device.createImage(ci);
		if (created.result != vk::Result::eSuccess) return Fail("vkCreateImage with the modifier", static_cast<int>(created.result));
		const vk::Image image        = created.value;
		const auto      requirements = device.getImageMemoryRequirements(image);
		const auto      properties   = device.getMemoryFdPropertiesKHR(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, piece.fd);
		const uint32_t  types        = properties.result == vk::Result::eSuccess
		                                   ? properties.value.memoryTypeBits & requirements.memoryTypeBits
		                                   : 0u;
		if (types == 0 || requirements.size > piece.bo_size) {
			device.destroyImage(image);
			return Fail("memory types / size", static_cast<int>(types));
		}
		const int fd = ::dup(piece.fd); // the import takes ownership
		if (fd < 0) {
			device.destroyImage(image);
			return Fail("dup", errno);
		}
		vk::MemoryDedicatedAllocateInfo dedicated {};
		dedicated.image = image;
		vk::ImportMemoryFdInfoKHR import {};
		import.handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
		import.fd         = fd;
		import.pNext      = &dedicated;
		vk::MemoryAllocateInfo allocate {};
		allocate.pNext           = &import;
		allocate.allocationSize  = piece.bo_size;
		allocate.memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(types));
		const auto allocated     = device.allocateMemory(allocate);
		if (allocated.result != vk::Result::eSuccess) {
			::close(fd);
			device.destroyImage(image);
			return Fail("vkAllocateMemory (dma-buf import)", static_cast<int>(allocated.result));
		}
		if (device.bindImageMemory(image, allocated.value, 0) != vk::Result::eSuccess) {
			device.freeMemory(allocated.value);
			device.destroyImage(image);
			return Fail("vkBindImageMemory", 0);
		}
		e.image  = image;
		e.memory = allocated.value;
		return true;
	}

	std::mutex         m_mutex;
	std::vector<Entry> m_entries;
	uint64_t           m_tick     = 0;
	uint64_t           m_imported = 0;
	uint64_t           m_evicted  = 0;
	bool               m_failed   = false;
	std::atomic<uint32_t> m_refused {0};
};

static TiledImports& GetTiledImports() {
	static TiledImports t;
	return t;
}

// KYTY_PRESENT_DCC_COMPARE=N (test, read once; unset or 0: off). Needs the BC-250 test RADV (Mesa patch 0008) with
// RADV_BC250_KYTY_DCC_IMPORT=1, native primary mode and the plain copy keeping DCC (KYTY_NATIVE_GPU_DISPLAY_COPY 2,
// the default). Every Nth flip that is taken from a plain copy of a buffer the title draws with DCC (once that DCC is
// learned): the title's buffer is imported with its DCC as one Vulkan image (DRM format modifier 0x020000000091bb02:
// GFX10 SW_64KB_R_X, DCC with 64-byte independent blocks, constant encode, pipe-aligned, PIPE_XOR_BITS 4; or, for
// titles that draw with 256-byte blocks, 0x020000000088bb02, see DccCompare::ModifierFor; pixels
// and the learned metadata as two DISJOINT memory planes, each one dma-buf piece), and that image and the plain copy
// (the linear pixels KYTY_PRESENT_DIRECT_DETILE detiled for this flip; the plain buffer is several dma-buf pieces) are
// copied into two host buffers. Runs only on the DIRECT_DETILE path. A worker
// thread compares them byte for byte once the GPU is done and logs one line. One comparison in flight, at most
// kMaxCompares a session; imports cached (kMax, least recently used evicted after the GPU is past it). What is shown
// does not change. The first failure turns it off for the session.
// KYTY_PRESENT_DCC_IMPORT (=3 by default since 2026-12-17, =0 off; needs the side RADV with patch 0008 and RADV_BC250_KYTY_DCC_IMPORT=1,
// the DIRECT_DETILE path, native primary rendering with GEM backing): a flip of a DCC display buffer (presented from
// its plain copy, DisplayCopyMode 2) is shown by importing the title's buffer with its learned DCC (DccCompare's
// import, cached, carved into VRAM like the compare's) and copying it into the frame. =1: shown so, and from the
// first good import of a buffer on the translator leaves that buffer's copy pass out (Pm4Translator::DisplayCopy::
// skip); an import that fails later brings the pass back (that frame shows a stale plain copy). =2 (control for
// measurements): the same carve and import, the plain copy shown and the pass kept. Anything else: off.
static int PresentDccImport() {
	static const int mode = [] {
		const char* v = Libs::Graphics::NativeGpu::PresentDccImportSetting();
		// =3: as 1 (NativeGpu::DccImportFreesPlain gives the plain buffers' RAM back as well).
		return v != nullptr && v[0] >= '1' && v[0] <= '3' && v[1] == '\0' ? (v[0] == '3' ? 1 : v[0] - '0') : 0;
	}();
	return mode;
}

static uint32_t PresentDccCompareEvery() {
	static const uint32_t every = [] {
		const char* v = std::getenv("KYTY_PRESENT_DCC_COMPARE");
		if (v == nullptr) return 0u;
		const long n = std::strtol(v, nullptr, 10);
		return n > 0 && n < 100000 ? static_cast<uint32_t>(n) : 0u;
	}();
	return every;
}

class DccCompare {
public:
	// GFX10 SW_64KB_R_X, DCC with independent 64B blocks, 64B max compressed, constant encode, pipe-aligned,
	// PIPE_XOR_BITS 4 (DCC_CONTROL 0x80208: GT7, Yotei): the layout the presenter checks the driver for.
	static constexpr uint64_t kModifier    = 0x020000000091bb02ull;
	static constexpr size_t   kMax         = 8;
	static constexpr uint32_t kMaxCompares = 40;

	// The modifier that describes how the title drew the buffer, from its CB_COLORn_DCC_CONTROL, as patch 0008 builds
	// them (ac_bc250_kyty_dcc_modifier): GFX10 SW_64KB_R_X, DCC, pipe-aligned, PIPE_XOR_BITS 4, and the title's
	// INDEPENDENT_64B_BLOCKS (bit 9), INDEPENDENT_128B_BLOCKS (bit 20), MAX_COMPRESSED_BLOCK_SIZE (bits 6:5) and
	// ENABLE_CONSTANT_ENCODE_REG_WRITE (bit 19, the modifier's constant encode). GT7, Yotei 0x80208: kModifier;
	// Silksong 0x48: 0x020000000088bb02. 0: a layout no modifier describes (not DisplayDccImportable).
	static uint64_t ModifierFor(uint32_t control) {
		if (!NativeGpu::DisplayDccImportable(control)) return 0;
		return 0x020000000080bb02ull | (static_cast<uint64_t>((control >> 9u) & 1u) << 16u) |
		       (static_cast<uint64_t>((control >> 20u) & 1u) << 17u) | (static_cast<uint64_t>((control >> 5u) & 3u) << 18u) |
		       (static_cast<uint64_t>((control >> 19u) & 1u) << 20u);
	}

	// KYTY_PRESENT_DCC_IMPORT: the flip's buffer through its DCC import, or null (the plain copy is shown).
	// `known`: the buffer's compression as ShadowDisplayDccOf gave it, before the queue of the copy was chosen by it; null: the flip is not taken from a plain copy.
	vk::Image ForPresent(GraphicContext& ctx, CommandScheduler& scheduler, const ImageInfo& info, vk::Format format,
	                     const NativeGpu::NativeDisplayDcc* known, NativeGpu::NativeDisplayDcc* out) {
		std::lock_guard lock(m_mutex);
		if (m_off) return nullptr;
		if (known == nullptr) return Once(0, "the flip is not taken from a plain copy"), nullptr;
		const auto& d = *known;
		if (d.dcc == 0) return Once(1, "the title's DCC is not learned yet"), nullptr;
		if (d.width != info.extent.width || d.height != info.extent.height) return Once(2, "plain copy and buffer differ in size"), nullptr;
		if (!ctx.drm_modifier_import_enabled) return Off("VK_EXT_image_drm_format_modifier not enabled", 0), nullptr;
		if (!m_checked) {
			m_checked = true;
			if (!Listed(ctx, format, kModifier)) {
				Off("the modifier is not offered for this format (not the test RADV, or RADV_BC250_KYTY_DCC_IMPORT unset)",
				    static_cast<int>(format));
				return nullptr;
			}
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_IMPORT=%d: %s\n", PresentDccImport(),
			             PresentDccImport() == 1 ? "DCC display buffers shown through their import, copy passes left out"
			                                     : "control: imports made, plain copies shown, copy passes kept");
		}
		const auto image = GetDcc(ctx, scheduler, d, format);
		*out             = d;
		return image;
	}

	void Maybe(GraphicContext& ctx, CommandScheduler& scheduler, CommandBuffer& buffer, const ImageInfo& info, vk::Format format,
	           const DisplayUpload& upload) {
		std::lock_guard lock(m_mutex);
		if (m_off || m_started >= kMaxCompares) return;
		if (m_busy.load(std::memory_order_acquire)) {
			// A comparison not done after 600 flips: its deferred operation has not run (said once).
			if (++m_flips - m_busy_since == 600) {
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: comparison %u still waiting after 600 flips\n", m_started);
			}
			return;
		}
		if (m_flips++ % PresentDccCompareEvery() != 0) return;
		NativeGpu::NativeDisplayDcc d;
		if (!NativeGpu::ShadowDisplayDccOf(info.data.address, &d)) return Once(0, "the flip is not taken from a plain copy");
		if (d.dcc == 0) return Once(1, "the title's DCC is not learned yet");
		if (d.width != info.extent.width || d.height != info.extent.height) return Once(2, "plain copy and buffer differ in size");
		if (!ctx.drm_modifier_import_enabled) return Off("VK_EXT_image_drm_format_modifier not enabled", 0);
		if (!m_checked) {
			m_checked = true;
			if (!Listed(ctx, format, kModifier)) {
				return Off("the modifier is not offered for this format (not the test RADV, or RADV_BC250_KYTY_DCC_IMPORT unset)",
				           static_cast<int>(format));
			}
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: every %u flips, at most %u comparisons\n",
			             PresentDccCompareEvery(), kMaxCompares);
		}
		for (const auto& c: upload.copies) {
			if (c.imageSubresource.mipLevel != 0 || c.imageSubresource.baseArrayLayer != 0 || c.imageOffset.z != 0 ||
			    c.imageOffset.x < 0 || c.imageOffset.y < 0 ||
			    static_cast<uint64_t>(c.imageOffset.x) + c.imageExtent.width > d.width ||
			    static_cast<uint64_t>(c.imageOffset.y) + c.imageExtent.height > d.height) {
				return Once(3, "the detile's copies are not plain 2D regions of the buffer");
			}
		}
		const auto image = GetDcc(ctx, scheduler, d, format);
		if (!image) return;
		const uint64_t bytes = static_cast<uint64_t>(d.width) * d.height * 4u;
		Host           a;
		Host           b;
		Host           c; // raw-read control: the same pixels without DCC (empty when that import failed)
		if (!MakeHost(ctx, bytes, a) || !MakeHost(ctx, bytes, b) || (m_last_raw && !MakeHost(ctx, bytes, c))) {
			FreeHost(ctx.device, a);
			FreeHost(ctx.device, b);
			FreeHost(ctx.device, c);
			return Off("host buffers", 0);
		}
		const vk::Image raw = m_last_raw;
		auto                                   command = buffer.Handle();
		std::array<vk::ImageMemoryBarrier2, 1> barriers {};
		for (auto& barrier: barriers) {
			barrier.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
			barrier.srcAccessMask       = vk::AccessFlagBits2::eMemoryWrite;
			barrier.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
			barrier.dstAccessMask       = vk::AccessFlagBits2::eTransferRead;
			barrier.oldLayout           = vk::ImageLayout::eGeneral;
			barrier.newLayout           = vk::ImageLayout::eGeneral;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		}
		// The title's GPU writes the buffer and its metadata outside this device: acquire both from the external
		// owner each time, keeping the contents (GENERAL, never UNDEFINED).
		barriers[0].image               = image;
		barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
		barriers[0].dstQueueFamilyIndex = scheduler.RecordingFamily();
		vk::DependencyInfo dependency {};
		dependency.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
		dependency.pImageMemoryBarriers    = barriers.data();
		command.pipelineBarrier2(dependency);
		vk::BufferImageCopy region {};
		region.imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		region.imageExtent      = vk::Extent3D {d.width, d.height, 1};
		command.copyImageToBuffer(image, vk::ImageLayout::eGeneral, a.buffer, 1, &region);
		if (raw) {
			vk::ImageMemoryBarrier2 rb = barriers[0];
			rb.image               = raw;
			rb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			rb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			vk::DependencyInfo raw_dependency {};
			raw_dependency.imageMemoryBarrierCount = 1;
			raw_dependency.pImageMemoryBarriers    = &rb;
			command.pipelineBarrier2(raw_dependency);
			command.copyImageToBuffer(raw, vk::ImageLayout::eGeneral, c.buffer, 1, &region);
		}
		// The plain copy: DIRECT_DETILE's linear pixels in its scratch buffer (made visible to transfer reads by
		// UploadFrom's barrier), row by row into the same linear layout.
		std::vector<vk::BufferCopy> rows;
		for (const auto& c: upload.copies) {
			const uint64_t row_len = c.bufferRowLength != 0 ? c.bufferRowLength : c.imageExtent.width;
			for (uint32_t y = 0; y < c.imageExtent.height; y++) {
				vk::BufferCopy row {};
				row.srcOffset = c.bufferOffset + row_len * 4u * y;
				row.dstOffset = ((static_cast<uint64_t>(c.imageOffset.y) + y) * d.width + static_cast<uint64_t>(c.imageOffset.x)) * 4u;
				row.size      = static_cast<uint64_t>(c.imageExtent.width) * 4u;
				rows.push_back(row);
			}
		}
		command.copyBuffer(upload.buffer, b.buffer, static_cast<uint32_t>(rows.size()), rows.data());
		// The scratch buffer is reused by the next detile: this read ends before any later write to it.
		vk::BufferMemoryBarrier2 scratch {};
		scratch.srcStageMask        = vk::PipelineStageFlagBits2::eTransfer;
		scratch.srcAccessMask       = vk::AccessFlagBits2::eTransferRead;
		scratch.dstStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
		scratch.dstAccessMask       = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
		scratch.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		scratch.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		scratch.buffer              = upload.buffer;
		scratch.offset              = upload.offset;
		scratch.size                = upload.size;
		vk::DependencyInfo after_scratch {};
		after_scratch.bufferMemoryBarrierCount = 1;
		after_scratch.pBufferMemoryBarriers    = &scratch;
		command.pipelineBarrier2(after_scratch);
		vk::MemoryBarrier2 host {};
		host.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
		host.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
		host.dstStageMask  = vk::PipelineStageFlagBits2::eHost;
		host.dstAccessMask = vk::AccessFlagBits2::eHostRead;
		vk::DependencyInfo to_host {};
		to_host.memoryBarrierCount = 1;
		to_host.pMemoryBarriers    = &host;
		command.pipelineBarrier2(to_host);
		m_busy.store(true, std::memory_order_release);
		m_busy_since = m_flips;
		const uint32_t n      = ++m_started;
		auto*          busy   = &m_busy;
		const auto     device = ctx.device;
		if (n == 1) {
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: comparison 1 queued (buffer 0x%llx, modifier 0x%016llx)\n",
			             static_cast<unsigned long long>(d.source), static_cast<unsigned long long>(ModifierFor(d.control)));
		}
		scheduler.DeferOperation([device, a, b, c, d, n, bytes, busy]() {
			if (n == 1) std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: comparison 1: GPU done, comparing\n");
			std::thread([device, a, b, c, d, n, bytes, busy]() { Compare(device, a, b, c, d, n, bytes, busy); }).detach();
		});
	}

private:
	struct Entry {
		ino_t            pix_ino   = 0;
		uint64_t         pix_off   = 0;
		ino_t            meta_ino  = 0;
		uint64_t         meta_off  = 0;
		uint32_t         width     = 0;
		uint32_t         height    = 0;
		vk::Format       format    = vk::Format::eUndefined;
		uint64_t         modifier  = 0;
		vk::Image        image     = nullptr;
		vk::DeviceMemory memory[2] = {nullptr, nullptr}; // [1] null when both planes share one dma-buf
		vk::Image        raw       = nullptr;            // the pixels without DCC, on memory[0] (raw-read control)
		uint64_t         last_use  = 0;
	};
	struct Host {
		vk::Buffer       buffer   = nullptr;
		vk::DeviceMemory memory   = nullptr;
		bool             coherent = false;
	};

	void Once(int bit, const char* why) {
		if ((m_said & (1u << bit)) == 0) {
			m_said |= 1u << bit;
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_%s: not yet: %s\n", PresentDccImport() != 0 ? "IMPORT" : "COMPARE", why);
		}
	}
	void Off(const char* why, int code) {
		m_off = true;
		std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_%s: off for the session: %s (%d)\n", PresentDccImport() != 0 ? "IMPORT" : "COMPARE",
		             why, code);
	}

	static bool Listed(GraphicContext& ctx, vk::Format format, uint64_t wanted) {
		vk::DrmFormatModifierPropertiesListEXT list {};
		vk::FormatProperties2                  props {};
		props.pNext = &list;
		ctx.physical_device.getFormatProperties2(format, &props);
		std::vector<vk::DrmFormatModifierPropertiesEXT> mods(list.drmFormatModifierCount);
		list.pDrmFormatModifierProperties = mods.data();
		ctx.physical_device.getFormatProperties2(format, &props);
		const auto need = vk::FormatFeatureFlagBits::eDisjoint | vk::FormatFeatureFlagBits::eTransferSrc;
		for (const auto& m: mods) {
			if (m.drmFormatModifier == wanted) {
				return m.drmFormatModifierPlaneCount == 2 && (m.drmFormatModifierTilingFeatures & need) == need;
			}
		}
		return false;
	}

	vk::Image GetDcc(GraphicContext& ctx, CommandScheduler& scheduler, const NativeGpu::NativeDisplayDcc& d, vk::Format format) {
		const uint64_t mod = ModifierFor(d.control);
		if (mod == 0) {
			if ((m_said & (1u << 10u)) == 0) {
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC: buffer 0x%llx is drawn with a DCC layout no import modifier "
				             "describes (DCC_CONTROL 0x%08x): its plain copy is shown\n",
				             static_cast<unsigned long long>(d.source), d.control);
			}
			Once(10, "a DCC layout no modifier describes");
			return nullptr;
		}
		if (!ListedCached(ctx, format, mod)) {
			if ((m_said & (1u << 11u)) == 0) {
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC: the driver does not offer modifier 0x%016llx (format %d) for "
				             "buffer 0x%llx (DCC_CONTROL 0x%08x): its plain copy is shown\n", static_cast<unsigned long long>(mod),
				             static_cast<int>(format), static_cast<unsigned long long>(d.source), d.control);
			}
			Once(11, "the driver does not offer the modifier for this DCC layout");
			NativeGpu::ShadowDisplayNoImport(d.source, "the driver does not offer its DCC layout's modifier");
			return nullptr;
		}
		std::vector<NativeGpu::NativeDmabufPiece> px;
		std::vector<NativeGpu::NativeDmabufPiece> md;
		if (!NativeGpu::ShadowDmabufPieces(d.source, d.size, px) || px.size() != 1 || px[0].len < d.size) {
			Once(4, "the title's pixels are not one dma-buf piece");
			NativeGpu::ShadowDisplayNoImport(d.source, "its pixels are not one dma-buf piece");
			return nullptr;
		}
		if (d.dcc_size == 0 || !NativeGpu::ShadowDmabufPieces(d.dcc, d.dcc_size, md) || md.size() != 1 || md[0].len < d.dcc_size) {
			// The metadata the title draws with is learned after registration, so it was not carved then: carve it
			// now, once per address (at most kMax). GPU writes during the carve's copy go to the old blocks and are
			// lost (gemBacking.h, CarveGuestRange): the first comparisons after it may differ.
			if (d.dcc_size != 0 && std::find(m_meta_carves.begin(), m_meta_carves.end(), d.dcc) == m_meta_carves.end() &&
			    m_meta_carves.size() < kMax) {
				m_meta_carves.push_back(d.dcc);
				const uint64_t size = (d.dcc_size + 0xfffu) & ~0xfffull; // 4 KiB pages: titles pack it against the next range (Yotei)
				const bool     ok   = NativeGpu::ShadowCarveForTiledImport(d.dcc, size);
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: learned metadata 0x%llx (+0x%llx, %zu pieces) %s\n",
				             static_cast<unsigned long long>(d.dcc), static_cast<unsigned long long>(size), md.size(),
				             ok ? "carved into one buffer" : "not carved");
				if (!ok) {
					NativeGpu::ShadowDisplayNoImport(d.source, "its metadata could not be carved");
				}
			} else if (d.dcc_size == 0 || std::find(m_meta_carves.begin(), m_meta_carves.end(), d.dcc) != m_meta_carves.end() ||
			           m_meta_carves.size() >= kMax) {
				// Carved before (or no room to): still not one piece, it will not become one.
				NativeGpu::ShadowDisplayNoImport(d.source, "its metadata is not one dma-buf piece");
			}
			Once(5, "the learned metadata is not one dma-buf piece");
			return nullptr;
		}
		struct stat sp {};
		struct stat sm {};
		if (::fstat(px[0].fd, &sp) != 0 || ::fstat(md[0].fd, &sm) != 0) {
			Once(6, "fstat");
			return nullptr;
		}
		m_tick++;
		for (auto& e: m_entries) {
			if (e.pix_ino == sp.st_ino && e.pix_off == px[0].bo_offset && e.meta_ino == sm.st_ino && e.meta_off == md[0].bo_offset &&
			    e.width == d.width && e.height == d.height && e.format == format && e.modifier == mod) {
				e.last_use = m_tick;
				m_last_raw = e.raw;
				return e.image;
			}
		}
		m_last_raw = nullptr;
		Entry e {sp.st_ino, px[0].bo_offset, sm.st_ino, md[0].bo_offset, d.width, d.height, format, mod};
		if (!Import(ctx, px[0], md[0], sp.st_ino == sm.st_ino, e)) {
			NativeGpu::ShadowDisplayNoImport(d.source, "the Vulkan import failed");
			return nullptr;
		}
		if (m_entries.size() >= kMax) {
			auto lru = std::min_element(m_entries.begin(), m_entries.end(),
			                            [](const Entry& x, const Entry& y) { return x.last_use < y.last_use; });
			scheduler.DeferOperation([device = ctx.device, old = *lru]() {
				device.destroyImage(old.image);
				if (old.raw) device.destroyImage(old.raw);
				for (const auto& m: old.memory) {
					if (m) device.freeMemory(m);
				}
			});
			m_entries.erase(lru);
		}
		e.last_use = m_tick;
		m_last_raw = e.raw;
		m_entries.push_back(e);
		std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: imported buffer 0x%llx with DCC 0x%llx (registered 0x%llx; T# "
		             "dwords 6/7 0x%08x 0x%08x; modifier 0x%016llx), %ux%u format %d: pixels at dma-buf offset 0x%llx of 0x%llx, "
		             "metadata at 0x%llx of 0x%llx%s, %zu cached\n", static_cast<unsigned long long>(d.source),
		             static_cast<unsigned long long>(d.dcc), static_cast<unsigned long long>(d.registered_dcc), d.dcc6, d.dcc7,
		             static_cast<unsigned long long>(mod), d.width, d.height, static_cast<int>(format),
		             static_cast<unsigned long long>(px[0].bo_offset), static_cast<unsigned long long>(px[0].bo_size),
		             static_cast<unsigned long long>(md[0].bo_offset), static_cast<unsigned long long>(md[0].bo_size),
		             sp.st_ino == sm.st_ino ? " (same dma-buf)" : "", m_entries.size());
		return e.image;
	}

	vk::DeviceMemory ImportFd(GraphicContext& ctx, const NativeGpu::NativeDmabufPiece& piece, uint32_t type_bits) {
		const auto properties = ctx.device.getMemoryFdPropertiesKHR(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, piece.fd);
		const uint32_t types  = properties.result == vk::Result::eSuccess ? properties.value.memoryTypeBits & type_bits : 0u;
		if (types == 0) return nullptr;
		const int fd = ::dup(piece.fd); // the import takes ownership
		if (fd < 0) return nullptr;
		vk::ImportMemoryFdInfoKHR import {};
		import.handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
		import.fd         = fd;
		vk::MemoryAllocateInfo allocate {};
		allocate.pNext           = &import; // no dedicated allocation: DISJOINT images may not have one
		allocate.allocationSize  = piece.bo_size;
		allocate.memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(types));
		const auto allocated     = ctx.device.allocateMemory(allocate);
		if (allocated.result != vk::Result::eSuccess) {
			::close(fd);
			return nullptr;
		}
		return allocated.value;
	}

	bool Import(GraphicContext& ctx, const NativeGpu::NativeDmabufPiece& px, const NativeGpu::NativeDmabufPiece& md, bool same, Entry& e) {
		const auto& device = ctx.device;
		if ((px.bo_offset & 4095u) != 0 || (md.bo_offset & 4095u) != 0) {
			Once(7, "a plane offset is not 4 KiB aligned");
			return false;
		}
		std::array<vk::SubresourceLayout, 2> planes {};
		planes[0].offset   = px.bo_offset;
		planes[0].rowPitch = static_cast<uint64_t>((e.width + 127u) & ~127u) * 4u;
		planes[1].offset   = md.bo_offset;
		planes[1].rowPitch = planes[0].rowPitch;
		vk::ImageDrmFormatModifierExplicitCreateInfoEXT modifier {};
		modifier.drmFormatModifier           = e.modifier;
		modifier.drmFormatModifierPlaneCount = 2;
		modifier.pPlaneLayouts               = planes.data();
		vk::ExternalMemoryImageCreateInfo external {};
		external.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
		external.pNext       = &modifier;
		vk::ImageCreateInfo ci {};
		ci.pNext         = &external;
		ci.flags         = vk::ImageCreateFlagBits::eDisjoint;
		ci.imageType     = vk::ImageType::e2D;
		ci.format        = e.format;
		ci.extent        = vk::Extent3D {e.width, e.height, 1};
		ci.mipLevels     = 1;
		ci.arrayLayers   = 1;
		ci.samples       = vk::SampleCountFlagBits::e1;
		ci.tiling        = vk::ImageTiling::eDrmFormatModifierEXT;
		ci.usage         = vk::ImageUsageFlagBits::eTransferSrc;
		// Not shared between the queues: each copy takes it over from the title (CopyFromDcc), and of a shared image RADV does not see that it comes from outside: it would never
		// undo a compression that the texture unit cannot read.
		ci.sharingMode   = vk::SharingMode::eExclusive;
		ci.initialLayout = vk::ImageLayout::eUndefined;
		const auto created = device.createImage(ci);
		if (created.result != vk::Result::eSuccess) {
			Off("vkCreateImage with the DCC modifier", static_cast<int>(created.result));
			return false;
		}
		const vk::Image image = created.value;
		auto requirement = [&](vk::ImageAspectFlagBits aspect) {
			vk::ImagePlaneMemoryRequirementsInfo plane {};
			plane.planeAspect = aspect;
			vk::ImageMemoryRequirementsInfo2 info {};
			info.pNext = &plane;
			info.image = image;
			return device.getImageMemoryRequirements2(info).memoryRequirements;
		};
		const auto r0 = requirement(vk::ImageAspectFlagBits::eMemoryPlane0EXT);
		const auto r1 = requirement(vk::ImageAspectFlagBits::eMemoryPlane1EXT);
		if (r0.size > px.bo_size || r1.size > md.bo_size) {
			device.destroyImage(image);
			Once(8, "a plane does not fit its dma-buf");
			return false;
		}
		const vk::DeviceMemory m0 = ImportFd(ctx, px, same ? r0.memoryTypeBits & r1.memoryTypeBits : r0.memoryTypeBits);
		const vk::DeviceMemory m1 = same || !m0 ? nullptr : ImportFd(ctx, md, r1.memoryTypeBits);
		if (!m0 || (!same && !m1)) {
			if (m0) device.freeMemory(m0);
			device.destroyImage(image);
			Off("dma-buf import", 0);
			return false;
		}
		std::array<vk::BindImagePlaneMemoryInfo, 2> plane_binds {};
		plane_binds[0].planeAspect = vk::ImageAspectFlagBits::eMemoryPlane0EXT;
		plane_binds[1].planeAspect = vk::ImageAspectFlagBits::eMemoryPlane1EXT;
		std::array<vk::BindImageMemoryInfo, 2> binds {};
		for (size_t i = 0; i < 2; i++) {
			binds[i].pNext        = &plane_binds[i];
			binds[i].image        = image;
			binds[i].memory       = i == 0 || same ? m0 : m1;
			binds[i].memoryOffset = 0; // the plane layouts carry the offsets
		}
		const auto bound = device.bindImageMemory2(static_cast<uint32_t>(binds.size()), binds.data());
		if (bound != vk::Result::eSuccess) {
			device.freeMemory(m0);
			if (m1) device.freeMemory(m1);
			device.destroyImage(image);
			Off("vkBindImageMemory2 of the two planes", static_cast<int>(bound));
			return false;
		}
		e.image     = image;
		e.memory[0] = m0;
		e.memory[1] = m1;
		e.raw       = PresentDccCompareEvery() != 0 ? ImportRaw(ctx, px, m0, e) : nullptr;
		return true;
	}

	// The raw-read control: the pixel plane alone as an image with the plain render-target modifier (no DCC), bound to
	// the pixel dma-buf's memory. Null when that fails (logged once): the comparison then runs without the control.
	vk::Image ImportRaw(GraphicContext& ctx, const NativeGpu::NativeDmabufPiece& px, vk::DeviceMemory memory, const Entry& e) {
		const auto&           device = ctx.device;
		vk::SubresourceLayout plane {};
		plane.offset   = px.bo_offset;
		plane.rowPitch = static_cast<uint64_t>((e.width + 127u) & ~127u) * 4u;
		vk::ImageDrmFormatModifierExplicitCreateInfoEXT modifier {};
		modifier.drmFormatModifier           = 0x0200000000801b02ull;
		modifier.drmFormatModifierPlaneCount = 1;
		modifier.pPlaneLayouts               = &plane;
		vk::ExternalMemoryImageCreateInfo external {};
		external.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
		external.pNext       = &modifier;
		vk::ImageCreateInfo ci {};
		ci.pNext         = &external;
		ci.imageType     = vk::ImageType::e2D;
		ci.format        = e.format;
		ci.extent        = vk::Extent3D {e.width, e.height, 1};
		ci.mipLevels     = 1;
		ci.arrayLayers   = 1;
		ci.samples       = vk::SampleCountFlagBits::e1;
		ci.tiling        = vk::ImageTiling::eDrmFormatModifierEXT;
		ci.usage         = vk::ImageUsageFlagBits::eTransferSrc;
		ci.sharingMode   = vk::SharingMode::eExclusive;
		ci.initialLayout = vk::ImageLayout::eUndefined;
		const auto created = device.createImage(ci);
		if (created.result != vk::Result::eSuccess) {
			Once(9, "raw-read control: vkCreateImage with the plain modifier failed");
			return nullptr;
		}
		const auto requirements = device.getImageMemoryRequirements(created.value);
		if (requirements.size > px.bo_size || device.bindImageMemory(created.value, memory, 0) != vk::Result::eSuccess) {
			device.destroyImage(created.value);
			Once(10, "raw-read control: the plain image does not fit or bind");
			return nullptr;
		}
		return created.value;
	}

	static bool MakeHost(GraphicContext& ctx, uint64_t bytes, Host& h) {
		vk::BufferCreateInfo bi {};
		bi.size        = bytes;
		bi.usage       = vk::BufferUsageFlagBits::eTransferDst;
		bi.sharingMode = vk::SharingMode::eExclusive;
		const auto created = ctx.device.createBuffer(bi);
		if (created.result != vk::Result::eSuccess) return false;
		h.buffer           = created.value;
		const auto req     = ctx.device.getBufferMemoryRequirements(h.buffer);
		const auto& mp     = ctx.physical_device_memory_properties;
		uint32_t   type    = UINT32_MAX;
		const vk::MemoryPropertyFlags want[2] = {vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCached,
		                                         vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent};
		for (int pass = 0; pass < 2 && type == UINT32_MAX; pass++) {
			for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
				if ((req.memoryTypeBits & (1u << i)) != 0 && (mp.memoryTypes[i].propertyFlags & want[pass]) == want[pass]) {
					type = i;
					break;
				}
			}
		}
		if (type == UINT32_MAX) return false;
		vk::MemoryAllocateInfo allocate {};
		allocate.allocationSize  = req.size;
		allocate.memoryTypeIndex = type;
		const auto allocated     = ctx.device.allocateMemory(allocate);
		if (allocated.result != vk::Result::eSuccess) return false;
		h.memory   = allocated.value;
		h.coherent = (mp.memoryTypes[type].propertyFlags & vk::MemoryPropertyFlagBits::eHostCoherent) ? true : false;
		return ctx.device.bindBufferMemory(h.buffer, h.memory, 0) == vk::Result::eSuccess;
	}

	static void FreeHost(vk::Device device, const Host& h) {
		if (h.buffer) device.destroyBuffer(h.buffer);
		if (h.memory) device.freeMemory(h.memory);
	}

	static void Compare(vk::Device device, Host a, Host b, Host c, NativeGpu::NativeDisplayDcc d, uint32_t n, uint64_t bytes,
	                    std::atomic<bool>* busy) {
		const auto ma = device.mapMemory(a.memory, 0, VK_WHOLE_SIZE);
		const auto mb = device.mapMemory(b.memory, 0, VK_WHOLE_SIZE);
		void*      mc = nullptr;
		if (c.memory) {
			const auto m = device.mapMemory(c.memory, 0, VK_WHOLE_SIZE);
			mc           = m.result == vk::Result::eSuccess ? m.value : nullptr;
		}
		if (ma.result == vk::Result::eSuccess && mb.result == vk::Result::eSuccess) {
			for (const Host* h: {&a, &b, &c}) {
				if (h->memory && !h->coherent) {
					vk::MappedMemoryRange range {};
					range.memory = h->memory;
					range.size   = VK_WHOLE_SIZE;
					(void)device.invalidateMappedMemoryRanges(1, &range);
				}
			}
			const auto*    pa    = static_cast<const uint32_t*>(ma.value);
			const auto*    pb    = static_cast<const uint32_t*>(mb.value);
			const auto*    pc    = static_cast<const uint32_t*>(mc);
			uint64_t       raw_diff = 0;
			const uint64_t count = bytes / 4u;
			uint64_t       diff = 0, zero_a = 0, zero_b = 0, first = UINT64_MAX;
			uint64_t       hash_a = 1469598103934665603ull, hash_b = 1469598103934665603ull;
			uint32_t       bits = 0;
			for (uint64_t i = 0; i < count; i++) {
				const uint32_t x = pa[i];
				const uint32_t y = pb[i];
				hash_a           = (hash_a ^ x) * 1099511628211ull;
				hash_b           = (hash_b ^ y) * 1099511628211ull;
				zero_a += x == 0 ? 1u : 0u;
				zero_b += y == 0 ? 1u : 0u;
				if (pc != nullptr && pc[i] != y) raw_diff++;
				if (x != y) {
					if (first == UINT64_MAX) first = i;
					diff++;
					bits |= x ^ y;
				}
			}
			char where[160] = "";
			if (first != UINT64_MAX) {
				std::snprintf(where, sizeof(where), " (first at %llu,%llu: import 0x%08x, plain 0x%08x; differing bits 0x%08x)",
				              static_cast<unsigned long long>(first % d.width), static_cast<unsigned long long>(first / d.width),
				              pa[first], pb[first], bits);
			}
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: comparison %u: buffer 0x%llx, DCC 0x%llx (T# dwords 6/7 0x%08x "
			             "0x%08x), %ux%u: %llu of %llu pixels differ%s; hash import %016llx plain %016llx; zero pixels import "
			             "%llu plain %llu\n", n, static_cast<unsigned long long>(d.source), static_cast<unsigned long long>(d.dcc),
			             d.dcc6, d.dcc7, d.width, d.height, static_cast<unsigned long long>(diff),
			             static_cast<unsigned long long>(count), where, static_cast<unsigned long long>(hash_a),
			             static_cast<unsigned long long>(hash_b), static_cast<unsigned long long>(zero_a),
			             static_cast<unsigned long long>(zero_b));
			if (pc != nullptr) {
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: comparison %u raw-read control: the same pixels read "
				             "without DCC differ from the plain copy in %llu of %llu pixels\n", n,
				             static_cast<unsigned long long>(raw_diff), static_cast<unsigned long long>(count));
			}
		} else {
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_COMPARE: comparison %u: map failed\n", n);
		}
		if (ma.result == vk::Result::eSuccess) device.unmapMemory(a.memory);
		if (mb.result == vk::Result::eSuccess) device.unmapMemory(b.memory);
		if (mc != nullptr) device.unmapMemory(c.memory);
		FreeHost(device, a);
		FreeHost(device, b);
		FreeHost(device, c);
		busy->store(false, std::memory_order_release);
	}

	// Listed() per (format, modifier), asked once each; bounded (a title shows a few formats).
	static constexpr size_t kMaxListed = 16;
	struct ListedEntry {
		vk::Format format   = vk::Format::eUndefined;
		uint64_t   modifier = 0;
		bool       offered  = false;
	};
	bool ListedCached(GraphicContext& ctx, vk::Format format, uint64_t wanted) {
		for (const auto& l: m_listed) {
			if (l.format == format && l.modifier == wanted) return l.offered;
		}
		const bool offered = Listed(ctx, format, wanted);
		if (m_listed.size() < kMaxListed) m_listed.push_back({format, wanted, offered});
		return offered;
	}
	std::vector<ListedEntry> m_listed;

	std::mutex         m_mutex;
	std::vector<Entry> m_entries;
	uint64_t           m_tick    = 0;
	std::vector<uint64_t> m_meta_carves;
	vk::Image             m_last_raw = nullptr; // GetDcc's entry's raw-read image
	uint64_t           m_flips   = 0;
	uint32_t           m_started = 0;
	uint64_t           m_busy_since = 0;
	uint32_t           m_said    = 0;
	bool               m_checked = false;
	bool               m_off     = false;
	std::atomic<bool>  m_busy {false};
};

static DccCompare& GetDccCompare() {
	static DccCompare c;
	return c;
}

Presenter::Presenter(WindowContext& window): m_impl(std::make_unique<Impl>(window)) {
	if (Fkat::On()) {
		std::fprintf(stderr, "presenter: KYTY_FKAT's marks are %s\n", m_impl->mark_pass != nullptr ? "put in by a compute pass (KYTY_FKAT_PASS=1)" : "drawn (KYTY_FKAT_PASS is off)");
	}
	m_impl->TellAtTheEnd();
	StartPerformanceOverlay();
}

static void FreeFrame(GraphicContext& graphics, Presenter::Frame& frame) {
	graphics.device.destroyImageView(frame.view, nullptr);
	frame.view = nullptr;
	graphics.DeleteImage(frame.image);
}

Presenter::~Presenter() {
	m_impl->Gone();
	if (m_impl->display_convert != nullptr) {
		m_impl->renderer.GetCommandScheduler().Finish();
		FreeFrame(m_impl->window.graphic_ctx, *m_impl->display_convert);
	}
}

Presenter::Frame& Presenter::PrepareFrame(CommandBuffer& buffer, const ImageInfo& info,
                                          uint64_t video_out_format, HeadsetPicture picture) {
	const bool headset = picture != HeadsetPicture::None;
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(buffer.IsInvalid());
	auto frame_format = info.pixel_format;
	switch (frame_format) {
		case vk::Format::eR8G8B8A8Srgb: frame_format = vk::Format::eR8G8B8A8Unorm; break;
		case vk::Format::eB8G8R8A8Srgb: frame_format = vk::Format::eB8G8R8A8Unorm; break;
		case vk::Format::eA2R10G10B10UnormPack32:
			// FSR's Vulkan backend accepts A2B10G10R10. Convert the displayed channels on the GPU rather than
			// reinterpreting the bits (which swaps red/blue), so Astro can use the same interpolation path.
			if (FrameGen::Enabled() && !headset) frame_format = vk::Format::eA2B10G10R10UnormPack32;
			break;
		default: break;
	}
	auto* frame = m_impl->frames.Acquire({info.extent.width, info.extent.height}, frame_format);
	frame->source_flags = VideoOutSourceFlags(video_out_format);
	frame->blank        = false;
	frame->fg_boundary  = 0;
	Common::LockGuard render_lock(m_impl->renderer.GetMutex());
	// KYTY_PRESENT_DIRECT_DETILE: the display buffer straight into the frame, when the frame keeps the buffer's bits
	// (the sRGB views map to UNORM of the same layout; the frame generation's A2R10G10B10 swap needs the blit).
	const bool same_bits = frame_format == info.pixel_format || info.pixel_format == vk::Format::eR8G8B8A8Srgb ||
	                       info.pixel_format == vk::Format::eB8G8R8A8Srgb;
	auto& maker = m_impl->renderer.GetCommandScheduler();
	const bool with_draws = m_impl->copy_route.OnGraphics(m_impl->present_scheduler.Detours());
	// The title's compression, asked once: the queue of the copy and the import below go by the same answer.
	const bool by_import = !headset && same_bits && PresentDccImport() != 0 && NativeGpu::ShadowShowsNativeFrames();
	NativeGpu::NativeDisplayDcc title_dcc;
	const bool has_dcc = (by_import || PresentDccCompareEvery() != 0) && NativeGpu::ShadowDisplayDccOf(info.data.address, &title_dcc);
	if (auto why = CopyNeedsGraphics({.headset = headset, .other_bits = !same_bits, .marks = m_impl->DrawsMarks(frame_format), .marks_format = m_impl->mark_pass != nullptr, .follows = with_draws}, has_dcc ? &title_dcc : nullptr);
	    maker.OwnQueue()) {
		if (why != WhyCopyDrawn::Not) maker.NeedGraphics();
		else if (maker.RecordingFamily() == m_impl->window.graphic_ctx.queue_family) why = WhyCopyDrawn::Shares;
		if (m_impl->copy_ways.Count(why)) std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: a copy of the game's display buffer goes over the graphics queue: %s\n", Name(why));
	}
	frame->made_on_graphics = maker.RecordingFamily() == m_impl->window.graphic_ctx.queue_family;
	// Then no picture waits for the title's frame, and it need not be cut. Not measured: a copy that is itself on the graphics queue, for a buffer of another format (10 bits
	// with frame generation) or one that has to be decompressed. With frame generation it is queued at the flip's interrupt, and the title's next frame may be there before it.
	NativeGpu::ShadowPresentsApart(m_impl->present_scheduler.OwnQueue() && !with_draws);
	const Frame::Filling filling {*frame, maker};
	if (same_bits && m_impl->display_convert != nullptr) { // frame generation is off again
		m_impl->renderer.GetCommandScheduler().DeferOperation(
		    [&graphics = m_impl->window.graphic_ctx, old = std::move(m_impl->display_convert)]() mutable { FreeFrame(graphics, *old); });
	}
	// KYTY_PRESENT_DCC_IMPORT: the title's DCC display buffer through RADV's DCC import, one copy into the frame (=1);
	// =2 imports only (control).
	if (by_import) {
		const auto copy_format = info.pixel_format == vk::Format::eR8G8B8A8Srgb   ? vk::Format::eR8G8B8A8Unorm
		                         : info.pixel_format == vk::Format::eB8G8R8A8Srgb ? vk::Format::eB8G8R8A8Unorm
		                                                                           : info.pixel_format;
		NativeGpu::NativeDisplayDcc d;
		const auto source = GetDccCompare().ForPresent(m_impl->window.graphic_ctx, m_impl->renderer.GetCommandScheduler(), info,
		                                               copy_format, has_dcc ? &title_dcc : nullptr, &d);
		if (source && PresentDccImport() == 1) {
			uint32_t ts = PresentGpuTimes::kNone;
			if (PresentGpuTimes::On()) {
				ts = PresentGpuTimes::Get().Begin(m_impl->window.graphic_ctx, buffer.Handle(), 0);
			}
			frame->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, frame_format);
			m_impl->display.Idle();
			frame->CopyFromDcc(buffer, source, {info.extent.width, info.extent.height}, m_impl->renderer.GetCommandScheduler().RecordingFamily());
			PresentGpuTimes::Get().Mark(buffer.Handle(), ts, 1); // the one copy is reported as the "detile" part
			PresentGpuTimes::Get().Mark(buffer.Handle(), ts, 2);
			if (NativeGpu::ShadowDisplayImported(info.data.address, d.dcc, true)) {
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_IMPORT: buffer 0x%llx (DCC 0x%llx) shown through its DCC import; "
				             "its copy pass is left out from the next frames\n",
				             static_cast<unsigned long long>(d.source), static_cast<unsigned long long>(d.dcc));
			}
			// =3: the presenter's imports of a plain copy given back would keep its memory.
			std::vector<uint64_t> released;
			NativeGpu::ShadowTakeReleasedDmabufs(released);
			if (!released.empty()) {
				const uint64_t dropped = m_impl->display.Forget(released);
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_IMPORT=3: %zu exported buffer(s) of a plain copy given back; %llu MiB of "
				             "imports (and the mirror) dropped\n", released.size(), static_cast<unsigned long long>(dropped >> 20u));
			}
			return *frame;
		}
		if (PresentDccImport() == 1 && d.source != 0 && NativeGpu::ShadowDisplayImported(info.data.address, 0, false)) {
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DCC_IMPORT: buffer 0x%llx (DCC 0x%llx): import failed after its copy pass "
			             "was left out; the pass comes back (this frame may show a stale plain copy)\n",
			             static_cast<unsigned long long>(d.source), static_cast<unsigned long long>(d.dcc));
		}
	}
	// KYTY_PRESENT_TILED_IMPORT: the display buffer imported as a tiled image, one copy into the frame.
	if (!headset && same_bits && PresentTiledImport() && NativeGpu::ShadowShowsNativeFrames()) {
		bool       fresh  = false;
		const auto source = GetTiledImports().Get(m_impl->window.graphic_ctx, m_impl->renderer.GetCommandScheduler(), info,
		                                          frame_format, &fresh);
		if (source) {
			uint32_t ts = PresentGpuTimes::kNone;
			if (PresentGpuTimes::On()) {
				ts = PresentGpuTimes::Get().Begin(m_impl->window.graphic_ctx, buffer.Handle(), 0);
			}
			frame->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, frame_format);
			m_impl->display.Idle();
			frame->CopyFromTiled(buffer, source, {info.extent.width, info.extent.height}, fresh);
			PresentGpuTimes::Get().Mark(buffer.Handle(), ts, 1); // the one copy is reported as the "detile" part
			PresentGpuTimes::Get().Mark(buffer.Handle(), ts, 2);
			static std::atomic<bool> told {false};
			if (!told.exchange(true)) {
				std::fprintf(stderr, "presenter: KYTY_PRESENT_TILED_IMPORT: %ux%u display buffer (format %d) copied straight "
				             "from its tiled import\n", info.extent.width, info.extent.height, static_cast<int>(info.pixel_format));
			}
			return *frame;
		}
	}
	// The display buffer straight from guest memory (DisplaySource), also before the native path has started (a logo or film
	// the CPU drew) and after it has ended.
	{
		DisplayUpload            upload;
		static std::atomic<bool> told_on {false};
		uint32_t ts = PresentGpuTimes::kNone;
		if (PresentGpuTimes::On()) {
			ts = PresentGpuTimes::Get().Begin(m_impl->window.graphic_ctx, buffer.Handle(), 0);
		}
		if (m_impl->display.Detile(info, &upload)) {
			PresentGpuTimes::Get().Mark(buffer.Handle(), ts, 1);
			frame->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, frame_format);
			if (same_bits) {
				frame->UploadFrom(buffer, upload);
			} else {
				auto& same = m_impl->display_convert;
				if (same != nullptr && (same->image.extent.width != info.extent.width || same->image.extent.height != info.extent.height ||
				                        same->image.format != info.pixel_format ||
				                        (FrameGen::Enabled() && !(same->image.usage & vk::ImageUsageFlagBits::eStorage)))) {
					// A change of mode: an earlier flip's copy may still read the old image.
					m_impl->renderer.GetCommandScheduler().DeferOperation(
					    [&graphics = m_impl->window.graphic_ctx, old = std::move(same)]() mutable { FreeFrame(graphics, *old); });
				}
				if (same == nullptr) {
					same = std::make_unique<Frame>();
				}
				same->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, info.pixel_format);
				same->UploadFrom(buffer, upload);
				frame->ConvertFrom(buffer, *same);
			}
			PresentGpuTimes::Get().Mark(buffer.Handle(), ts, 2);
			// KYTY_PRESENT_DCC_COMPARE (test): the title's DCC buffer through RADV's DCC import against this plain copy.
			if (PresentDccCompareEvery() != 0) {
				const auto copy_format = info.pixel_format == vk::Format::eR8G8B8A8Srgb   ? vk::Format::eR8G8B8A8Unorm
				                         : info.pixel_format == vk::Format::eB8G8R8A8Srgb ? vk::Format::eB8G8R8A8Unorm
				                                                                           : info.pixel_format;
				GetDccCompare().Maybe(m_impl->window.graphic_ctx, m_impl->renderer.GetCommandScheduler(), buffer, info,
				                      copy_format, upload);
			}
			if (!told_on.exchange(true)) {
				std::fprintf(stderr, "presenter: %ux%u display buffer (format %d, tile mode %d) "
				             "detiled straight into the frame%s, %zu copies\n", info.extent.width, info.extent.height,
				             static_cast<int>(info.pixel_format), static_cast<int>(info.tile_mode), same_bits ? "" : " (converted)",
				             upload.copies.size());
			}
			if (headset) {
				// The frame holds the raw display-encoded pixels the headset needs.
				frame->Transit(buffer.Handle(), vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
				Vr::ShowInHeadset(buffer, frame, picture == HeadsetPicture::Flat);
			}
			return *frame;
		}
	}
	static std::atomic<uint32_t> told_off {0};
	if (told_off.fetch_add(1, std::memory_order_relaxed) < 8) {
		std::fprintf(stderr, "presenter: a %ux%u display buffer (format %d, tile mode %d) cannot be read (compressed, layered or not mapped): "
		             "its flip is black\n", info.extent.width, info.extent.height, static_cast<int>(info.pixel_format),
		             static_cast<int>(info.tile_mode));
	}
	frame->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, frame_format);
	vk::ClearColorValue black {};
	black.float32[3] = 1.0f;
	frame->Clear(buffer, black);
	if (headset) {
		Vr::ShowInHeadset(buffer, nullptr, false);
	}
	return *frame;
}

Presenter::Frame& Presenter::PrepareBlankFrame(uint32_t width, uint32_t height, bool opaque,
                                               CommandBuffer* producer) {
	KYTY_PROFILER_FUNCTION();
	auto              format = m_impl->frames.GetFormat();
	auto*             frame  = m_impl->frames.Acquire({width, height}, format);
	frame->source_flags = 0;
	frame->blank        = true;
	frame->fg_boundary  = 0;
	if (producer != nullptr) {
		auto& maker             = m_impl->renderer.GetCommandScheduler();
		frame->made_tick        = maker.CurrentTick();
		frame->made_on_graphics = maker.RecordingFamily() == m_impl->window.graphic_ctx.queue_family;
	}
	frame->Configure(m_impl->window.graphic_ctx, {width, height}, format);
	vk::ClearColorValue clear {};
	clear.float32[3] = opaque ? 1.0f : 0.0f;
	if (producer != nullptr) {
		EXIT_IF(producer->IsInvalid());
		frame->Clear(*producer, clear);
	} else {
		Common::LockGuard lock(m_impl->present_mutex);
		auto& command = m_impl->present_scheduler.BeginCommand();
		frame->WhenMade(m_impl->present_scheduler); // (thrown away unshown, its last copy can still be under way)
		frame->Clear(command, clear);
		frame->present_tick = m_impl->present_scheduler.Submit();
	}
	return *frame;
}

bool Presenter::PresentLastFrame() {
	Common::LockGuard lock(m_impl->present_mutex);
	// Overlay refreshes only present what is on screen. Flushing here would break dynamic frame
	// generation's pair chain on nearly every vblank. The upstream window loop no longer exposes
	// a guest-paused state, so there is no pause-specific flush in this path.
	if (m_impl->framegen.ShowPending()) {
		return true;
	}
	if (m_impl->layers[0].frame == nullptr && m_impl->layers[1].frame == nullptr) {
		return false;
	}
	m_impl->Present();
	return true;
}

bool Presenter::IsHdrSupported() const noexcept {
	return m_impl->swapchain.IsHdrSupported();
}

bool Presenter::NeedsSystemOverlayRefresh() const noexcept {
	const auto visual = GetSystemOverlayVisualState();
	// (a title that shows pictures brings the newest panel with the next one; one that loads does not)
	const bool behind = m_impl->overlay_behind.load(std::memory_order_acquire) && Picture::MonoSec() - m_impl->new_frame_time.load(std::memory_order_acquire) > 0.1;
	return visual.active || behind ||
	       visual.revision != m_impl->presented_overlay_revision.load(std::memory_order_acquire);
}

RenderContext& Presenter::Renderer() const noexcept {
	return m_impl->renderer;
}

void Presenter::Present(Frame& frame) {
	const Layer layer {&frame, 0, false};
	Present(std::span(&layer, 1));
}

void Presenter::Present(std::span<const Layer> layers) {
	Common::LockGuard lock(m_impl->present_mutex);
	m_impl->ChooseDetourWaits();
	if (m_impl->framegen.Flip(layers)) {
		return;
	}
	for (const auto& layer: layers) {
		EXIT_IF(layer.bus < 0 || layer.bus >= static_cast<int>(m_impl->layers.size()));
		auto& previous = m_impl->layers[layer.bus];
		if (previous.frame != nullptr) {
			m_impl->frames.Release(previous.frame);
		}
		previous = layer;
	}
	m_impl->Present();
	m_impl->framegen.ShownAsItIs();
}

void Presenter::SetFrameGuides(Frame& frame, uint64_t boundary) {
	frame.fg_boundary = boundary;
}

void Presenter::ClearLayer(int bus) {
	if (static_cast<size_t>(bus) >= m_impl->layers.size()) {
		return;
	}
	Common::LockGuard lock(m_impl->present_mutex);
	if (bus == 0) {
		m_impl->framegen.Leave(nullptr);
	}
	auto& layer = m_impl->layers[bus];
	if (layer.frame != nullptr) {
		m_impl->frames.Release(layer.frame);
		layer = {};
	}
}

void Presenter::Impl::Present() {
	KYTY_PROFILER_FUNCTION();
	using Common::DebugCounters::Counter;
	using Common::DebugCounters::ScopedTimer;
	ScopedTimer present_time(Counter::PresentNs);

	GameMenuIdleTick(); // (KYTY_FALLBACK_TICK: before the overlay state, which a notice it opens changes)
	const auto overlay_visual = GetSystemOverlayVisualState();
	direct_streak.store(0, std::memory_order_relaxed);
	// Keep black/blank flips in the current color space; only real main-bus frames switch it.
	const auto* main_frame = layers[0].frame;
	const bool hdr_changed = main_frame != nullptr && !main_frame->blank &&
	                         swapchain.SetHdr(main_frame->IsHdr());
	if (!swapchain.Exists()) {
		// Released while direct flips ran; this present (menu, toast, fallback flip) needs it again.
		swapchain.Create();
		frames.SetFormat(swapchain.Format());
		NoteSwapchain();
		std::fprintf(stderr, "direct present: Vulkan swapchain created again\n");
	} else if (hdr_changed || swapchain.NeedsResize()) {
		// Some window systems keep presenting an old swapchain after a resize.
		RecoverSwapchain(Swapchain::Status::Recreate);
	}
	const bool overlay_wanted = overlay_visual.active || PerformanceOverlayEnabled();
	for (uint32_t attempt = 0; attempt < 2; attempt++) {
		if (swapchain.ImageCount() == 0) {
			return;
		}
		// Flips are shown in order: a frame still waiting for its image when it is shown takes with it those
		// queued before it, and whatever was drawn ahead then belongs to flips that are never shown.
		if (const auto mine = std::find_if(wanted.begin(), wanted.end(),
		                                   [&](const Wanted& w) { return SameFrame(layers[0].frame, w.frame, w.serial); });
		    mine != wanted.end()) {
			wanted.erase(wanted.begin(), mine + 1);
			for (auto& a: ahead) {
				a.main = nullptr;
			}
		}
		// An image drawn ahead for exactly these layers goes to the display as it is. Otherwise the layers are
		// drawn now: into the image drawn ahead for this frame (the overlay changed since), into one whose flip
		// is gone, into a new one if there is one to have at once, else into the image of the latest frame drawn
		// ahead, which waits for another. With nothing drawn ahead the new image is waited for.
		auto       held  = std::find_if(ahead.begin(), ahead.end(),
		                                [&](const Ahead& a) { return Shows(a, overlay_wanted, overlay_visual); });
		const bool drawn = held != ahead.end();
		bool       taken = false; // acquired below
		if (drawn) {
			// What was drawn ahead before this one is never shown.
			for (auto it = ahead.begin(); it != held; ++it) {
				it->main = nullptr;
			}
		} else {
			held = std::find_if(ahead.begin(), ahead.end(), [&](const Ahead& a) {
				return a.main != nullptr && SameFrame(layers[0].frame, a.main, a.main_serial);
			});
			if (held == ahead.end()) {
				held = std::find_if(ahead.begin(), ahead.end(), Stale);
			}
			if (held == ahead.end() && !ahead.empty()) {
				const auto status = [&] {
					ScopedTimer acquire_time(Counter::PresentAcquireNs);
					return swapchain.AcquireNextImage(present_scheduler, false);
				}();
				if (status == Swapchain::Status::Success) {
					taken = true;
				} else if (status == Swapchain::Status::NotReady) {
					held = ahead.end() - 1;
					wanted.push_front({held->main, held->main_serial});
				} else {
					RecoverSwapchain(status);
					continue;
				}
			}
		}
		const bool again = held != ahead.end();
		if (again) {
			swapchain.Select(held->slot);
			ahead.erase(held);
		} else if (!taken) {
			const auto status = [&] {
				ScopedTimer acquire_time(Counter::PresentAcquireNs);
				return swapchain.AcquireNextImage(present_scheduler);
			}();
			if (status != Swapchain::Status::Success) {
				RecoverSwapchain(status);
				continue;
			}
		}
		if (!drawn) {
			const auto tick = Draw(layers[0].frame, overlay_wanted, again);
			for (const auto& layer: layers) {
				if (layer.frame != nullptr) {
					layer.frame->present_tick = tick;
				}
			}
		}
		const auto status = swapchain.Present();
		if (status != Swapchain::Status::Success) {
			RecoverSwapchain(status);
			continue;
		}
		const double handed_at = Picture::MonoSec();
		NotePresented(layers[0].frame);
		if (layers[0].frame != nullptr) {
			if (layers[0].frame->mark.Is()) Picture::Control::ThePaceLog().Words('V', "%" PRIu64, layers[0].frame->serial);
			if (!drawn) StreamBehind(layers[0].frame);
			Link::Shown(layers[0].frame->serial, handed_at);
		}

		const double presented_at = Picture::MonoSec();
		const bool   is_new       = layers[0].frame != nullptr && std::exchange(new_frame_serial, layers[0].frame->serial) != layers[0].frame->serial;
		if (is_new) {
			new_frame_time.store(presented_at, std::memory_order_release);
			if (!layers[0].frame->blank) SdrScreen::TitleShown(presented_at, swapchain.HdrActive()); // (as it is shown: a title in HDR may have to do with SDR)
		}
		presented_overlay_revision.store(overlay_visual.revision, std::memory_order_release);
		window.loop.presented_frames.fetch_add(1, std::memory_order_relaxed);
		// (a blank frame stands for a display that the title has given nothing yet)
		using OverlayRules::PictureKind;
		PerformanceOverlayRecordPresent(presented_at, is_new && !layers[0].frame->blank ? std::optional(layers[0].frame->generated ? PictureKind::Generated : PictureKind::Real) : std::nullopt,
		                                layers[0].frame != nullptr && layers[0].frame->IsHdr());
		DrawWanted();
		return;
	}
	LOGF("Vulkan presentation retry exhausted; dropping frame\n");
	Common::DebugCounters::Add(Common::DebugCounters::Counter::DroppedPresents);
}

// A buffer the GPU copies into and the CPU reads (diagnostics, a title's screenshot). coherent: no invalidation before a read.
struct HostBuffer {
	vk::Buffer       buffer   = nullptr;
	vk::DeviceMemory memory   = nullptr;
	uint64_t         bytes    = 0;
	bool             coherent = false;
};
static bool MakeHostBuffer(GraphicContext& ctx, uint64_t bytes, HostBuffer& s) {
	vk::BufferCreateInfo bi {};
	bi.size            = bytes;
	bi.usage           = vk::BufferUsageFlagBits::eTransferDst;
	bi.sharingMode     = vk::SharingMode::eExclusive;
	const auto created = ctx.device.createBuffer(bi);
	if (created.result != vk::Result::eSuccess) return false;
	s.buffer        = created.value;
	const auto  req = ctx.device.getBufferMemoryRequirements(s.buffer);
	const auto& mp  = ctx.physical_device_memory_properties;
	uint32_t    type = UINT32_MAX;
	const vk::MemoryPropertyFlags want[2] = {vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCached,
	                                         vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent};
	for (int pass = 0; pass < 2 && type == UINT32_MAX; pass++) {
		for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
			if ((req.memoryTypeBits & (1u << i)) != 0 && (mp.memoryTypes[i].propertyFlags & want[pass]) == want[pass]) {
				type = i;
				break;
			}
		}
	}
	if (type == UINT32_MAX) return false;
	vk::MemoryAllocateInfo allocate {};
	allocate.allocationSize  = req.size;
	allocate.memoryTypeIndex = type;
	const auto allocated     = ctx.device.allocateMemory(allocate);
	if (allocated.result != vk::Result::eSuccess) return false;
	s.memory   = allocated.value;
	s.coherent = (mp.memoryTypes[type].propertyFlags & vk::MemoryPropertyFlagBits::eHostCoherent) ? true : false;
	s.bytes    = bytes;
	return ctx.device.bindBufferMemory(s.buffer, s.memory, 0) == vk::Result::eSuccess;
}

// KYTY_PRESENT_SIG=<file> (diagnostic, default off): a signature of every frame the presenter shows, to tell from the
// shown pictures whether frames come in order (a steady camera turn shifts each one the same way; a frame from earlier
// shifts back). Per frame 8 pixel rows are copied to a host buffer behind the frame's own copy and reduced to 64 sums
// each once the GPU is done; one CSV line: n, seconds, frame serial, width, height, format, 512 sums. The seconds are
// CLOCK_MONOTONIC when the frame was handed to the display (vkQueuePresentKHR had returned; until 2026-12-23: when it
// was drawn, which for a frame drawn ahead is long before). A generated frame may still be on the GPU then:
// KYTY_FRAMEGEN_PACE_LOG has the time it was done. A frame that was drawn and never shown has no line.
// Every frame shown has a line, so the count n has no holes. Bounded: 24 host buffers of 8 rows, reused; a frame that
// finds none free has its line without the sums (six columns), and stderr says once that there are such.
class PresentSig {
public:
	static PresentSig& Get() {
		static PresentSig s;
		return s;
	}
	void Record(GraphicContext& ctx, vk::CommandBuffer cmd, Presenter::Frame* f) {
		if (m_file == nullptr || f == nullptr || f->blank || !f->image.image || m_shown.Knows(f->serial)) {
			return;
		}
		const uint32_t w     = f->image.extent.width;
		const uint32_t h     = f->image.extent.height;
		const uint32_t bpp   = f->image.format == vk::Format::eR16G16B16A16Sfloat ? 8u : 4u;
		const uint64_t bytes = static_cast<uint64_t>(kRows) * w * bpp;
		Slot&          s     = m_slots[m_next++ % m_slots.size()];
		if (w < kBins || h < kRows || s.busy.load(std::memory_order_acquire)) {
			if (m_left_out++ == 0) std::fprintf(stderr, "presenter: KYTY_PRESENT_SIG: no buffer free for a frame's sums: its line has six columns\n");
			m_shown.Drawn(f->serial, Rows {nullptr, w, h, bpp, f->image.format});
			return;
		}
		if (s.bytes < bytes) {
			if (s.buffer) ctx.device.destroyBuffer(s.buffer);
			if (s.memory) ctx.device.freeMemory(s.memory);
			s.buffer = nullptr;
			s.memory = nullptr;
			s.bytes  = 0;
			if (!MakeHostBuffer(ctx, bytes, s)) {
				std::fprintf(stderr, "presenter: KYTY_PRESENT_SIG: no host buffer; off\n");
				std::fclose(m_file);
				m_file = nullptr;
				return;
			}
		}
		f->Transit(cmd, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
		std::array<vk::BufferImageCopy, kRows> regions {};
		for (uint32_t i = 0; i < kRows; i++) {
			regions[i].bufferOffset     = static_cast<uint64_t>(i) * w * bpp;
			regions[i].imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			regions[i].imageOffset      = vk::Offset3D {0, static_cast<int32_t>(static_cast<uint64_t>(h) * (2u * i + 1u) / (2u * kRows)), 0};
			regions[i].imageExtent      = vk::Extent3D {w, 1, 1};
		}
		cmd.copyImageToBuffer(f->image.image, vk::ImageLayout::eTransferSrcOptimal, s.buffer, kRows, regions.data());
		vk::MemoryBarrier2 host {};
		host.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
		host.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
		host.dstStageMask  = vk::PipelineStageFlagBits2::eHost;
		host.dstAccessMask = vk::AccessFlagBits2::eHostRead;
		vk::DependencyInfo to_host {};
		to_host.memoryBarrierCount = 1;
		to_host.pMemoryBarriers    = &host;
		cmd.pipelineBarrier2(to_host);
		s.busy.store(true, std::memory_order_release);
		m_shown.Drawn(f->serial, Rows {&s, w, h, bpp, f->image.format});
	}
	// After the submission that holds Record's copy (its tick).
	void Submitted(uint64_t tick) {
		if (m_file != nullptr) m_shown.Submitted(tick);
	}
	// The frame went to the display just now. Those before it whose copies the GPU has finished are written.
	void Handed(GraphicContext& ctx, CommandScheduler& scheduler, const Presenter::Frame* f) {
		if (m_file == nullptr || f == nullptr) return;
		m_shown.Handed(f->serial, std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
		m_shown.Collect([&](uint64_t tick) { return scheduler.IsFree(tick); },
		                [&](const Rows& r, uint64_t serial, double t) {
			                if (++m_n; r.slot != nullptr) {
				                Write(ctx.device, *r.slot, m_n, t, serial, r.w, r.h, r.bpp, r.format);
			                } else {
				                std::fprintf(m_file, "%llu,%.6f,%llu,%u,%u,%d\n", static_cast<unsigned long long>(m_n), t, static_cast<unsigned long long>(serial), r.w,
				                             r.h, static_cast<int>(r.format));
			                }
		                },
		                [](const Rows& r) {
			                if (r.slot != nullptr) r.slot->busy.store(false, std::memory_order_release);
		                });
	}

private:
	static constexpr uint32_t kRows = 8, kBins = 64;
	struct Slot: HostBuffer {
		std::atomic<bool> busy {false};
	};
	struct Rows { // of one frame, in its slot (null: none was free)
		Slot*      slot;
		uint32_t   w, h, bpp;
		vk::Format format;
	};
	HandedQueue<Rows> m_shown;
	PresentSig() {
		if (const char* path = std::getenv("KYTY_PRESENT_SIG"); path != nullptr && path[0] != '\0') {
			m_file = std::fopen(path, "w");
			std::fprintf(stderr, "presenter: KYTY_PRESENT_SIG: %s%s\n", path, m_file != nullptr ? "" : " (cannot open; off)");
		}
	}
	void Write(vk::Device device, Slot& s, uint64_t n, double t, uint64_t serial, uint32_t w, uint32_t h, uint32_t bpp, vk::Format format) {
		const auto m = device.mapMemory(s.memory, 0, VK_WHOLE_SIZE);
		if (m.result == vk::Result::eSuccess && m_file != nullptr) {
			if (!s.coherent) {
				vk::MappedMemoryRange range {};
				range.memory = s.memory;
				range.size   = VK_WHOLE_SIZE;
				(void)device.invalidateMappedMemoryRanges(1, &range);
			}
			const bool ten = format == vk::Format::eA2B10G10R10UnormPack32 || format == vk::Format::eA2R10G10B10UnormPack32;
			std::fprintf(m_file, "%llu,%.6f,%llu,%u,%u,%d", static_cast<unsigned long long>(n), t, static_cast<unsigned long long>(serial), w, h,
			             static_cast<int>(format));
			const auto* p = static_cast<const uint8_t*>(m.value);
			for (uint32_t r = 0; r < kRows; r++) {
				const uint8_t* row = p + static_cast<uint64_t>(r) * w * bpp;
				for (uint32_t b = 0; b < kBins; b++) {
					uint64_t sum = 0;
					for (uint32_t x = w * b / kBins, end = w * (b + 1u) / kBins; x < end; x++) {
						if (bpp == 8u) {
							uint16_t c[3];
							std::memcpy(c, row + 8ull * x, sizeof(c));
							sum += (c[0] & 0x7fffu) + (c[1] & 0x7fffu) + (c[2] & 0x7fffu);
						} else {
							uint32_t v;
							std::memcpy(&v, row + 4ull * x, sizeof(v));
							sum += ten ? (v & 0x3ffu) + ((v >> 10u) & 0x3ffu) + ((v >> 20u) & 0x3ffu) : (v & 0xffu) + ((v >> 8u) & 0xffu) + ((v >> 16u) & 0xffu);
						}
					}
					std::fprintf(m_file, ",%llu", static_cast<unsigned long long>(sum));
				}
			}
			std::fprintf(m_file, "\n");
			if ((n & 63u) == 0) std::fflush(m_file);
			device.unmapMemory(s.memory);
		}
		s.busy.store(false, std::memory_order_release);
	}
	std::FILE*          m_file = nullptr;
	std::array<Slot, 24> m_slots {};
	uint64_t            m_next = 0, m_n = 0, m_left_out = 0;
};

void Presenter::Impl::NotePresented(const Frame* main) {
	PresentSig::Get().Handed(window.graphic_ctx, present_scheduler, main);
}

void Presenter::Impl::WatchOwnQueue() {
	if (!present_scheduler.OwnQueue()) return;
	switch (own_queue.Look(Picture::MonoSec(), [&](uint64_t number) { return pass_times.Of(number); })) {
		case OwnQueueWatch::Change::None: break;
		case OwnQueueWatch::Change::Leaves:
			std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: pictures take too long on the own queue (the GPU is full): they go over the graphics "
			                     "queue %s\n", own_queue.ForGood() ? "from now on" : "for a while");
			break;
		case OwnQueueWatch::Change::Returns:
			std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: pictures go to the own queue again\n");
			break;
	}
	// (That the display or the driver cannot do it is in the log alone: the picture is the same, and nobody chose this queue.)
	const char* const told = !own_queue.Away() ? nullptr : own_queue.ForGood() ? Picture::Control::kQueueSharedForGood : Picture::Control::kQueueShared;
	if (std::exchange(queue_told, told) != told) {
		if (told != nullptr) {
			Picture::Control::ReportFallback("present_queue", {.runs = {.name = told}});
		} else {
			Picture::Control::ClearFallback("present_queue");
		}
	}
	if (const bool takes = swapchain.TakesPass(); std::exchange(display_takes_pass, takes) != takes) {
		std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: %s\n", takes ? "the display's images take the compute pass again"
		                                                               : "the display's images cannot be written by a compute pass: pictures are drawn on the graphics queue");
	}
}

void Presenter::Impl::ChooseDetourWaits() {
	const bool on = detour_needs.At(Picture::MonoSec());
	if (detours_name == on || !present_scheduler.OwnQueue()) return;
	if (!detours_name) {
		std::fprintf(stderr, "presenter: KYTY_PRESENT_DETOUR_NEEDS: frame generation on the graphics queue waits for %s\n",
		             detour_needs.Alternates() ? "the pictures it touches alone, and for all before it, 5 s each in turn (a test)"
		             : on                      ? "the pictures it touches alone"
		                                       : "all that the presenter's own queue was given before it (=0)");
	}
	detours_name = on;
	if (detour_needs.Alternates()) std::fprintf(stderr, "presenter: KYTY_PRESENT_DETOUR_NEEDS: %d from now on\n", on ? 1 : 0);
	present_scheduler.DetoursWaitForNamed(on);
	Picture::Control::ThePaceLog().Words('A', "%d", on ? 1 : 0);
}

PictureNeeds Presenter::Impl::NeedsOf(const Frame* main) const {
	return {.own_queue    = present_scheduler.OwnQueue() && !own_queue.Away(),
	        .storage      = swapchain.TakesPass(),
	        .picture      = main != nullptr,
	        .second_bus   = layers[1].frame != nullptr,
	        .post_effects = PostFx::Active(),
	        .marks        = Fkat::On() && (main == nullptr || DrawsMarks(main->image.format)),
	        .marks_format = mark_pass != nullptr,
	        .taken        = Link::TakesScreen() && !Link::TakesByPass()};
}

bool Presenter::Impl::DrawsMarks(vk::Format format) const {
	if (!Fkat::On()) return false;
	if (mark_pass == nullptr) return true;
	if (MarkPass::Takes(window.graphic_ctx, format)) return false;
	if (marks_drawn.First(static_cast<uint32_t>(format))) {
		std::fprintf(stderr, "presenter: KYTY_FKAT_PASS=1, but the marks are drawn in pictures of format %d: a compute shader cannot write it with this driver\n", static_cast<int>(format));
	}
	return true;
}

void Presenter::Impl::TellAtTheEnd() const {
	if (!present_scheduler.OwnQueue()) return;
	to_tell.store(this, std::memory_order_release);
	[[maybe_unused]] static const int once = std::at_quick_exit([] {
		if (const auto* one = to_tell.exchange(nullptr, std::memory_order_acquire); one != nullptr) one->TellWays("at the end, ", {});
	});
}

void Presenter::Impl::Gone() const {
	if (const Impl* me = this; to_tell.compare_exchange_strong(me, nullptr, std::memory_order_acq_rel)) TellWays("at the end, ", {});
}

void Presenter::Impl::TellWays(const char* when, const std::string& times) const {
	std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: %s%" PRIu64 " pictures by the compute pass (%" PRIu64 " slow%s), %" PRIu64 " drawn on the graphics queue%s\n", when, pass_pictures.load(),
	             slow_pictures.load(), times.c_str(), drawn_pictures.load(), picture_ways.Text().c_str());
	std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: copies of the game's display buffers: %" PRIu64 " on a compute queue, %" PRIu64 " on the graphics queue%s\n", copy_ways.None(),
	             copy_ways.All(), copy_ways.Text().c_str());
	std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: submissions on the graphics queue: %" PRIu64 ", %" PRIu64 " of them behind something of the own queue\n", present_scheduler.Detours(),
	             present_scheduler.DetoursThatWaited());
	if (const auto app = Link::GetScreenWays(); app.by_pass + app.drawn + app.refused != 0) {
		std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: pictures for KytyLink's app: %" PRIu64 " by the compute pass, %" PRIu64 " drawn, %" PRIu64 " refused\n", app.by_pass, app.drawn, app.refused);
	}
}

Link::Comes Presenter::Impl::ComesAs(DrawnFor what) const {
	// (what the title's GPU work made has come by Stream; ahead of its time it would be out of order)
	return what == DrawnFor::FrameGenAhead ? Link::Comes::Later : FrameGen::Enabled() || framegen.HoldsReal() ? Link::Comes::Next : Link::Comes::Once;
}

void Presenter::Impl::StreamBehind(Frame* main) {
	const auto comes = std::exchange(app_behind, std::nullopt);
	if (!comes || main == nullptr) return;
	auto& command = present_scheduler.BeginCommand();
	Link::Screen(command, present_scheduler, *main, layers[1], *comes);
	if (present_scheduler.DropUnused()) return; // (the app has it already, or does not want it)
	main->WhenMade(present_scheduler);
	main->present_tick = present_scheduler.Submit();
}

uint64_t Presenter::Impl::Draw(Frame* main, bool overlay_wanted, bool again, DrawnFor what) {
	WatchOwnQueue();
	// present_mutex owns the prepared frames and this scheduler. Only queue submission
	// is shared with rendering, and it has its own queue_mutex.
	const bool draw_system_overlay = [&] {
		Common::DebugCounters::ScopedTimer overlay_time(Common::DebugCounters::Counter::OverlayNs);
		return overlay_wanted && swapchain.PrepareSystemOverlay();
	}();
	// On the presenter's own queue a picture alone is a compute pass. What is drawn over it or from it takes the way over the graphics queue.
	WhyDrawn why  = NeedsDraws(NeedsOf(main));
	bool     pass = why == WhyDrawn::Not;
	std::optional<OverlayPanel::Shown> shown;
	if (!draw_system_overlay && panel != nullptr) panel->Forget();
	if (pass && draw_system_overlay) { // (the performance overlay alone; a menu, a notice or a headset's overlay is drawn)
		why  = GetSystemOverlayVisualState().active ? WhyDrawn::Menu : Vr::OverlayElsewhere() != nullptr ? WhyDrawn::Headset : WhyDrawn::Not;
		pass = why == WhyDrawn::Not;
		if (pass) {
			if (panel == nullptr) panel = std::make_unique<OverlayPanel>(renderer, window.graphic_ctx);
			pass = panel->Draw(*swapchain.Overlay(), present_scheduler, swapchain.Extent(), swapchain.HdrActive());
		}
		if (pass) shown = panel->Newest(swapchain.Extent(), swapchain.HdrActive());
		if (!shown && panel != nullptr) { // (after a menu, and in the first moment: drawn with the picture until there is a panel, so that it neither goes nor shows what was)
			if (!pass) panel->Forget();
			pass = false;
		}
		if (!pass && why == WhyDrawn::Not) why = WhyDrawn::Panel;
	}
	overlay_behind.store(pass && draw_system_overlay && panel->Behind(), std::memory_order_release);
	// While pictures are drawn a generator works on the graphics queue too: what is drawn waits for it, and nobody would notice if it starved on the own one.
	present_scheduler.AllOverGraphics(!pass);
	auto&      command = present_scheduler.BeginCommand(!pass);
	(pass ? pass_pictures : drawn_pictures).fetch_add(1, std::memory_order_relaxed);
	slow_pictures.store(own_queue.Slow(), std::memory_order_relaxed);
	if (present_scheduler.OwnQueue() && picture_ways.Count(why)) std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: a picture is drawn, on the graphics queue: %s\n", Name(why));
	const bool app = Link::TakesScreen(), app_changes = std::exchange(app_there, app) != app;
	if (present_scheduler.OwnQueue() && (app_changes || (pass_pictures + drawn_pictures) % 3600 == 0)) {
		const auto took  = own_queue.TakeTimes();
		const auto times = took.passes == 0 ? std::string() : fmt::format("; the last {} took {:.2f} ms of the GPU in the middle, {:.2f} at most", took.passes, took.middle * 1e3, took.longest * 1e3);
		TellWays(!app_changes ? "" : app ? "as an app comes, " : "as the app goes, ", times);
	}
	const uint32_t ts = PresentGpuTimes::On() ? PresentGpuTimes::Get().Begin(window.graphic_ctx, command.Handle(), 1)
	                                          : PresentGpuTimes::kNone;
	PresentGpuTimes::Get().Mark(command.Handle(), ts, 1);
	PresentSig::Get().Record(window.graphic_ctx, command.Handle(), main); // (diagnostic, KYTY_PRESENT_SIG)
	if (main != nullptr) PutMark(command, *main);
	app_behind.reset();
	switch (WhereForApp(pass, main != nullptr, what == DrawnFor::TitleAhead, app && Link::TakesByPass())) { // (with an app that comes just now the next picture is the first)
		case ForApp::Not: break;
		case ForApp::WithIt: Link::Screen(command, present_scheduler, *main, layers[1], ComesAs(what)); break;
		case ForApp::BehindIt: app_behind = ComesAs(what); break;
	}
	if (pass) {
		pass_times.Begin(command.Handle(), pass_pictures, main->mark.Is());
		swapchain.RecordPresentPass(command, *main, shown, mark_pass.get());
		pass_times.End(command.Handle(), pass_pictures);
	} else {
		swapchain.RecordPresentCommands(command, main, layers[1], draw_system_overlay);
	}
	const auto headset     = draw_system_overlay && !pass ? Vr::OverlayElsewhere() : nullptr;
	const bool for_headset = headset != nullptr && swapchain.RecordHeadsetOverlay(command, *headset);
	PresentGpuTimes::Get().Mark(command.Handle(), ts, 2);
	NativeGpu::ShadowYieldGfxRing();
	for (const auto* frame: {main, layers[1].frame}) {
		if (frame != nullptr) frame->WhenMade(present_scheduler);
	}
	const uint64_t tick = swapchain.Submit(present_scheduler, again);
	if (shown) panel->Used(*shown, tick);
	if (pass) own_queue.Sent(pass_pictures, Picture::MonoSec());
	if (for_headset) {
		headset->Submitted(present_scheduler.GetMasterSemaphore(), tick);
	}
	PresentSig::Get().Submitted(tick);
	return tick;
}

// The swapchain image of a flip that is not shown yet, drawn when the flip's frame was copied: the pass is then
// queued with that copy, behind the frame's own work, and not at the vblank behind whatever the title queued since.
// Present hands the image over at the flip's vblank. Nothing is acquired that could block.
void Presenter::Impl::RenderAhead(Frame& frame) {
	// (bc250) While frame generation is on, or still holds real frames after it went off, every frame goes the whole
	// way through Present: which frame a vblank shows (a generated one, the real one a vblank later, Dynamic's ticks)
	// is decided there, and images held ahead next to the ones frame generation acquires could exhaust the swapchain.
	// The copy ahead (FlipQueue::PrepareAhead) still serves frame generation: it is the real frame it works from.
	// (Nor a picture that goes by the compute pass: nothing of the title's is in its way at the vblank. One that is drawn has to stand right behind its copy, as ever.)
	if (FrameGen::Enabled() || framegen.HoldsReal() || (ByComputePass(NeedsOf(&frame)) && !GetSystemOverlayVisualState().active)) {
		return;
	}
	wanted.push_back({&frame, frame.serial});
	DrawWanted();
}

void Presenter::Impl::DrawWanted() {
	while (!wanted.empty()) {
		if (FrameGen::Enabled() || framegen.HoldsReal()) {
			wanted.clear(); // (bc250) frame generation came on meanwhile (see RenderAhead)
			return;
		}
		Frame& frame = *wanted.front().frame;
		if (!frame.busy || frame.serial != wanted.front().serial) {
			wanted.pop_front(); // its flip is gone
			continue;
		}
		const auto visual = GetSystemOverlayVisualState();
		// An animating overlay is drawn at its vblank; a direct flip, a resize and a colour space change go the
		// whole way through Present (frame generation is handled above).
		if (direct != nullptr || visual.active || frame.blank || !swapchain.Exists() || swapchain.ImageCount() == 0 ||
		    swapchain.HdrChanges(frame.IsHdr()) || swapchain.NeedsResize()) {
			return;
		}
		const auto stale = std::find_if(ahead.begin(), ahead.end(), Stale);
		const bool again = stale != ahead.end();
		if (again) {
			swapchain.Select(stale->slot);
			ahead.erase(stale);
		} else {
			if (ahead.size() >= kAheadImages) {
				return;
			}
			const auto status = swapchain.AcquireNextImage(present_scheduler, false);
			if (status == Swapchain::Status::NotReady) {
				return;
			}
			if (status != Swapchain::Status::Success) {
				RecoverSwapchain(status);
				return;
			}
		}
		const bool overlay_wanted = PerformanceOverlayEnabled();
		const auto tick           = Draw(&frame, overlay_wanted, again, DrawnFor::TitleAhead);
		frame.present_tick        = tick;
		if (layers[1].frame != nullptr) {
			layers[1].frame->present_tick = tick;
		}
		ahead.push_back({swapchain.Current(), &frame, frame.serial, layers[1],
		                 layers[1].frame != nullptr ? layers[1].frame->serial : 0, overlay_wanted, visual.revision});
		wanted.pop_front();
	}
}

void Presenter::Stream(Frame& frame, bool ahead) {
	if (FrameGen::Enabled()) return; // (then the app gets what the display gets: Draw)
	Common::LockGuard lock(m_impl->present_mutex);
	if (m_impl->framegen.HoldsReal() || frame.streamed == frame.serial) return;
	WhyDrawn why = WhyDrawn::Not;
	if (m_impl->present_scheduler.OwnQueue()) {
		auto needs    = m_impl->NeedsOf(&frame);
		needs.storage = true; // (the display's images are not in it)
		why           = NeedsDraws(needs);
		if (why == WhyDrawn::Not && m_impl->present_scheduler.AllGoesOverGraphics()) why = WhyDrawn::Follows; // (behind the display's last one: no wait from one queue to the other and back)
		// The own queue takes its work in turn: what waits there for the title's GPU work holds up every picture for the display behind it. On the graphics queue it stands behind that work anyway.
		if (ahead && (why == WhyDrawn::Not || !m_impl->stream_order.MayGoAhead())) {
			m_impl->stream_order.Waits(frame.serial);
			return;
		}
		m_impl->stream_order.Went(frame.serial);
		if (m_impl->stream_ways.Count(why)) std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: a frame of the title's for KytyLink's app goes over the graphics queue: %s\n", Name(why));
	}
	frame.streamed = frame.serial;
	auto& command = m_impl->present_scheduler.BeginCommand(why != WhyDrawn::Not);
	m_impl->PutMark(command, frame);
	Link::Screen(command, m_impl->present_scheduler, frame, m_impl->layers[1]);
	NativeGpu::ShadowYieldGfxRing();
	frame.WhenMade(m_impl->present_scheduler);
	auto* const over = m_impl->layers[1].frame;
	if (over != nullptr) over->WhenMade(m_impl->present_scheduler);
	frame.present_tick = m_impl->present_scheduler.Submit();
	if (over != nullptr) over->present_tick = std::max(over->present_tick, frame.present_tick);
}

void Presenter::RenderAhead(Frame& frame) {
	if (FrameGen::Enabled()) return; // (nothing is drawn ahead then: the GPU's thread does not wait for the lock to hear that)
	Common::LockGuard lock(m_impl->present_mutex);
	m_impl->RenderAhead(frame);
}

bool Presenter::SourceOnGpu(const ImageInfo& info) const {
	std::vector<NativeGpu::NativeDmabufPiece> pieces;
	return m_impl->window.graphic_ctx.dma_buf_import_enabled &&
	       NativeGpu::ShadowDmabufPieces(info.data.address, info.data.size, pieces);
}

void Presenter::ReadStamp(CommandBuffer& command, Frame& frame, uint64_t request, uint32_t ways) {
	using Picture::StampCopy, Picture::StampForm, Picture::StampReads;
	struct Memory: HostBuffer {
		const uint8_t* cpu = nullptr;
	};
	// Never freed: the GPU may still write the last ones when the process ends.
	static auto* const reads   = new StampReads;
	static auto* const buffers = new std::array<Memory, StampReads::kBuffers>;
	auto&              graphics  = m_impl->window.graphic_ctx;
	auto&              scheduler = m_impl->renderer.GetCommandScheduler();
	reads->Collect([&](uint64_t tick) { return scheduler.IsFree(tick); },
	               [&](size_t i, const StampReads::Read& read) {
		               const Memory& m = (*buffers)[i];
		               if (!m.coherent) {
			               vk::MappedMemoryRange range {};
			               range.memory = m.memory;
			               range.size   = VK_WHOLE_SIZE;
			               (void)graphics.device.invalidateMappedMemoryRanges(1, &range);
		               }
		               Picture::StampRead(read.request, m.cpu, read.form, read.ways);
	               });
	StampForm form = StampForm::Eight;
	switch (frame.image.format) {
		case vk::Format::eR8G8B8A8Unorm:
		case vk::Format::eB8G8R8A8Unorm: break;
		case vk::Format::eA2B10G10R10UnormPack32:
		case vk::Format::eA2R10G10B10UnormPack32: form = StampForm::Ten; break;
		case vk::Format::eR16G16B16A16Sfloat: form = StampForm::Half; break;
		default:
			if (static bool told = false; !std::exchange(told, true)) {
				std::fprintf(stderr, "presenter: KYTY_FRAME_LEDGER=stamp: the display picture's format %d is not read\n", static_cast<int>(frame.image.format));
			}
			return Picture::StampCopied(request, StampCopy::Format);
	}
	const auto squares = Picture::StampSquares({frame.image.extent.width, frame.image.extent.height}, ways);
	if (squares.empty() || frame.blank) {
		return Picture::StampCopied(request, StampCopy::Small);
	}
	const auto free = reads->Free();
	if (!free) {
		return Picture::StampCopied(request, StampCopy::NoBuffer);
	}
	Memory& memory = (*buffers)[*free];
	if (memory.cpu == nullptr) {
		constexpr uint64_t kBytes = 4ull * Picture::kStampBlocks * Picture::kStampSide * Picture::kStampSide * Picture::StampBytes(StampForm::Half);
		static bool        refused = false; // (it is not tried again)
		if (refused || !MakeHostBuffer(graphics, kBytes, memory)) {
			refused = true;
			return Picture::StampCopied(request, StampCopy::NoMemory);
		}
		const auto mapped = graphics.device.mapMemory(memory.memory, 0, VK_WHOLE_SIZE);
		if (mapped.result != vk::Result::eSuccess) {
			refused = true;
			return Picture::StampCopied(request, StampCopy::NoMemory);
		}
		memory.cpu = static_cast<const uint8_t*>(mapped.value);
	}
	auto cmd = command.Handle();
	frame.Transit(cmd, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	std::vector<vk::BufferImageCopy> regions(squares.size());
	for (size_t i = 0; i < squares.size(); i++) {
		regions[i].bufferOffset     = i * Picture::kStampSide * Picture::kStampSide * Picture::StampBytes(form);
		regions[i].imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		regions[i].imageOffset      = vk::Offset3D {static_cast<int32_t>(squares[i].x), static_cast<int32_t>(squares[i].y), 0};
		regions[i].imageExtent      = vk::Extent3D {Picture::kStampSide, Picture::kStampSide, 1};
	}
	cmd.copyImageToBuffer(frame.image.image, vk::ImageLayout::eTransferSrcOptimal, memory.buffer, static_cast<uint32_t>(regions.size()), regions.data());
	vk::MemoryBarrier2 host {};
	host.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
	host.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	host.dstStageMask  = vk::PipelineStageFlagBits2::eHost;
	host.dstAccessMask = vk::AccessFlagBits2::eHostRead;
	vk::DependencyInfo to_host {};
	to_host.memoryBarrierCount = 1;
	to_host.pMemoryBarriers    = &host;
	cmd.pipelineBarrier2(to_host);
	reads->Put(*free, request, scheduler.CurrentTick(), form, ways);
	Picture::StampCopied(request, StampCopy::Recorded);
}

void Presenter::Impl::PutInto(CommandBuffer& command, Frame& frame, Fkat::Part part) const {
	frame.EnsureView(window.graphic_ctx);
	if (!DrawsMarks(frame.image.format)) {
		frame.Transit(command.Handle(), vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
		mark_pass->Record(command.Handle(), frame.view, Fkat::FillsOf({{0, 0}, {frame.image.extent.width, frame.image.extent.height}}, frame.source_flags, frame.mark, part));
		return;
	}
	frame.Transit(command.Handle(), vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
	Fkat::Draw(command.Handle(), frame.view, {{0, 0}, {frame.image.extent.width, frame.image.extent.height}}, frame.source_flags, frame.mark, part);
}

void Presenter::Capture(CommandBuffer& command, Frame& frame) {
	const auto capture = Share::TakeAsked();
	if (capture == nullptr) return;
	Share::Picture picture {.width = frame.image.extent.width, .height = frame.image.extent.height, .hdr = frame.IsHdr(), .linear = frame.IsLinear()};
	switch (frame.image.format) {
		case vk::Format::eR8G8B8A8Unorm: picture.form = Share::TexelForm::Rgba8; break;
		case vk::Format::eB8G8R8A8Unorm: picture.form = Share::TexelForm::Bgra8; break;
		case vk::Format::eA2B10G10R10UnormPack32: picture.form = Share::TexelForm::Rgb10; break;
		case vk::Format::eA2R10G10B10UnormPack32: picture.form = Share::TexelForm::Bgr10; break;
		case vk::Format::eR16G16B16A16Sfloat: picture.form = Share::TexelForm::Half; break;
		default:
			std::fprintf(stderr, "presenter: a screenshot of format %d cannot be read\n", static_cast<int>(frame.image.format));
			return capture->Give(std::nullopt);
	}
	auto&          graphics = m_impl->window.graphic_ctx;
	const uint64_t bytes    = static_cast<uint64_t>(picture.width) * picture.height * Share::TexelBytes(picture.form);
	HostBuffer     host;
	const auto     free_host = [device = graphics.device](const HostBuffer& h) {
		if (h.buffer) device.destroyBuffer(h.buffer);
		if (h.memory) device.freeMemory(h.memory);
	};
	if (!MakeHostBuffer(graphics, bytes, host)) {
		free_host(host);
		return capture->Give(std::nullopt);
	}
	auto cmd = command.Handle();
	frame.Transit(cmd, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	vk::BufferImageCopy region {};
	region.imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	region.imageExtent      = vk::Extent3D {picture.width, picture.height, 1};
	cmd.copyImageToBuffer(frame.image.image, vk::ImageLayout::eTransferSrcOptimal, host.buffer, 1, &region);
	vk::MemoryBarrier2 to_cpu {};
	to_cpu.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
	to_cpu.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	to_cpu.dstStageMask  = vk::PipelineStageFlagBits2::eHost;
	to_cpu.dstAccessMask = vk::AccessFlagBits2::eHostRead;
	vk::DependencyInfo dependency {};
	dependency.memoryBarrierCount = 1;
	dependency.pMemoryBarriers    = &to_cpu;
	cmd.pipelineBarrier2(dependency);
	m_impl->renderer.GetCommandScheduler().DeferOperation([device = graphics.device, host, bytes, capture, free_host, picture = std::move(picture)]() mutable {
		const auto mapped = device.mapMemory(host.memory, 0, VK_WHOLE_SIZE);
		if (mapped.result == vk::Result::eSuccess) {
			if (!host.coherent) {
				vk::MappedMemoryRange range {};
				range.memory = host.memory;
				range.size   = VK_WHOLE_SIZE;
				(void)device.invalidateMappedMemoryRanges(1, &range);
			}
			const auto* texels = static_cast<const uint8_t*>(mapped.value);
			picture.texels.assign(texels, texels + bytes);
			device.unmapMemory(host.memory);
			capture->Give(std::move(picture));
		} else {
			capture->Give(std::nullopt);
		}
		free_host(host);
	});
}

void Presenter::Mark(CommandBuffer& command, Frame& frame) {
	if (!Fkat::On() || frame.blank) return;
	frame.mark = Fkat::OfTitle({frame.image.extent.width, frame.image.extent.height});
	m_impl->PutInto(command, frame, Fkat::Part::Ground);
}

void Presenter::Impl::PutMark(CommandBuffer& command, Frame& frame) {
	auto& mark = frame.mark;
	if (!mark.Is() || mark.shown != 0) return;
	mark.shown = ++marks;
	if (mark.IsGenerated()) mark.at_us = static_cast<uint64_t>(Picture::MonoSec() * 1e6);
	PutInto(command, frame, Fkat::Part::Blocks);
	Picture::Control::ThePaceLog().Words('N', "%" PRIu64 " %s %u %u %.4f %" PRIu64 " %.6f", frame.serial, mark.IsGenerated() ? "made" : "real", mark.frame, mark.before,
	                                     static_cast<double>(mark.phase), mark.shown, static_cast<double>(mark.at_us) * 1e-6);
}

void Presenter::Discard(Frame& frame) {
	m_impl->frames.Release(&frame);
}

bool Presenter::PresentPendingFrame() {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->framegen.ShowPending();
}

bool Presenter::FixedRefresh(const VideoOut::FixedVblank& at) {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->framegen.Tick(at);
}

double Presenter::PendingSlotIn() {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->framegen.SlotIn();
}

bool Presenter::FrameGenTick() {
	Common::LockGuard lock(m_impl->present_mutex);
	m_impl->ChooseDetourWaits();
	return m_impl->framegen.Vblank();
}

bool Presenter::FrameGenDynamic() {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->framegen.Dynamic();
}

void Presenter::Impl::DrawRealAhead(Frame& real) {
	static uint64_t drawn = 0, skipped = 0;
	const auto      visual = GetSystemOverlayVisualState();
	bool            ok     = direct == nullptr && !visual.active && !real.blank && swapchain.Exists() && swapchain.ImageCount() != 0 &&
	                         !swapchain.HdrChanges(real.IsHdr()) && !swapchain.NeedsResize();
	if (ok) {
		const auto stale = std::find_if(ahead.begin(), ahead.end(), Stale);
		const bool again = stale != ahead.end();
		if (again) {
			swapchain.Select(stale->slot);
			ahead.erase(stale);
		} else if (ahead.size() >= kAheadImages ||
		           swapchain.AcquireNextImage(present_scheduler, false) != Swapchain::Status::Success) {
			ok = false; // (a failed acquire is handled by the Present at the frame's time)
		}
		if (ok) {
			const bool overlay_wanted = PerformanceOverlayEnabled();
			const auto tick           = Draw(&real, overlay_wanted, again, DrawnFor::FrameGenAhead);
			real.present_tick         = tick;
			if (layers[1].frame != nullptr) {
				layers[1].frame->present_tick = tick;
			}
			StreamBehind(&real);
			ahead.push_back({swapchain.Current(), &real, real.serial, layers[1],
			                 layers[1].frame != nullptr ? layers[1].frame->serial : 0, overlay_wanted, visual.revision});
		}
	}
	(ok ? drawn : skipped)++;
	if ((drawn + skipped) % 3600 == 0) {
		std::fprintf(stderr, "[frame generation] pacing: real frame's image drawn ahead %llu times, at its time %llu times\n",
		             static_cast<unsigned long long>(drawn), static_cast<unsigned long long>(skipped));
	}
}

double Presenter::PendingFrameIn(double min_frame) {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->framegen.PendingIn(min_frame);
}

DirectPresenter* Presenter::Direct() const noexcept {
	return m_impl->direct.get();
}

void Presenter::OnDirectShown() noexcept {
	GameMenuIdleTick();
	SdrScreen::TitleShown(Picture::MonoSec(), false); // (a picture in HDR never goes this way)
	m_impl->direct_streak.fetch_add(1, std::memory_order_relaxed);
}

static bool KeepSwapchainForDirect() {
	static const bool keep = [] {
		const char* v = std::getenv("KYTY_DIRECT_PRESENT_KEEP_SWAPCHAIN");
		return v != nullptr && v[0] == '1';
	}();
	return keep;
}

void Presenter::MaintainDirect() {
	// About half a second of direct flips: a toast or the cursor flickering on and off does not make
	// the swapchain go and come back every few frames.
	constexpr uint32_t kStreak = 30;
	auto&              impl    = *m_impl;
	if (impl.direct == nullptr || impl.direct_streak.load(std::memory_order_relaxed) < kStreak ||
	    KeepSwapchainForDirect() || GetSystemOverlayVisualState().active || PerformanceOverlayEnabled()) {
		return;
	}
	Common::LockGuard lock(impl.present_mutex);
	// A Vulkan present may have run in between; it resets the streak under this lock.
	const uint32_t streak = impl.direct_streak.load(std::memory_order_relaxed);
	if (!impl.swapchain.Exists() || streak < kStreak) {
		return;
	}
	impl.swapchain.Release(impl.present_scheduler);
	std::fprintf(stderr, "direct present: Vulkan swapchain released after %u direct flips\n", streak);
}

void Presenter::SetMainLayer(Frame& frame) {
	Common::LockGuard lock(m_impl->present_mutex);
	m_impl->framegen.Leave(&frame);
	auto& main = m_impl->layers[0];
	if (main.frame != nullptr && main.frame != &frame) {
		m_impl->frames.Release(main.frame);
	}
	main = {&frame, 0, false};
}

bool PresentationHdr() noexcept {
	return g_presentation_hdr.load(std::memory_order_relaxed);
}

bool Presenter::HdrSwapchainEverUsed() const noexcept {
	return m_impl->hdr_ever.load();
}

WindowContext::WindowContext() = default;

} // namespace Libs::Graphics
