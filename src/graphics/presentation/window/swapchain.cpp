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
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/fallbacks.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/presentation/gameMenu.h"
#include "graphics/presentation/openxrHeadset.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/presenter.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/presentation/window/directPresent.h"
#include "graphics/presentation/window/frameGen.h"
#include "graphics/presentation/postFx.h"
#include "graphics/presentation/window/postFxPass.h"
#include "graphics/presentation/window/windowInternal.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/window/makoVariant.h"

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
#include <sys/stat.h>
#include <unistd.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <vulkan/vk_platform.h>

// IWYU pragma: no_include <intrin.h>

namespace Libs::Graphics {

namespace MakoSwitches = Picture::Control::Mako;

std::atomic<bool> g_presentation_hdr {false}; // (PresentationHdr: the last swapchain made is HDR10)

struct Presenter::Frame {
	VulkanImage   image;
	vk::ImageView view         = nullptr;
	uint64_t      present_tick = 0;
	uint64_t      last_acquire = 0; // the pool's acquisition count when this frame was last handed out
	bool          busy         = false;
	uint32_t      source_flags = 0;
	bool          blank        = false;
	uint64_t      fg_boundary  = 0; // frame generation: the boundary whose guides are this frame's (SetFrameGuides)
	// Changes each time the frame leaves the pool: tells a prepared frame from a later one in the same object.
	uint64_t      serial       = 0;

	[[nodiscard]] bool IsHdr() const { return (source_flags & 4u) != 0; }
	[[nodiscard]] bool IsLinear() const { return (source_flags & 8u) != 0; }
	void Configure(GraphicContext& graphics, vk::Extent2D extent, vk::Format format);
	void Transit(vk::CommandBuffer command, vk::ImageLayout layout, vk::AccessFlags2 access);
	void CopyFrom(CommandBuffer& command, Image& source);
	// KYTY_PRESENT_DIRECT_DETILE: the frame's pixels from a linear buffer (TextureCache::DetileVideoOut).
	void UploadFrom(CommandBuffer& command, const TextureCache::VideoOutUpload& upload);
	// KYTY_PRESENT_TILED_IMPORT: the frame's pixels copied from the display buffer imported as a tiled image.
	void CopyFromTiled(CommandBuffer& command, vk::Image source, vk::Extent2D extent, bool fresh);
	// KYTY_PRESENT_DCC_IMPORT: the frame's pixels copied from the display buffer imported with its DCC.
	void CopyFromDcc(CommandBuffer& command, vk::Image source, vk::Extent2D extent, uint32_t queue_family);
	void Clear(CommandBuffer& command, const vk::ClearColorValue& color);
};

// KYTY_FRAMEPOOL_GROW=1 (from superkeka's dev, e642d23b, txjc #58): Acquire takes the free frame whose presentation
// is the oldest, and while that presentation is still on the GPU it allocates another frame (up to kGrowCap in the
// pool) instead of waiting for it. Off by default on the bc250 line until measured on its titles; off, Acquire takes
// the first compatible free frame and waits for its presentation, and the pool grows only when no frame is free.
static bool FramePoolGrowEnabled() {
	static const bool enabled = [] {
		const char* v = std::getenv("KYTY_FRAMEPOOL_GROW");
		return v != nullptr && v[0] == '1' && v[1] == '\0';
	}();
	return enabled;
}

class FramePool final {
public:
	FramePool(WindowContext& window, CommandScheduler& scheduler)
	    : m_window(window), m_scheduler(scheduler) {}
	~FramePool() {
		m_scheduler.Wait(m_scheduler.CurrentTick() - 1);
		for (auto& frame: m_frames) {
			m_window.graphic_ctx.device.destroyImageView(frame->view, nullptr);
			if (frame->image.image != nullptr) {
				m_window.graphic_ctx.DeleteImage(frame->image);
			}
		}
	}
	KYTY_CLASS_NO_COPY(FramePool);

	void Initialize(uint32_t count, vk::Format format) {
		Common::LockGuard lock(m_mutex);
		m_format = format;
		m_frames.reserve(count);
		m_free.reserve(count);
		for (uint32_t i = 0; i < count; i++) {
			auto frame = std::make_unique<Presenter::Frame>();
			m_free.push_back(frame.get());
			m_frames.push_back(std::move(frame));
		}
	}

	void SetFormat(vk::Format format) {
		Common::LockGuard lock(m_mutex);
		m_format = format;
	}

	vk::Format GetFormat() {
		Common::LockGuard lock(m_mutex);
		return m_format;
	}

	Presenter::Frame* Acquire(vk::Extent2D extent, vk::Format format) {
		m_mutex.Lock();
		std::vector<Presenter::Frame*>::iterator chosen;
		if (FramePoolGrowEnabled()) {
			// Prefer the oldest compatible free frame (smallest present_tick) so GuestGpu reuses a
			// frame whose presentation already completed rather than stalling behind PresentThread.
			auto pick_oldest = [&](bool only_compatible) {
				auto best = m_free.end();
				for (auto it = m_free.begin(); it != m_free.end(); ++it) {
					const auto* f = *it;
					if (only_compatible &&
					    (f->image.extent.width != extent.width ||
					     f->image.extent.height != extent.height || f->image.format != format)) {
						continue;
					}
					if (best == m_free.end() || f->present_tick < (*best)->present_tick) {
						best = it;
					}
				}
				return best;
			};
			chosen = pick_oldest(true);
			if (chosen == m_free.end()) {
				chosen = pick_oldest(false);
			}
			// If every free frame's presentation is still in flight on the GPU, allocate another frame
			// (up to kGrowCap) instead of blocking GuestGpu for 16-50 ms on m_scheduler.Wait.
			if (chosen != m_free.end() && !m_scheduler.IsFree((*chosen)->present_tick) &&
			    m_frames.size() < kGrowCap) {
				chosen = m_free.end();
			}
			if (chosen == m_free.end()) {
				auto frame = std::make_unique<Presenter::Frame>();
				m_free.push_back(frame.get());
				m_frames.push_back(std::move(frame));
				chosen = std::prev(m_free.end());
			}
		} else {
			// A synchronized flip may need more frames than the swapchain has images.
			// Queue capacity bounds growth; waiting here can prevent its master from recording.
			if (m_free.empty()) {
				auto frame = std::make_unique<Presenter::Frame>();
				m_free.push_back(frame.get());
				m_frames.push_back(std::move(frame));
			}
			chosen = std::ranges::find_if(m_free, [&](const auto* frame) {
				return frame->image.extent.width == extent.width &&
				       frame->image.extent.height == extent.height && frame->image.format == format;
			});
			if (chosen == m_free.end()) {
				chosen = std::prev(m_free.end()); // none compatible: the last free frame, reconfigured by its user
			}
		}
		auto* frame = *chosen;
		*chosen     = m_free.back();
		m_free.pop_back();
		frame->busy         = true;
		frame->last_acquire = ++m_acquisitions;
		frame->serial       = ++m_serial;
		// Idle frames of another size or format (the startup's blank frames in the swapchain's format, a mode the
		// title left) give their image back after ~2 s unused: each is a whole frame of GPU memory, which is RAM here.
		std::vector<Presenter::Frame*> stale;
		for (auto* f: m_free) {
			if (f->image.image != nullptr && m_acquisitions - f->last_acquire > 120 &&
			    (f->image.format != format || f->image.extent.width != extent.width || f->image.extent.height != extent.height) &&
			    m_scheduler.IsFree(f->present_tick)) {
				stale.push_back(f);
			}
		}
		for (auto* f: stale) {
			std::fprintf(stderr, "presenter: idle %ux%u frame (format %d) freed\n", f->image.extent.width, f->image.extent.height,
			             static_cast<int>(f->image.format));
			m_window.graphic_ctx.device.destroyImageView(f->view, nullptr);
			f->view = nullptr;
			m_window.graphic_ctx.DeleteImage(f->image); // (image.image null: the next Configure recreates it)
		}
		m_mutex.Unlock();

		m_scheduler.Wait(frame->present_tick);
		return frame;
	}

	void Release(Presenter::Frame* frame) {
		Common::LockGuard lock(m_mutex);
		if (!frame->busy) {
			EXIT("prepared frame was released twice\n");
		}
		frame->busy = false;
		m_free.push_back(frame);
	}

private:
	// With KYTY_FRAMEPOOL_GROW, the pool grows past a free frame still being presented only up to this many frames;
	// beyond it Acquire waits for that presentation, as it always does with the setting off.
	static constexpr size_t kGrowCap = 5;

	WindowContext&                                 m_window;
	CommandScheduler&                              m_scheduler;
	Common::Mutex                                  m_mutex;
	std::vector<std::unique_ptr<Presenter::Frame>> m_frames;
	std::vector<Presenter::Frame*>                 m_free;
	vk::Format                                     m_format = vk::Format::eUndefined;
	uint64_t                                       m_acquisitions = 0;
	uint64_t                                       m_serial       = 0;
};

void Presenter::Frame::Configure(GraphicContext& graphics, vk::Extent2D extent, vk::Format format) {
	if (extent.width == 0 || extent.height == 0 || format == vk::Format::eUndefined) {
		EXIT("unsupported prepared frame, extent=%ux%u format=%d\n", extent.width, extent.height,
		     static_cast<int>(format));
	}
	auto&      dst     = image;
	const auto features = graphics.GetFormatProperties(format).optimalTilingFeatures;
	// While frame generation is on every frame can be its output (a storage image); real frames keep the
	// usage too, so the pool does not reallocate between the two.
	const bool storage    = FrameGen::Enabled() && static_cast<bool>(features & vk::FormatFeatureFlagBits::eStorageImage);
	const bool compatible = dst.image != nullptr && dst.extent.width == extent.width &&
	                        dst.extent.height == extent.height && dst.format == format &&
	                        (!storage || static_cast<bool>(dst.usage & vk::ImageUsageFlagBits::eStorage));
	if (compatible) {
		return;
	}

	const auto required =
	    vk::FormatFeatureFlagBits::eBlitSrc | vk::FormatFeatureFlagBits::eSampledImageFilterLinear |
	    vk::FormatFeatureFlagBits::eSampledImage | vk::FormatFeatureFlagBits::eTransferSrc |
	    vk::FormatFeatureFlagBits::eTransferDst;
	if ((features & required) != required) {
		EXIT("prepared presentation format lacks optimal blit support: format=%d features=0x%x\n",
		     static_cast<int>(format), static_cast<vk::FormatFeatureFlags::MaskType>(features));
	}

	if (dst.image != nullptr) {
		graphics.device.destroyImageView(view, nullptr);
		view = nullptr;
		graphics.DeleteImage(dst);
	}

	vk::ImageCreateInfo create {};
	create.sType         = vk::StructureType::eImageCreateInfo;
	create.imageType     = vk::ImageType::e2D;
	create.extent        = {extent.width, extent.height, 1};
	create.mipLevels     = 1;
	create.arrayLayers   = 1;
	create.format        = format;
	create.tiling        = vk::ImageTiling::eOptimal;
	create.initialLayout = vk::ImageLayout::eUndefined;
	create.usage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst |
	               vk::ImageUsageFlagBits::eSampled;
	if (storage) {
		create.usage |= vk::ImageUsageFlagBits::eStorage;
	}
	create.sharingMode = vk::SharingMode::eExclusive;
	create.samples     = vk::SampleCountFlagBits::e1;
	if (!graphics.CreateImage(create, dst)) {
		EXIT("failed to allocate prepared presentation image, extent=%ux%u format=%d\n",
		     extent.width, extent.height, static_cast<int>(format));
	}
}

void Presenter::Frame::Transit(vk::CommandBuffer command, vk::ImageLayout layout,
                               vk::AccessFlags2 access) {
	const auto     stage  = access == vk::AccessFlagBits2::eTransferRead ||
	                                access == vk::AccessFlagBits2::eTransferWrite
	                            ? vk::PipelineStageFlagBits2::eTransfer
	                            : vk::PipelineStageFlagBits2::eAllCommands;
	constexpr auto writes = vk::AccessFlagBits2::eTransferWrite |
	                        vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eMemoryWrite;
	if (image.state.layout == layout && image.state.access_mask == access &&
	    !static_cast<bool>(image.state.access_mask & writes)) {
		return;
	}
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask                    = image.state.pl_stage;
	barrier.srcAccessMask                   = image.state.access_mask;
	barrier.dstStageMask                    = stage;
	barrier.dstAccessMask                   = access;
	barrier.oldLayout                       = image.state.layout;
	barrier.newLayout                       = layout;
	barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	barrier.image                           = image.image;
	barrier.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
	barrier.subresourceRange.baseMipLevel   = 0;
	barrier.subresourceRange.levelCount     = VK_REMAINING_MIP_LEVELS;
	barrier.subresourceRange.baseArrayLayer = 0;
	barrier.subresourceRange.layerCount     = VK_REMAINING_ARRAY_LAYERS;
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
	image.state = {stage, access, layout};
}

void Presenter::Frame::CopyFrom(CommandBuffer& command_buffer, Image& source) {
	command_buffer.EndRendering();
	auto command = command_buffer.Handle();
	source.Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead, {},
	               command);
	Transit(command, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
	vk::ImageCopy copy {};
	copy.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, source.backing.layers};
	copy.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, image.layers};
	copy.extent         = {std::min(source.backing.extent.width, image.extent.width),
	                       std::min(source.backing.extent.height, image.extent.height), 1};
	EXIT_IF(copy.srcSubresource.layerCount != copy.dstSubresource.layerCount);
	if (source.backing.format == vk::Format::eA2R10G10B10UnormPack32 && image.format == vk::Format::eA2B10G10R10UnormPack32) {
		vk::ImageBlit blit {};
		blit.srcSubresource = copy.srcSubresource;
		blit.dstSubresource = copy.dstSubresource;
		blit.srcOffsets[1] = vk::Offset3D {static_cast<int32_t>(copy.extent.width), static_cast<int32_t>(copy.extent.height), 1};
		blit.dstOffsets[1] = blit.srcOffsets[1];
		command.blitImage(source.backing.image, vk::ImageLayout::eTransferSrcOptimal, image.image,
		                  vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eNearest);
	} else {
		command.copyImage(source.backing.image, vk::ImageLayout::eTransferSrcOptimal, image.image,
		                  vk::ImageLayout::eTransferDstOptimal, copy);
	}
}

void Presenter::Frame::UploadFrom(CommandBuffer& command_buffer, const TextureCache::VideoOutUpload& upload) {
	command_buffer.EndRendering();
	auto                     command = command_buffer.Handle();
	vk::BufferMemoryBarrier2 source {};
	source.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
	source.srcAccessMask       = vk::AccessFlagBits2::eMemoryWrite;
	source.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
	source.dstAccessMask       = vk::AccessFlagBits2::eTransferRead;
	source.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	source.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	source.buffer              = upload.buffer;
	source.offset              = upload.offset;
	source.size                = upload.size;
	vk::DependencyInfo dependency {};
	dependency.bufferMemoryBarrierCount = 1;
	dependency.pBufferMemoryBarriers    = &source;
	command.pipelineBarrier2(dependency);
	Transit(command, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
	command.copyBufferToImage(upload.buffer, image.image, vk::ImageLayout::eTransferDstOptimal,
	                          static_cast<uint32_t>(upload.copies.size()), upload.copies.data());
	// The scratch buffer is reused by the next detile: its read here ends before any later write to it.
	source.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
	source.srcAccessMask = vk::AccessFlagBits2::eTransferRead;
	source.dstStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
	source.dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
	command.pipelineBarrier2(dependency);
}

void Presenter::Frame::CopyFromTiled(CommandBuffer& command_buffer, vk::Image source, vk::Extent2D extent, bool fresh) {
	command_buffer.EndRendering();
	auto command = command_buffer.Handle();
	// The title's GPU wrote the buffer outside this device (ordered by the kernel's implicit sync on the dma-buf, as
	// the buffer import of DIRECT_DETILE is): make those writes visible to the copy. The image stays in GENERAL; a
	// new import starts from UNDEFINED once (no compression metadata with this modifier, so nothing is discarded).
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
	barrier.srcAccessMask       = vk::AccessFlagBits2::eMemoryWrite;
	barrier.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
	barrier.dstAccessMask       = vk::AccessFlagBits2::eTransferRead;
	barrier.oldLayout           = fresh ? vk::ImageLayout::eUndefined : vk::ImageLayout::eGeneral;
	barrier.newLayout           = vk::ImageLayout::eGeneral;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image               = source;
	barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
	Transit(command, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
	vk::ImageCopy copy {};
	copy.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	copy.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	copy.extent         = {std::min(extent.width, image.extent.width), std::min(extent.height, image.extent.height), 1};
	command.copyImage(source, vk::ImageLayout::eGeneral, image.image, vk::ImageLayout::eTransferDstOptimal, copy);
}

void Presenter::Frame::CopyFromDcc(CommandBuffer& command_buffer, vk::Image source, vk::Extent2D extent, uint32_t queue_family) {
	command_buffer.EndRendering();
	auto command = command_buffer.Handle();
	// The title's GPU writes the buffer and its metadata outside this device: acquired from the external owner each
	// time, contents kept (GENERAL, never UNDEFINED); the texture unit decompresses on the copy's read.
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
	barrier.srcAccessMask       = vk::AccessFlagBits2::eMemoryWrite;
	barrier.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
	barrier.dstAccessMask       = vk::AccessFlagBits2::eTransferRead;
	barrier.oldLayout           = vk::ImageLayout::eGeneral;
	barrier.newLayout           = vk::ImageLayout::eGeneral;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
	barrier.dstQueueFamilyIndex = queue_family;
	barrier.image               = source;
	barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
	Transit(command, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
	vk::ImageCopy copy {};
	copy.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	copy.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	copy.extent         = {std::min(extent.width, image.extent.width), std::min(extent.height, image.extent.height), 1};
	command.copyImage(source, vk::ImageLayout::eGeneral, image.image, vk::ImageLayout::eTransferDstOptimal, copy);
}

void Presenter::Frame::Clear(CommandBuffer& command_buffer, const vk::ClearColorValue& color) {
	command_buffer.EndRendering();
	auto command = command_buffer.Handle();
	Transit(command, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
	const vk::ImageSubresourceRange range {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	command.clearColorImage(image.image, vk::ImageLayout::eTransferDstOptimal, &color, 1, &range);
}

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
	void     RecordPresentCommands(CommandBuffer& command, Presenter::Frame* source,
	                               const Presenter::Layer& overlay, bool draw_system_overlay);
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
	uint32_t                       m_image_index         = 0;
	uint32_t                       m_frame_index         = 0;
	// The next acquisition's semaphore: images drawn ahead keep theirs until they are presented.
	uint32_t                       m_next_sync           = 0;
	// Image count of a released swapchain whose overlay objects were kept (0: none kept).
	uint32_t                       m_kept_image_count    = 0;
};

struct Presenter::Impl {
	explicit Impl(WindowContext& owner)
	    : renderer(*owner.render_context), window(owner), swapchain(owner),
	      present_scheduler(renderer, owner.graphic_ctx), frames(owner, present_scheduler) {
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

	Image& ResolveSurface(const ImageInfo& info) {
		TextureCache::ImageDesc desc {};
		desc.info                  = info;
		desc.view_info.format      = info.pixel_format;
		desc.view_info.type        = vk::ImageViewType::e2D;
		desc.view_info.aspect      = vk::ImageAspectFlagBits::eColor;
		desc.view_info.base_level  = 0;
		desc.view_info.level_count = 1;
		desc.view_info.base_layer  = 0;
		desc.view_info.layer_count = 1;
		desc.view_info.usage       = vk::ImageUsageFlagBits::eTransferSrc;
		desc.type                  = TextureCache::BindingType::VideoOut;

		auto&      cache      = renderer.GetTextureCache();
		const auto image_id   = cache.FindImage(desc);
		auto&      image      = cache.GetImage(image_id);
		image.usage.video_out = true;
		cache.UpdateImage(image_id);
		return image;
	}
	void Present();

	// Frame generation 2x (window/frameGen.h): a flip shows the generated frame and leaves its real frame
	// here for the next VideoOut tick (PresentPendingReal), one vblank later.
	bool TryFrameGen(Frame& real);
	bool TryMakoFrameGen(Frame& real);
	void NewMako() { // a new generator gets its own try
		namespace Mako = Picture::FrameGen::Mako;
		if (MakoSwitches::LocalSelected()) {
			mako = Mako::MakeRuntime(window.graphic_ctx, present_scheduler, MakoSwitches::ReadRuntimeSettings());
		} else {
			auto settings    = MakoSwitches::ReadProgramSettings();
			settings.host    = MakoModel::HostPath();
			settings.package = MakoModel::HostPackage();
			mako             = Mako::MakeProgram(window.graphic_ctx, present_scheduler, std::move(settings));
		}
		if (mako_fail_told) Picture::Control::ClearFallback("framegen");
		mako_fail_told = false;
	}
	// (inventory C6/C7: MAKO FG is off until the variant or the setting changes; the generator logs the cause)
	void MakoFailed() {
		if (mako_fail_told) return;
		mako_fail_told = true;
		Picture::Control::ReportFallback("framegen", NativeUpscaler::FrameGenName(NativeUpscaler::FrameGen()), "Off", "it could not start");
	}
	void EnsureView(Frame& frame);
	bool PresentPendingReal();
	// Dynamic frame generation (FrameGen::Dynamic): real frames are queued as they arrive, on vblank ticks; each tick
	// shows the content of `tick - (M - 1)`, M the longest recent gap between real frames in ticks: a real frame
	// when one is there, else one generated at that point between the two around it. 60 real frames a second
	// (M = 1) show as they come; 30 (M = 2) is 2x; 20 (M = 3) 3x; 45 fills every third vblank.
	struct FgReal {
		Frame*                  frame = nullptr;
		uint64_t                tick  = 0;
		bool                    guides_ok = false;
		NativeUpscaler::FgFrame guides {};
		double                  time = 0; // its content time in ticks, a fraction (DynSmooth: EnqueueDynamic)
	};
	bool EnqueueDynamic(Frame& real);
	bool DynamicTick();
	void FlushDynamic();
	void ShowFrame(Frame* f); // makes `f` the main layer and presents it
	void Unref(Frame* f);     // back to the pool unless queued or shown
	bool Queued(const Frame* f) const {
		for (const auto& r: fg_reals) {
			if (r.frame == f) return true;
		}
		return false;
	}
	void DropPendingReal() {
		if (fg_real != nullptr) {
			frames.Release(fg_real);
			fg_real = nullptr;
		}
	}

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
	// MAKO FG's paced 2x with KYTY_MAKO_FG_DRAW_AHEAD=1: the real frame's swapchain image, drawn right after the
	// generated frame was presented (see TryMakoFrameGen).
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
	uint64_t Draw(Frame* main, bool overlay_wanted, bool again);

	RenderContext&        renderer;
	WindowContext&        window;
	Swapchain             swapchain;
	CommandScheduler      present_scheduler;
	FramePool             frames;
	Common::Mutex         present_mutex;
	std::array<Layer, 2>  layers {};
	std::deque<Ahead>     ahead; // oldest first; every frame in it is shown before those in `wanted`
	std::deque<Wanted>    wanted; // oldest first
	std::atomic<uint64_t> presented_overlay_revision {0};
	// Direct flips completed as FLIP since the last Vulkan present.
	std::atomic<uint32_t> direct_streak {0};
	std::atomic_bool      hdr_ever {false};
	std::unique_ptr<FrameGen::Generator> fg;
	std::unique_ptr<Picture::FrameGen::Mako::Generator> mako; // KYTY_FRAMEGEN=mako (one at a time with fg)
	uint32_t                                 mako_epoch     = 0;     // MakoVariant::Epoch() `mako` was made at
	bool                                     mako_fail_told = false; // its failure was reported (once per generator)
	Frame*                               fg_real = nullptr;
	std::deque<FgReal>                   fg_reals;            // dynamic: arrived real frames, the newest last
	std::deque<uint64_t>                 fg_gaps;             // their recent arrival gaps, in ticks
	uint64_t                             fg_tick   = 0;       // DynamicTick count
	// The dynamic cadence's content clock (DynSmooth): when the last tick was and how long a tick is, the real frames'
	// interval and last arrival in ticks, the latency each recent frame needed, and the latency in use (ticks).
	double             dyn_tick_t = 0, dyn_period = 0, dyn_interval = 0, dyn_prev_raw = 0, dyn_latency = 1.0;
	std::deque<double> dyn_need;
	double             dyn_shown = 0; // the content time on screen (the pacing log's C line)
	const Frame*                         fg_pair_a = nullptr; // the pair the generator holds (last Advance)
	const Frame*                         fg_pair_b = nullptr;
	bool                                 fg_was_dynamic = false;
	// A flip frame generation could not pair (no guides yet, a history reset): shown again at the next tick
	// all the same, so the title keeps the 2x cadence (half the refresh rate) and stays paired from then on.
	bool                                 fg_repeat = false;
	// MAKO FG pacing (MakoSwitches::Paced): fg_real waits fg_real_wait seconds (0: not paced) from the moment the
	// generated frame shown ahead of it is done on the GPU (fg_gen_tick free, seen at fg_gen_ready), so both reach the
	// screen about half a real-frame interval apart; mako_interval is that interval, smoothed.
	double                               fg_real_wait = 0;
	double                               fg_gen_ready = 0;
	uint64_t                             fg_gen_tick  = 0;
	double                               mako_interval = 0;
	double                               mako_last_real = 0;
	// Pace mode 2: when the current flip came (fg_flip_t) and the generated frame's latency from its flip to done on
	// the GPU, smoothed (mako_latency). The real frame goes midway between this generated frame (done at fg_gen_ready)
	// and the next one, predicted at fg_flip_t + mako_interval + mako_latency.
	double                               fg_flip_t    = 0;
	double                               mako_latency = 0;
	// KYTY_MAKO_FG_PACE_LEAD=1: how much earlier than its time the real frame is asked for, so that Present() has
	// returned at that time (wake-up and Present() itself); smoothed from each paced real frame, 0..2 ms.
	double                               mako_lead    = 0;
	// The real frame's shortest wait behind the generated one: the display's shortest frame plus 0.1 ms (so the
	// generated frame is never cut to less than a refresh), from Vrr::Timing::min_frame; 8.4 ms until it is known.
	double                               mako_min_wait = 0.0084;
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
		const auto start = Picture::Control::ParseFallbacks(std::getenv("KYTY_FALLBACKS"));
		if (Config::HdrEnabled()) {
			Picture::Control::ReportFallback("hdr", "HDR", "SDR", "Kyty could not reach Steam's HDR output");
		} else if (std::none_of(start.begin(), start.end(), [](const auto& f) { return f.row == "hdr"; })) {
			Picture::Control::ReportFallback("hdr", "HDR", "SDR", "HDR was off when the game started");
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
		Picture::Control::ReportFallback("present_mode", asked, "FIFO", "the screen does not support " + asked);         // (G47 E4)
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
	DestroyOverlayObjects();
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
	                       frame.source_flags | (layer.bus == 0 ? 16u : 0u);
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
			m_postfx->Record(vk_command, source->view, {source->image.extent.width, source->image.extent.height},
			                 (source->source_flags & 4u) != 0, m_image_views[m_image_index], m_format, m_extent, game_rect);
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
		to_present.dstAccessMask = vk::AccessFlagBits::eMemoryRead;
		to_present.newLayout     = vk::ImageLayout::ePresentSrcKHR;
		vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
		                           vk::PipelineStageFlagBits::eAllCommands,
		                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0, nullptr, 1,
		                           &to_present);
	}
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
	{
		Common::LockGuard lock(m_window.graphic_ctx.queue_mutex);
		result = m_window.graphic_ctx.queue.presentKHR(&present);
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

// KYTY_PRESENT_GPU_TIMES=1 (diagnostic, read once; off by default): GPU timestamps around Kyty's presentation passes.
// Job 1 (PrepareFrame, the flip's frame at its EOP interrupt; KYTY_PRESENT_DIRECT_DETILE path only): before the detile,
// after it, after the copy into the frame image. Job 2 (Draw, at the vblank): its start, before RecordPresentCommands
// (after the system overlay's preparation), after it. Each record's 3 timestamps are read without waiting 16 records
// later; every 600 job-1 records the p50/p90 of each part, and the time on the GPU from the end of job 1 to the start of
// job 2, go to stderr. A fixed pool of 2 x 32 records x 3 timestamps; nothing else changes.
// KYTY_PRESENT_TILED_IMPORT=1 (read once; on by default since 2026-12-17, =0 off; needs VK_EXT_image_drm_format_modifier, enabled at device
// creation only with this switch): native primary mode, a flip's display buffer in the PS5's render-target layout
// (TileMode::kRenderTarget, 4 bytes a pixel, single dma-buf piece, no compression or colour transform) is imported as
// a Vulkan image with the matching DRM format modifier (AMD GFX10 SW_64KB_R_X, PIPE_XOR_BITS 4, no DCC: the one
// directPresent.cpp shows display buffers with) and copied into the frame in one pass: no detile into scratch and no
// copy of the scratch. Anything not eligible, or an import that fails, takes the DIRECT_DETILE / texture-cache path.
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
	vk::Image ForPresent(GraphicContext& ctx, CommandScheduler& scheduler, const ImageInfo& info, vk::Format format,
	                     NativeGpu::NativeDisplayDcc* out) {
		std::lock_guard lock(m_mutex);
		if (m_off) return nullptr;
		NativeGpu::NativeDisplayDcc d;
		if (!NativeGpu::ShadowDisplayDccOf(info.data.address, &d)) return Once(0, "the flip is not taken from a plain copy"), nullptr;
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
	           const TextureCache::VideoOutUpload& upload) {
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
		buffer.EndRendering();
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
		barriers[0].dstQueueFamilyIndex = ctx.queue_family;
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

class PresentGpuTimes {
public:
	static PresentGpuTimes& Get() {
		static PresentGpuTimes t;
		return t;
	}
	static bool On() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_PRESENT_GPU_TIMES");
			return v != nullptr && v[0] == '1' && v[1] == '\0';
		}();
		return on;
	}
	// A record of job `job` (0: job 1, 1: job 2, 2: FSR 3 frame generation's command buffer, fixed 2x) starts in `cmd`
	// (outside a render pass); returns its first query.
	uint32_t Begin(const GraphicContext& ctx, vk::CommandBuffer cmd, int job) {
		std::lock_guard lock(m_mutex);
		if (!m_pool) {
			if (m_failed) return kNone;
			vk::QueryPoolCreateInfo info {};
			info.queryType  = vk::QueryType::eTimestamp;
			info.queryCount = kQueries;
			if (ctx.device.createQueryPool(&info, nullptr, &m_pool) != vk::Result::eSuccess) {
				m_failed = true;
				std::fprintf(stderr, "presenter: KYTY_PRESENT_GPU_TIMES: no query pool, off\n");
				return kNone;
			}
			m_device = ctx.device;
			m_tick_ns = ctx.physical_device_properties.limits.timestampPeriod;
			std::fprintf(stderr, "presenter: KYTY_PRESENT_GPU_TIMES: on (tick %.2f ns)\n", m_tick_ns);
		}
		const uint64_t n    = m_next[job]++;
		const uint32_t base = (static_cast<uint32_t>(job) * kRecords + static_cast<uint32_t>(n % kRecords)) * 3u;
		if (n >= kLag) Collect(job, (static_cast<uint32_t>(job) * kRecords + static_cast<uint32_t>((n - kLag) % kRecords)) * 3u);
		cmd.resetQueryPool(m_pool, base, 3);
		cmd.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_pool, base);
		return base;
	}
	void Mark(vk::CommandBuffer cmd, uint32_t base, uint32_t i) {
		if (base == kNone) return;
		cmd.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_pool, base + i);
	}
	static constexpr uint32_t kNone = ~0u;

private:
	static constexpr uint32_t kRecords = 32;
	static constexpr uint64_t kLag     = 16;
	static constexpr uint32_t kQueries = 3 * kRecords * 3;
	static constexpr size_t   kStats   = 600;

	// Under m_mutex: a record written kLag records ago (normally long done; not available yet: skipped).
	void Collect(int job, uint32_t base) {
		uint64_t r[6] {}; // value, availability x 3
		const auto res = m_device.getQueryPoolResults(m_pool, base, 3, sizeof(r), r, 2 * sizeof(uint64_t),
		                                              vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability);
		if (res != vk::Result::eSuccess || r[1] == 0 || r[3] == 0 || r[5] == 0 || r[2] < r[0] || r[4] < r[2]) {
			m_skipped++;
			return;
		}
		const double t0 = static_cast<double>(r[0]), t1 = static_cast<double>(r[2]), t2 = static_cast<double>(r[4]);
		auto ms = [&](double a, double b) { return (b - a) * m_tick_ns * 1e-6; };
		if (job == 0) {
			m_v[0].push_back(ms(t0, t1)); // detile
			m_v[1].push_back(ms(t1, t2)); // copy into the frame image
			m_j1_end[m_j1_n++ % 128] = r[4];
		} else if (job == 2) {
			m_v[5].push_back(ms(t0, t1)); // frame generation's inputs: guides, HUD-less frame, optical flow's copy (Begin)
			m_v[6].push_back(ms(t1, t2)); // frame generation's interpolation: FSR prepare, optical flow, interpolation (Record)
		} else {
			m_v[2].push_back(ms(t0, t1)); // job 2 start to the present pass (overlay preparation, barriers)
			m_v[3].push_back(ms(t1, t2)); // RecordPresentCommands' work (blit into the swapchain image, overlay)
			uint64_t best = 0; // the latest job-1 end before this job 2 started
			for (uint64_t i = 0; i < std::min<uint64_t>(m_j1_n, 128); i++) {
				if (m_j1_end[i] <= r[0] && m_j1_end[i] > best) best = m_j1_end[i];
			}
			if (best != 0 && ms(static_cast<double>(best), t0) < 50.0) m_v[4].push_back(ms(static_cast<double>(best), t0));
		}
		if (m_v[0].size() >= kStats || m_v[5].size() >= kStats) Report();
	}
	void Report() {
		static const char* names[7] = {"job 1 detile", "job 1 copy into the frame", "job 2 before the pass",
		                               "job 2 present pass", "job 1 end to job 2 start (GPU)", "frame generation inputs",
		                               "frame generation interpolation"};
		std::string line = "presenter: KYTY_PRESENT_GPU_TIMES (ms, p50/p90/mean):";
		for (int i = 0; i < 7; i++) {
			auto& v = m_v[i];
			if (v.empty()) continue;
			std::sort(v.begin(), v.end());
			double sum = 0;
			for (double x: v) sum += x;
			char buf[128];
			std::snprintf(buf, sizeof(buf), " %s %.3f/%.3f/%.3f (n %zu);", names[i], v[v.size() / 2], v[v.size() * 9 / 10],
			              sum / static_cast<double>(v.size()), v.size());
			line += buf;
			v.clear();
		}
		std::fprintf(stderr, "%s skipped %llu\n", line.c_str(), static_cast<unsigned long long>(m_skipped));
		m_skipped = 0;
	}

	std::mutex          m_mutex;
	vk::Device          m_device = nullptr;
	vk::QueryPool       m_pool   = nullptr;
	bool                m_failed = false;
	double              m_tick_ns = 1.0;
	uint64_t            m_next[3] {};
	uint64_t            m_skipped = 0;
	std::vector<double> m_v[7];
	uint64_t            m_j1_end[128] {};
	uint64_t            m_j1_n = 0;
};

Presenter::Presenter(WindowContext& window): m_impl(std::make_unique<Impl>(window)) {}

Presenter::~Presenter() = default;

Presenter::Frame& Presenter::PrepareFrame(CommandBuffer& buffer, const ImageInfo& info,
                                          uint64_t video_out_format, bool headset) {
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
	// KYTY_PRESENT_DCC_IMPORT: the title's DCC display buffer through RADV's DCC import, one copy into the frame (=1);
	// =2 imports only (control).
	if (!headset && same_bits && PresentDccImport() != 0 && NativeGpu::ShadowShowsNativeFrames()) {
		const auto copy_format = info.pixel_format == vk::Format::eR8G8B8A8Srgb   ? vk::Format::eR8G8B8A8Unorm
		                         : info.pixel_format == vk::Format::eB8G8R8A8Srgb ? vk::Format::eB8G8R8A8Unorm
		                                                                           : info.pixel_format;
		NativeGpu::NativeDisplayDcc d;
		const auto source = GetDccCompare().ForPresent(m_impl->window.graphic_ctx, m_impl->renderer.GetCommandScheduler(), info,
		                                               copy_format, &d);
		if (source && PresentDccImport() == 1) {
			uint32_t ts = PresentGpuTimes::kNone;
			if (PresentGpuTimes::On()) {
				buffer.EndRendering();
				ts = PresentGpuTimes::Get().Begin(m_impl->window.graphic_ctx, buffer.Handle(), 0);
			}
			frame->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, frame_format);
			frame->CopyFromDcc(buffer, source, {info.extent.width, info.extent.height}, m_impl->window.graphic_ctx.queue_family);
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
				const uint64_t dropped = m_impl->renderer.GetTextureCache().ForgetDmabufs(released);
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
				buffer.EndRendering();
				ts = PresentGpuTimes::Get().Begin(m_impl->window.graphic_ctx, buffer.Handle(), 0);
			}
			frame->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, frame_format);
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
	// Only frames the native GPU rendered: elsewhere the texture-cache image holds what Kyty drew, not guest memory.
	if (!headset && same_bits && PresentDirectDetile() && NativeGpu::ShadowShowsNativeFrames()) {
		TextureCache::VideoOutUpload upload;
		static std::atomic<bool> told_on {false};
		static std::atomic<bool> told_off {false};
		uint32_t ts = PresentGpuTimes::kNone;
		if (PresentGpuTimes::On()) {
			buffer.EndRendering(); // a query reset is not allowed inside rendering; the detile ends it anyway
			ts = PresentGpuTimes::Get().Begin(m_impl->window.graphic_ctx, buffer.Handle(), 0);
		}
		if (m_impl->renderer.GetTextureCache().DetileVideoOut(info, &upload)) {
			PresentGpuTimes::Get().Mark(buffer.Handle(), ts, 1);
			frame->Configure(m_impl->window.graphic_ctx, {info.extent.width, info.extent.height}, frame_format);
			frame->UploadFrom(buffer, upload);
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
				std::fprintf(stderr, "presenter: KYTY_PRESENT_DIRECT_DETILE: %ux%u display buffer (format %d, tile mode %d) "
				             "detiled straight into the frame, %zu copies\n", info.extent.width, info.extent.height,
				             static_cast<int>(info.pixel_format), static_cast<int>(info.tile_mode), upload.copies.size());
			}
			return *frame;
		}
		if (!told_off.exchange(true)) {
			std::fprintf(stderr, "presenter: KYTY_PRESENT_DIRECT_DETILE: %ux%u display buffer (format %d) takes the "
			             "texture-cache path\n", info.extent.width, info.extent.height, static_cast<int>(info.pixel_format));
		}
	}
	auto&             image = m_impl->ResolveSurface(info);
	if (image.backing.format == vk::Format::eUndefined) {
		EXIT("unsupported presentation source, image=%p\n", static_cast<const void*>(&image));
	}
	frame->Configure(m_impl->window.graphic_ctx,
	                 {image.backing.extent.width, image.backing.extent.height}, frame_format);
	frame->CopyFrom(buffer, image);
	if (headset) {
		// The frame holds the raw display-encoded pixels the headset needs.
		frame->Transit(buffer.Handle(), vk::ImageLayout::eTransferSrcOptimal,
		               vk::AccessFlagBits2::eTransferRead);
		Vr::OpenXrQueueEyeSource(buffer, frame->image);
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
	frame->Configure(m_impl->window.graphic_ctx, {width, height}, format);
	vk::ClearColorValue clear {};
	clear.float32[3] = opaque ? 1.0f : 0.0f;
	if (producer != nullptr) {
		EXIT_IF(producer->IsInvalid());
		frame->Clear(*producer, clear);
	} else {
		Common::LockGuard lock(m_impl->present_mutex);
		auto& command = m_impl->present_scheduler.BeginCommand();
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
	if (m_impl->PresentPendingReal()) {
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
	return visual.active ||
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
	auto&             impl = *m_impl;
	static uint64_t fg_present_inputs = 0;
	if (FrameGen::Enabled() && (++fg_present_inputs <= 3 || fg_present_inputs % 600 == 0)) {
		std::fprintf(stderr, "[frame generation] present layers=%zu first_bus=%d active=%d\n", layers.size(),
		             layers.empty() ? -1 : layers[0].bus, FrameGen::Active() ? 1 : 0);
	}
	if (impl.fg != nullptr) {
		impl.fg->Retire([&](uint64_t tick) { return impl.present_scheduler.IsFree(tick); });
	}
	// A real frame still waiting for its tick goes first (a flip came before it), then this one.
	(void)impl.PresentPendingReal();
	if (layers.size() == 1 && layers[0].bus == 0 && layers[0].frame != nullptr && impl.EnqueueDynamic(*layers[0].frame)) {
		return; // shown by DynamicTick, on this vblank or a later one
	}
	impl.FlushDynamic();
	if (layers.size() == 1 && layers[0].bus == 0 && layers[0].frame != nullptr && impl.TryFrameGen(*layers[0].frame)) {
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
		m_impl->DropPendingReal();
		m_impl->FlushDynamic();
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

		presented_overlay_revision.store(overlay_visual.revision, std::memory_order_release);
		window.loop.presented_frames.fetch_add(1, std::memory_order_relaxed);
		PerformanceOverlayRecordPresent();
		DrawWanted();
		return;
	}
	LOGF("Vulkan presentation retry exhausted; dropping frame\n");
	Common::DebugCounters::Add(Common::DebugCounters::Counter::DroppedPresents);
}

// A buffer the GPU copies into and the CPU reads (diagnostics). coherent: no invalidation before a read.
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

// KYTY_PRESENT_SIG=<file> (diagnostic, default off): a signature of every frame the presenter draws for the first time,
// to tell from the shown pictures whether frames come in order (a steady camera turn shifts each one the same way; a
// frame from earlier shifts back). Per frame 8 pixel rows are copied to a host buffer behind the frame's own copy and
// reduced to 64 sums each once the GPU is done; one CSV line: n, seconds, frame serial, width, height, format, 512 sums.
// Bounded: 8 host buffers of 8 rows, reused; a frame whose buffer is still being read is left out (counted).
class PresentSig {
public:
	static PresentSig& Get() {
		static PresentSig s;
		return s;
	}
	void Record(GraphicContext& ctx, CommandScheduler& scheduler, vk::CommandBuffer cmd, Presenter::Frame* f) {
		if (m_file == nullptr || f == nullptr || f->blank || !f->image.image || f->serial == m_last_serial) {
			return;
		}
		m_last_serial        = f->serial;
		const uint32_t w     = f->image.extent.width;
		const uint32_t h     = f->image.extent.height;
		const uint32_t bpp   = f->image.format == vk::Format::eR16G16B16A16Sfloat ? 8u : 4u;
		const uint64_t bytes = static_cast<uint64_t>(kRows) * w * bpp;
		Slot&          s     = m_slots[m_next++ % m_slots.size()];
		if (w < kBins || h < kRows || s.busy.load(std::memory_order_acquire)) {
			m_left_out++;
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
		const auto     device = ctx.device;
		const uint64_t n      = ++m_n;
		const double   t      = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		const auto     format = f->image.format;
		const uint64_t serial = f->serial;
		m_pending.push_back(Pending {&s, 0, false, n, t, serial, w, h, bpp, format});
		(void)device;
		(void)scheduler;
	}
	// After the submission that holds Record's copy (its tick): frames whose submission the GPU has finished are written.
	void Submitted(GraphicContext& ctx, CommandScheduler& scheduler, uint64_t tick) {
		if (m_file == nullptr) {
			return;
		}
		for (auto& p: m_pending) {
			if (!p.has_tick) {
				p.tick     = tick;
				p.has_tick = true;
			}
		}
		while (!m_pending.empty() && scheduler.IsFree(m_pending.front().tick)) {
			const Pending p = m_pending.front();
			m_pending.pop_front();
			Write(ctx.device, *p.slot, p.n, p.t, p.serial, p.w, p.h, p.bpp, p.format);
		}
	}

private:
	static constexpr uint32_t kRows = 8, kBins = 64;
	struct Slot: HostBuffer {
		std::atomic<bool> busy {false};
	};
	struct Pending {
		Slot*      slot;
		uint64_t   tick;
		bool       has_tick;
		uint64_t   n;
		double     t;
		uint64_t   serial;
		uint32_t   w, h, bpp;
		vk::Format format;
	};
	std::deque<Pending> m_pending;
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
	std::array<Slot, 8> m_slots {};
	uint64_t            m_next = 0, m_n = 0, m_left_out = 0, m_last_serial = ~0ull;
};

uint64_t Presenter::Impl::Draw(Frame* main, bool overlay_wanted, bool again) {
	// present_mutex owns the prepared frames and this scheduler. Only queue submission
	// is shared with rendering, and it has its own queue_mutex.
	auto&      command             = present_scheduler.BeginCommand();
	const uint32_t ts = PresentGpuTimes::On() ? PresentGpuTimes::Get().Begin(window.graphic_ctx, command.Handle(), 1)
	                                          : PresentGpuTimes::kNone;
	const bool draw_system_overlay = [&] {
		Common::DebugCounters::ScopedTimer overlay_time(Common::DebugCounters::Counter::OverlayNs);
		return overlay_wanted && swapchain.PrepareSystemOverlay();
	}();
	PresentGpuTimes::Get().Mark(command.Handle(), ts, 1);
	PresentSig::Get().Record(window.graphic_ctx, present_scheduler, command.Handle(), main); // (diagnostic, KYTY_PRESENT_SIG)
	swapchain.RecordPresentCommands(command, main, layers[1], draw_system_overlay);
	PresentGpuTimes::Get().Mark(command.Handle(), ts, 2);
	NativeGpu::ShadowYieldGfxRing();
	const uint64_t tick = swapchain.Submit(present_scheduler, again);
	PresentSig::Get().Submitted(window.graphic_ctx, present_scheduler, tick);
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
	if (FrameGen::Enabled() || fg_real != nullptr || !fg_reals.empty()) {
		return;
	}
	wanted.push_back({&frame, frame.serial});
	DrawWanted();
}

void Presenter::Impl::DrawWanted() {
	while (!wanted.empty()) {
		if (FrameGen::Enabled() || fg_real != nullptr || !fg_reals.empty()) {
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
		const auto tick           = Draw(&frame, overlay_wanted, again);
		frame.present_tick        = tick;
		if (layers[1].frame != nullptr) {
			layers[1].frame->present_tick = tick;
		}
		ahead.push_back({swapchain.Current(), &frame, frame.serial, layers[1],
		                 layers[1].frame != nullptr ? layers[1].frame->serial : 0, overlay_wanted, visual.revision});
		wanted.pop_front();
	}
}

void Presenter::RenderAhead(Frame& frame) {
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
	command.EndRendering();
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

void Presenter::Discard(Frame& frame) {
	m_impl->frames.Release(&frame);
}

bool Presenter::PresentPendingFrame() {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->PresentPendingReal();
}

bool Presenter::FrameGenTick() {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->DynamicTick();
}

bool Presenter::FrameGenDynamic() {
	Common::LockGuard lock(m_impl->present_mutex);
	return m_impl->fg_was_dynamic;
}

static void CountFgPresent(bool generated);
// Dynamic mode diagnostics, printed with the cadence line: ticks, ticks between two real frames (interpolation
// wanted), and why none was made (no guides for the pair, Advance failed, a priming generation).
static struct {
	uint64_t ticks, between, wanted, no_guides, advance_failed, advances, resets, priming, gaps[5], untagged, arrived;
} g_dyn {};

void Presenter::Impl::Unref(Frame* f) {
	if (f != nullptr && f != layers[0].frame && f != fg_real && !Queued(f)) {
		frames.Release(f);
	}
}

void Presenter::Impl::ShowFrame(Frame* f) {
	Frame* old = layers[0].frame;
	layers[0]  = {f, 0, false};
	if (old != f) {
		Unref(old);
	}
	Present();
}

// Leaves dynamic mode: the newest queued frame is shown, the rest go back (with their guides).
void Presenter::Impl::FlushDynamic() {
	if (fg_reals.empty()) {
		return;
	}
	Frame* newest = fg_reals.back().frame;
	for (auto& r: fg_reals) {
		if (r.guides_ok) NativeUpscaler::FgRelease(r.guides.set); // (FSR 3's DropGuides, or MAKO FG's)
	}
	std::vector<Frame*> queued;
	for (auto& r: fg_reals) queued.push_back(r.frame);
	fg_reals.clear();
	fg_gaps.clear();
	dyn_need.clear();
	dyn_interval = 0;
	fg_pair_a = fg_pair_b = nullptr;
	Frame* previously_shown = layers[0].frame;
	const bool replaced = newest != previously_shown;
	if (replaced) ShowFrame(newest); // releases the previous layer after the queue was detached
	for (Frame* f: queued) {
		if (!replaced || f != previously_shown) Unref(f); // that queued layer was already released by ShowFrame
	}
}

static double SteadySec();
static void   MakoPaceLog(char kind, double value, int extra);

// KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick|smooth (read once; unset: smooth): how the dynamic cadence (FSR 3 and MAKO FG) decides what
// each vblank shows.
//  tick    a real frame's content time is the whole tick it arrived at, and the vblank shows the time (gap - 1) ticks
//          back, gap being the largest of the last 8 arrival gaps. A title a little under half the refresh rate
//          (PPSA38500: about 29 real frames a second on 60 ticks) arrives 2, 2, ... 2, 3 ticks apart: every 3 moves
//          the shown time one tick back (one vblank repeats its content) and, 8 frames later, one tick forward (one
//          vblank skips a tick of content): two hitches per slow frame.
//  smooth  a real frame's content time is where in the tick it arrived (a fraction), smoothed by the frames' own
//          interval, and the vblank shows a time a fixed latency back: the largest (arrival tick - time of the frame
//          before - 1) of the last 16 frames, raised at once and lowered by 0.02 tick per tick. Content then moves
//          one tick per tick, and the generated frame's place between its two real frames is whatever that asks for.
static bool DynSmooth() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_FRAMEGEN_DYNAMIC_CLOCK");
		const bool  b = v == nullptr || std::strcmp(v, "tick") != 0;
		if (!b) std::fprintf(stderr, "[frame generation] dynamic: the whole-tick content clock (KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick; unset: smooth)\n");
		return b;
	}();
	return on;
}

// A flip's real frame in dynamic mode (`real` owned: busy). False: not this mode or not such a frame.
bool Presenter::Impl::EnqueueDynamic(Frame& real) {
	if (!FrameGen::Dynamic() || !FrameGen::Active()) {
		if (fg_was_dynamic) {
			FlushDynamic();
			fg.reset(); // the 2x mode or none: its own generator, fresh
			if (mako != nullptr) mako->Reset(); // (MAKO FG's 2x: a new history)
			fg_was_dynamic = false;
		}
		return false;
	}
	if (real.blank || !(real.image.usage & vk::ImageUsageFlagBits::eSampled)) {
		return false;
	}
	// KYTY_FRAMEGEN=mako_dynamic: MAKO FG generates (Kyty's runtime, at the phase's time t; gaps.md G52), else FSR 3.
	const bool mk = FrameGen::Mako();
	if (!fg_was_dynamic) {
		fg.reset();
		if (mako != nullptr) mako->Reset();
		fg_was_dynamic = true;
	}
	if (mk) {
		fg.reset();
		// The variant row changed what runs (makoVariant.h): the generator is freed here and made anew below.
		if (const uint32_t e = MakoVariant::Epoch().load(std::memory_order_relaxed); e != mako_epoch) {
			if (mako != nullptr) {
				std::fprintf(stderr, "[MAKO FG] variant changed to %s during play: a new generator\n", MakoVariant::Value(MakoVariant::Current()));
				mako.reset();
			}
			mako_epoch = e;
		}
		if (mako == nullptr) {
			NewMako();
			if (!mako->CanDynamic()) {
				std::fprintf(stderr, "[MAKO FG] the dynamic cadence (KYTY_FRAMEGEN=mako_dynamic) needs Kyty's runtime "
				                     "(MAKO FG variant: a Kyty one): MAKO FG's program generates nothing at it\n");
			}
		}
		if (mako->Failed()) MakoFailed();
	} else {
		mako.reset();
		if (fg == nullptr) {
			fg = FrameGen::NewGenerator(window.graphic_ctx);
		}
	}
	FgReal r {&real, fg_tick + 1, false, {}};
	{ // its content time: where in the running tick it arrived, smoothed by the frames' interval (DynSmooth)
		const double raw  = dyn_period > 0 && dyn_tick_t > 0 ? static_cast<double>(fg_tick) + std::clamp((SteadySec() - dyn_tick_t) / dyn_period, 0.0, 1.0)
		                                                     : static_cast<double>(fg_tick + 1);
		const double step = raw - dyn_prev_raw;
		if (fg_reals.empty() || step <= 0 || step > 6.0) { // the first one, or after a pause: no interval yet
			r.time       = raw;
			dyn_interval = 0;
		} else {
			dyn_interval      = dyn_interval <= 0 ? step : dyn_interval + 0.1 * (step - dyn_interval);
			const double pred = fg_reals.back().time + dyn_interval;
			r.time            = std::max(fg_reals.back().time + 0.25, pred + 0.25 * (raw - pred));
			dyn_need.push_back(static_cast<double>(r.tick) - fg_reals.back().time - 1.0);
			while (dyn_need.size() > 16) dyn_need.pop_front();
		}
		dyn_prev_raw = raw;
	}
	g_dyn.arrived++;
	g_dyn.untagged += real.fg_boundary == 0 || real.fg_boundary == Picture::FrameGen::kNoGuides ? 1 : 0;
	r.guides_ok = mk ? !mako->Failed() && mako->TakeGuides(&r.guides, real.fg_boundary) : fg->TakeGuides(&r.guides, real.fg_boundary);
	if (!fg_reals.empty()) {
		fg_gaps.push_back(std::max<uint64_t>(1, r.tick - fg_reals.back().tick));
		while (fg_gaps.size() > 8) fg_gaps.pop_front();
	}
	fg_reals.push_back(r);
	while (fg_reals.size() > 4) { // (a stall: the oldest can no longer be shown)
		FgReal old = fg_reals.front();
		fg_reals.pop_front();
		if (old.guides_ok) NativeUpscaler::FgRelease(old.guides.set);
		Unref(old.frame);
	}
	return true;
}

// Once per vblank (VideoOut PresentThread, after its flips): presents what dynamic mode shows on this vblank.
bool Presenter::Impl::DynamicTick() {
	fg_tick++;
	g_dyn.ticks++;
	const double tick_now = SteadySec();
	if (dyn_tick_t > 0) {
		if (const double dt = tick_now - dyn_tick_t; dt > 0.002 && dt < 0.1) dyn_period = dyn_period <= 0 ? dt : dyn_period + 0.05 * (dt - dyn_period);
	}
	dyn_tick_t = tick_now;
	// The pacing log (KYTY_MAKO_FG_PACE_LOG), per tick: T <t>, then C <content time in ticks> <0 real, 1 generated, 2
	// nothing new>: even motion is C rising by 1 per tick.
	const auto showed = [&](double content, int kind) {
		if (kind != 2) dyn_shown = content;
		MakoPaceLog('T', tick_now, -1);
		MakoPaceLog('C', dyn_shown, kind);
	};
	if (fg_reals.empty()) {
		return false;
	}
	const bool mk = FrameGen::Mako(); // (KYTY_FRAMEGEN=mako_dynamic: EnqueueDynamic made `mako`, not `fg`)
	if (fg != nullptr) {
		fg->Retire([&](uint64_t tick) { return present_scheduler.IsFree(tick); });
	}
	uint64_t gap = 1;
	for (const uint64_t g: fg_gaps) gap = std::max(gap, g);
	gap                 = std::min<uint64_t>(gap, 4);
	double     tau    = static_cast<double>(fg_tick - (gap - 1)); // the content time this vblank shows, in ticks
	const bool smooth = DynSmooth();
	if (smooth) {
		double want = 1.0;
		for (const double d: dyn_need) want = std::max(want, d);
		dyn_latency += std::clamp(std::min(want, 4.0) - dyn_latency, -0.02, 0.5);
		tau = static_cast<double>(fg_tick) - dyn_latency;
	}
	const auto when = [smooth](const FgReal& r) { return smooth ? r.time : static_cast<double>(r.tick); };
	// A: the newest real frame at or before tau; B: the one after it.
	size_t a = 0;
	for (size_t i = 0; i < fg_reals.size(); i++) {
		if (when(fg_reals[i]) <= tau) a = i;
	}
	while (a > 0) { // older frames can no longer be shown
		FgReal old = fg_reals.front();
		fg_reals.pop_front();
		a--;
		if (old.guides_ok) NativeUpscaler::FgRelease(old.guides.set);
		if (old.frame == fg_pair_a || old.frame == fg_pair_b) {
			// still the generator's pair: keep nothing (a later pair starts over if it does not follow)
		}
		Unref(old.frame);
	}
	FgReal&        A       = fg_reals[0];
	FgReal*        B       = fg_reals.size() >= 2 ? &fg_reals[1] : nullptr;
	CommandBuffer* command = nullptr;
	const bool     usable  = (mk ? mako != nullptr && !mako->Failed() && mako->CanDynamic() : fg != nullptr) && FrameGen::Active() && B != nullptr && A.frame->image.extent == B->frame->image.extent &&
	                    A.frame->image.format == B->frame->image.format && A.frame->source_flags == B->frame->source_flags;
	const vk::Extent2D extent = B != nullptr ? vk::Extent2D {B->frame->image.extent.width, B->frame->image.extent.height} : vk::Extent2D {};
	FrameGen::Target   bt {}, at {};
	if (B != nullptr) {
		bt = {B->frame->image.image, B->frame->image.format, extent, B->frame->image.usage, B->frame->fg_boundary, B->frame->IsLinear()};
		at = {A.frame->image.image, A.frame->image.format, extent, A.frame->image.usage, A.frame->fg_boundary, A.frame->IsLinear()};
	}
	// The generator follows every pair in order, as soon as its second frame is here, generating or not: optical flow
	// and FSR's history need each frame (a pair of back-to-back frames, which needs no generated frame, included).
	bool ready = B != nullptr && fg_pair_a == A.frame && fg_pair_b == B->frame;
	if (usable && !ready && !B->guides_ok) g_dyn.no_guides++;
	if (usable && !ready && B->guides_ok && mk) {
		// MAKO FG: each real frame into its history once, in order (A first when the pair does not follow the last one).
		command            = &present_scheduler.BeginCommand();
		const bool follows = fg_pair_b == A.frame;
		bool       in      = true;
		if (!follows) {
			mako->Reset();
			EnsureView(*A.frame);
			A.frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
			in = mako->RecordInputDynamic(command->Handle(),
			                              {A.frame->view, extent, A.frame->IsHdr(), A.frame->IsLinear(), A.frame->image.format, A.frame->fg_boundary},
			                              nullptr);
		}
		EnsureView(*B->frame);
		B->frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		if (in) {
			in = mako->RecordInputDynamic(command->Handle(),
			                              {B->frame->view, extent, B->frame->IsHdr(), B->frame->IsLinear(), B->frame->image.format, B->frame->fg_boundary},
			                              &B->guides); // (consumes the guides)
		} else {
			NativeUpscaler::FgRelease(B->guides.set);
		}
		ready = in && mako->Schedule();
		g_dyn.advances++;
		g_dyn.resets += follows ? 0 : 1;
		g_dyn.advance_failed += ready ? 0 : 1;
		B->guides_ok = false;
		fg_pair_a    = ready ? A.frame : nullptr;
		fg_pair_b    = ready ? B->frame : nullptr;
	} else if (usable && !ready && B->guides_ok) {
		command            = &present_scheduler.BeginCommand();
		const bool follows = fg_pair_b == A.frame;
		B->frame->Transit(command->Handle(), vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
		A.frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		fg->SetHdr(B->frame->IsHdr());
		ready = fg->Advance(command->Handle(), follows ? &at : nullptr, bt, B->guides, !follows);
		g_dyn.advances++;
		g_dyn.resets += follows ? 0 : 1;
		g_dyn.advance_failed += ready ? 0 : 1;
		B->guides_ok = false; // read (or released) by Advance
		fg_pair_a    = ready ? A.frame : nullptr;
		fg_pair_b    = ready ? B->frame : nullptr;
	}
	// What this vblank shows: the real frame at tau, a generated one between A and B, or the nearer real one.
	const double ta      = when(A), tb = B != nullptr ? when(*B) : ta;
	const bool   between = B != nullptr && tau > ta && tb > ta;
	const float  phase   = between ? static_cast<float>(std::min(1.0, (tau - ta) / (tb - ta))) : 0.0f;
	const bool  wanted  = between && phase > 0.08f && phase < 0.92f; // (near a real frame: that frame)
	if (between) {
		g_dyn.between++;
		g_dyn.wanted += wanted ? 1 : 0;
		g_dyn.gaps[std::min<uint64_t>(B->tick - A.tick, 4)]++;
	}
	Frame* generated = nullptr;
	bool   shown     = false;
	bool   dumping   = false;
	if (usable && ready && wanted) {
		if (command == nullptr) command = &present_scheduler.BeginCommand();
		generated        = frames.Acquire(extent, B->frame->image.format);
		generated->source_flags = B->frame->source_flags;
		generated->blank        = false;
		generated->fg_boundary  = 0;
		generated->Configure(window.graphic_ctx, extent, B->frame->image.format);
		generated->Transit(command->Handle(), vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
		if (mk) { // (MAKO FG reads its own history copies of A and B; its dumps are its own: KYTY_MAKO_FG_DUMP)
			EnsureView(*generated);
			shown = static_cast<bool>(generated->image.usage & vk::ImageUsageFlagBits::eStorage);
			if (shown) {
				mako->RecordOutputAt(command->Handle(),
				                     {generated->view, extent, B->frame->IsHdr(), B->frame->IsLinear(), generated->image.format, 0, generated->image.image},
				                     phase);
			}
		} else {
			B->frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
			const FrameGen::Target ot {generated->image.image, generated->image.format, extent, generated->image.usage};
			shown   = (generated->image.usage & vk::ImageUsageFlagBits::eStorage) && fg->Generate(command->Handle(), bt, ot, phase);
			dumping = shown && fg->DumpRecord(command->Handle(), bt, ot);
		}
		generated->image.state = {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite, vk::ImageLayout::eGeneral};
	}
	if (command != nullptr) {
		const uint64_t tick = present_scheduler.Submit();
		if (mk) {
			mako->Submitted(tick);
		} else {
			fg->Submitted(tick);
		}
		if (dumping) { present_scheduler.Wait(tick); fg->DumpWrite(); }
		A.frame->present_tick = std::max(A.frame->present_tick, tick); // read by this submission
		B->frame->present_tick = std::max(B->frame->present_tick, tick);
		if (generated != nullptr) {
			generated->present_tick = tick;
		}
	}
	if (shown) {
		showed(A.time + static_cast<double>(phase) * (B->time - A.time), 1); // (in arrival time, whichever clock chose it)
		ShowFrame(generated);
		CountFgPresent(true);
		return true;
	}
	if (generated != nullptr) {
		g_dyn.priming++;
		frames.Release(generated);
	}
	Frame* real = !between || phase < 0.5f ? A.frame : B->frame;
	if (layers[0].frame == real) {
		showed(0, 2);
		return false;
	}
	showed(real == A.frame ? A.time : B->time, 0);
	ShowFrame(real);
	CountFgPresent(false);
	return true;
}

// Frame generation's cadence, every 5 s on stderr: generated and real frames presented.
static void CountFgPresent(bool generated) {
	static uint64_t gen = 0, real = 0;
	static auto     since = std::chrono::steady_clock::now();
	(generated ? gen : real)++;
	const auto now = std::chrono::steady_clock::now();
	if (const double s = std::chrono::duration<double>(now - since).count(); s >= 5.0) {
		std::fprintf(stderr, "[frame generation] %.1f s: %llu generated + %llu real presents (%.1f + %.1f per second)\n", s,
		             static_cast<unsigned long long>(gen), static_cast<unsigned long long>(real), gen / s, real / s);
		if (g_dyn.ticks != 0) {
			std::fprintf(stderr,
			             "[frame generation] dynamic: %llu ticks, %llu between frames (%llu wanted), gaps 1:%llu 2:%llu 3:%llu 4+:%llu; "
			             "%llu advances (%llu resets, %llu failed), %llu without guides, %llu priming; %llu frames, %llu untagged\n",
			             (unsigned long long)g_dyn.ticks, (unsigned long long)g_dyn.between, (unsigned long long)g_dyn.wanted,
			             (unsigned long long)g_dyn.gaps[1], (unsigned long long)g_dyn.gaps[2], (unsigned long long)g_dyn.gaps[3],
			             (unsigned long long)g_dyn.gaps[4], (unsigned long long)g_dyn.advances, (unsigned long long)g_dyn.resets,
			             (unsigned long long)g_dyn.advance_failed, (unsigned long long)g_dyn.no_guides, (unsigned long long)g_dyn.priming,
			             (unsigned long long)g_dyn.arrived, (unsigned long long)g_dyn.untagged);
			g_dyn = {};
		}
		gen = real = 0;
		since      = now;
	}
}

static double SteadySec();

// KYTY_MAKO_FG_DRAW_AHEAD (read once, on by default since 2026-12-18, 0 turns it off; MAKO FG's paced 2x only;
// PPSA38500: refreshes at the 8.33 ms minimum 36.9 -> 28.4 %, fps 47.39 against 47.62, n=3+3): the real frame's presenter pass
// (its swapchain image: the frame, the overlay layer, the system overlay) is drawn and submitted right after the
// generated frame is presented, queued behind the generated frame's own work, and at its time Present() only hands
// the image over (Shows). Without it the pass is submitted at that time and runs behind whatever the title queued
// since: in PPSA38500 the real frame reached the display 4.3 ms after Kyty presented it, against 2.4 ms from done for
// the generated frame (p50, n=1), and was then held the 8.33 ms minimum in 69 % of intervals. Skipped (the pass is
// drawn at its time as before) when no image can be had without waiting, for an animating system overlay, a direct
// flip, an HDR or size change. Uses the images drawn ahead outside frame generation (at most kAheadImages).
// KYTY_MAKO_FG_PACE_LEAD (read once, on by default since 2026-12-18, 0 turns it off; MAKO FG's paced 2x only; n=1): the real frame is asked for early by
// how late its Present() returned behind its time so far (smoothed, 0..2 ms; mako_lead), so it goes to the display at
// its time. Without it the present thread wakes at the time and then presents: in PPSA38500 Kyty's present returned
// 0.6-0.8 ms after the time (p50, 2026-12-18), and the real frame reached the display about 1 ms past midway.
static bool MakoPaceLead() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_MAKO_FG_PACE_LEAD");
		const bool  b = v == nullptr || *v == '\0' || v[0] == '1';
		if (b && MakoSwitches::Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: real frame asked for early by its measured lateness (KYTY_MAKO_FG_PACE_LEAD; 0 turns it off)\n");
		}
		return b;
	}();
	return on;
}

static bool MakoDrawAhead() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_MAKO_FG_DRAW_AHEAD");
		const bool  b = v == nullptr || *v == '\0' || v[0] == '1';
		if (b && MakoSwitches::Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: real frame's swapchain image drawn ahead (KYTY_MAKO_FG_DRAW_AHEAD; 0 turns it off)\n");
		}
		return b;
	}();
	return on;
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
			const auto tick           = Draw(&real, overlay_wanted, again);
			real.present_tick         = tick;
			if (layers[1].frame != nullptr) {
				layers[1].frame->present_tick = tick;
			}
			ahead.push_back({swapchain.Current(), &real, real.serial, layers[1],
			                 layers[1].frame != nullptr ? layers[1].frame->serial : 0, overlay_wanted, visual.revision});
		}
	}
	(ok ? drawn : skipped)++;
	if ((drawn + skipped) % 3600 == 0) {
		std::fprintf(stderr, "[MAKO FG] pacing: real frame's image drawn ahead %llu times, at its time %llu times\n",
		             static_cast<unsigned long long>(drawn), static_cast<unsigned long long>(skipped));
	}
}

// KYTY_MAKO_FG_PACE_LOG=<file> (diagnostic, read once, off by default): one line per MAKO FG pacing event, "<kind>
// <value>", times in CLOCK_MONOTONIC seconds (steady_clock), to line up with the kernel's vblank time stamps:
//  F <t>   a real frame taken for generation (TryMakoFrameGen)
//  G <t>   its generated frame presented (Present() returned)
//  D <t>   the generated frame seen done on the GPU (PendingFrameIn)
//  W <ms>  the real frame's wait from D
//  Q <t>   the present thread took the real frame (before Present())
//  R <t>   the real frame presented (Present() returned), followed by 1 on time or 0 early
//  T <t>, C <ticks> <kind>   the dynamic cadence, per tick: its time, then the content time shown (DynamicTick)
// At most 400000 lines; flushed every 256.
static void MakoPaceLog(char kind, double value, int extra) {
	static FILE* const file = [] {
		const char* path = std::getenv("KYTY_MAKO_FG_PACE_LOG");
		return path != nullptr && path[0] != '\0' ? std::fopen(path, "w") : nullptr;
	}();
	if (file == nullptr) {
		return;
	}
	static std::mutex mutex;
	static uint64_t   lines = 0;
	std::lock_guard   lock(mutex);
	if (lines >= 400000) {
		return;
	}
	if (extra >= 0) {
		std::fprintf(file, "%c %.6f %d\n", kind, value, extra);
	} else {
		std::fprintf(file, "%c %.6f\n", kind, value);
	}
	if (++lines % 256 == 0 || lines == 400000) {
		std::fflush(file);
	}
}

bool Presenter::Impl::PresentPendingReal() {
	if (fg_real == nullptr) {
		if (fg_repeat && layers[0].frame != nullptr) {
			fg_repeat = false;
			Present();
			return true;
		}
		fg_repeat = false;
		return false;
	}
	CountFgPresent(false);
	auto& main = layers[0];
	if (main.frame != nullptr && main.frame != fg_real) {
		frames.Release(main.frame);
	}
	int          pace_on_time = -1;
	const double pace_due     = fg_gen_ready != 0 && fg_real_wait != 0 ? fg_gen_ready + fg_real_wait : 0;
	if (fg_real_wait != 0) { // (MAKO FG pacing: shown at its time, or early because the next flip came first)
		static uint64_t paced = 0, early = 0;
		const double    lead    = MakoPaceLead() ? mako_lead : 0.0;
		const bool      on_time = fg_gen_ready != 0 && SteadySec() >= fg_gen_ready + fg_real_wait - lead - 0.0005;
		MakoPaceLog('Q', SteadySec(), -1);
		pace_on_time            = on_time ? 1 : 0;
		(on_time ? paced : early)++;
		if ((paced + early) % 1200 == 0) {
			std::fprintf(stderr,
			             "[MAKO FG] pacing: %llu real frames at their time, %llu early (the next flip came first); interval %.1f ms, "
			             "generated frame done %.1f ms after its flip (smoothed); lead %.2f ms\n",
			             static_cast<unsigned long long>(paced), static_cast<unsigned long long>(early), mako_interval * 1000.0,
			             mako_latency * 1000.0, lead * 1000.0);
		}
	}
	main    = {fg_real, 0, false};
	fg_real = nullptr;
	fg_real_wait = 0;
	Present();
	if (pace_on_time >= 0) {
		const double done = SteadySec();
		MakoPaceLog('R', done, pace_on_time);
		if (MakoPaceLead() && pace_on_time == 1 && pace_due != 0) {
			// Asked for at due - lead; returned at `done`: move the lead by a tenth of what is left.
			mako_lead = std::clamp(mako_lead + 0.1 * (done - pace_due), 0.0, 0.002);
		}
	}
	return true;
}

// Called with present_mutex held and `real` this flip's main-bus frame (owned: busy).
bool Presenter::Impl::TryFrameGen(Frame& real) {
	if (!FrameGen::Active() || FrameGen::Mako()) {
		fg.reset(); // off or paused: its FidelityFX contexts and images go (about 200 MB; RAM is scarce here)
	}
	if (!FrameGen::Active() || !FrameGen::Mako()) {
		mako.reset(); // (its program ends and the shared images go: about 3 frames' worth)
	}
	if (!FrameGen::Active()) {
		return false;
	}
	if (FrameGen::Mako()) {
		return TryMakoFrameGen(real);
	}
	if (fg == nullptr) {
		fg = FrameGen::NewGenerator(window.graphic_ctx);
	}
	static uint64_t fg_inputs = 0;
	if (++fg_inputs <= 3 || fg_inputs % 600 == 0) {
		std::fprintf(stderr, "[frame generation] input %llu: format=%u hdr=%u blank=%u usage=0x%x guides=%lld\n",
		             static_cast<unsigned long long>(fg_inputs), static_cast<unsigned>(real.image.format), real.IsHdr() ? 1u : 0u,
		             real.blank ? 1u : 0u, static_cast<unsigned>(static_cast<VkImageUsageFlags>(real.image.usage)),
		             static_cast<long long>(real.fg_boundary)); // (-1: it has none)
	}
	if (real.blank || !(real.image.usage & vk::ImageUsageFlagBits::eSampled)) {
		fg->Reset();
		return false;
	}
	fg->SetHdr(real.IsHdr());
	const vk::Extent2D extent {real.image.extent.width, real.image.extent.height};
	auto&              command = present_scheduler.BeginCommand();
	// (KYTY_PRESENT_GPU_TIMES) Frame generation's own GPU time: its inputs (Begin) and its interpolation (Record), the
	// diagnostic dump's copies left out. A frame Begin refuses leaves its record incomplete: counted as skipped.
	const uint32_t fg_ts = PresentGpuTimes::On() ? PresentGpuTimes::Get().Begin(window.graphic_ctx, command.Handle(), 2)
	                                             : PresentGpuTimes::kNone;
	real.Transit(command.Handle(), vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	const FrameGen::Target source {real.image.image, real.image.format, extent, real.image.usage, real.fg_boundary, real.IsLinear()};
	Frame*                 generated = nullptr;
	bool                   shown     = false;
	bool                   dumping   = false;
	if (fg->Begin(command.Handle(), source)) {
		PresentGpuTimes::Get().Mark(command.Handle(), fg_ts, 1);
		generated        = frames.Acquire(extent, real.image.format);
		generated->source_flags = real.source_flags;
		generated->blank        = false;
		generated->fg_boundary  = 0;
		generated->Configure(window.graphic_ctx, extent, real.image.format);
		real.Transit(command.Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		generated->Transit(command.Handle(), vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
		const FrameGen::Target output {generated->image.image, generated->image.format, extent, generated->image.usage};
		shown = (generated->image.usage & vk::ImageUsageFlagBits::eStorage) && fg->Record(command.Handle(), source, output);
		PresentGpuTimes::Get().Mark(command.Handle(), fg_ts, 2);
		dumping = shown && fg->DumpRecord(command.Handle(), source, output); // (diagnostic, KYTY_FRAMEGEN_DUMP)
		generated->image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
		                          vk::ImageLayout::eGeneral};
	}
	// (Submitted even when nothing was generated: the recorded transitions are the frames' tracked state.)
	const uint64_t tick = present_scheduler.Submit();
	fg->Submitted(tick);
	if (dumping) {
		present_scheduler.Wait(tick);
		fg->DumpWrite();
	}
	if (generated != nullptr) {
		generated->present_tick = tick;
	}
	if (!shown) {
		if (generated != nullptr) {
			frames.Release(generated);
		}
		fg_repeat = true; // (the caller presents `real` now; the next tick shows it again)
		return false;
	}
	auto& main = layers[0];
	if (main.frame != nullptr) {
		frames.Release(main.frame);
	}
	main = {generated, 0, false};
	Present();
	CountFgPresent(true);
	fg_real = &real;
	return true;
}

void Presenter::Impl::EnsureView(Frame& frame) {
	if (frame.view != nullptr) {
		return;
	}
	vk::ImageViewCreateInfo view {};
	view.image            = frame.image.image;
	view.viewType         = vk::ImageViewType::e2D;
	view.format           = frame.image.format;
	view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	RequireVulkanSuccess(window.graphic_ctx.device.createImageView(&view, nullptr, &frame.view), "create frame image view");
}

// MAKO FG (picture/framegen/mako/generator.h): as TryFrameGen, the generated frame now and `real` at the next vblank. Two submissions:
// the real frame into the program's input (signalling its timeline), then, after the program was asked for the frame
// between it and the one before, the program's output into a presenter frame (waiting for the program on the GPU).
static double SteadySec() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool Presenter::Impl::TryMakoFrameGen(Frame& real) {
	{
		// The real frames' interval (a gap over 250 ms, a pause or a load, starts over).
		const double now = SteadySec();
		const double gap = now - mako_last_real;
		mako_interval    = mako_last_real == 0 || gap > 0.25 ? 0 : mako_interval == 0 ? gap : 0.8 * mako_interval + 0.2 * gap;
		if (mako_interval == 0) mako_latency = 0;
		mako_last_real = now;
		fg_flip_t      = now;
		MakoPaceLog('F', now, -1);
	}
	// The variant row changed what runs (makoVariant.h): the generator is freed here and made anew below.
	if (const uint32_t e = MakoVariant::Epoch().load(std::memory_order_relaxed); e != mako_epoch) {
		if (mako != nullptr) {
			std::fprintf(stderr, "[MAKO FG] variant changed to %s during play: a new generator\n", MakoVariant::Value(MakoVariant::Current()));
			mako.reset();
		}
		mako_epoch = e;
	}
	if (mako == nullptr) NewMako();
	if (mako->Failed()) {
		MakoFailed();
		return false;
	}
	if (real.blank || !(real.image.usage & vk::ImageUsageFlagBits::eSampled)) {
		mako->Reset();
		return false;
	}
	const vk::Extent2D extent {real.image.extent.width, real.image.extent.height};
	Frame*             generated = frames.Acquire(extent, real.image.format);
	generated->source_flags      = real.source_flags;
	generated->blank             = false;
	generated->fg_boundary       = 0;
	generated->Configure(window.graphic_ctx, extent, real.image.format);
	if (!(generated->image.usage & vk::ImageUsageFlagBits::eStorage)) {
		frames.Release(generated);
		mako->Reset();
		return false;
	}
	EnsureView(real);
	EnsureView(*generated);
	const Picture::FrameGen::Mako::FrameRef source {real.view, extent, real.IsHdr(), real.IsLinear(), real.image.format, real.fg_boundary};
	auto&                        input = present_scheduler.BeginCommand();
	real.Transit(input.Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	SubmitInfo     in_submit;
	const bool     recorded = mako->RecordInput(input.Handle(), source, &in_submit);
	const uint64_t in_tick  = present_scheduler.Submit(in_submit);
	mako->Submitted(in_tick);
	if (!recorded || !mako->Schedule()) {
		frames.Release(generated);
		// The first frame of a history only primes it: shown now and again at the next vblank, as a skipped FSR 3 one.
		fg_repeat = recorded && !mako->Failed();
		return false;
	}
	auto& output = present_scheduler.BeginCommand();
	generated->Transit(output.Handle(), vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	SubmitInfo out_submit;
	mako->RecordOutput(output.Handle(), {generated->view, extent, real.IsHdr(), real.IsLinear(), generated->image.format, 0, generated->image.image}, &out_submit);
	generated->image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	const uint64_t tick    = present_scheduler.Submit(out_submit);
	mako->Submitted(tick);
	generated->present_tick = tick;
	auto& main              = layers[0];
	if (main.frame != nullptr) {
		frames.Release(main.frame);
	}
	main = {generated, 0, false};
	Present();
	MakoPaceLog('G', SteadySec(), -1);
	CountFgPresent(true);
	fg_real = &real;
	// Paced: half an interval from the generated frame's completion (mode 2 sets the midpoint once it is done, in
	// PendingFrameIn), at least a 120 Hz refresh, at most 50 ms.
	fg_real_wait = MakoSwitches::Paced() && mako_interval > 0 ? std::clamp(mako_interval * 0.5, mako_min_wait, 0.05) : 0;
	fg_gen_tick  = tick;
	fg_gen_ready = 0;
	if (fg_real_wait != 0 && MakoDrawAhead()) {
		DrawRealAhead(real);
	}
	return true;
}

double Presenter::PendingFrameIn(double min_frame) {
	Common::LockGuard lock(m_impl->present_mutex);
	auto& impl = *m_impl;
	if (min_frame > 0) {
		const double w = std::clamp(min_frame + 0.0001, 0.004, 0.025);
		if (w != impl.mako_min_wait && MakoSwitches::Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: shortest wait %.2f ms (the display's shortest frame %.2f ms + 0.1)\n", w * 1000.0,
			             min_frame * 1000.0);
		}
		impl.mako_min_wait = w;
	}
	if (impl.fg_real == nullptr || impl.fg_real_wait == 0) {
		return std::numeric_limits<double>::infinity();
	}
	const double now = SteadySec();
	if (impl.fg_gen_ready == 0) {
		if (!impl.present_scheduler.IsFree(impl.fg_gen_tick)) {
			return 0.0005; // (asked again in 0.5 ms: the generated frame is still on the GPU)
		}
		impl.fg_gen_ready = now;
		const double latency = now - impl.fg_flip_t;
		if (MakoSwitches::PaceMode() == 2 && impl.mako_latency > 0 && impl.mako_interval > 0) {
			// Midway to the next generated frame: (interval + its latency - this latency) / 2, at least a 120 Hz refresh.
			impl.fg_real_wait = std::clamp((impl.mako_interval + impl.mako_latency - latency) * 0.5, impl.mako_min_wait, 0.05);
		}
		if (latency > 0 && latency < 0.1) {
			impl.mako_latency = impl.mako_latency == 0 ? latency : 0.9 * impl.mako_latency + 0.1 * latency;
		}
		MakoPaceLog('D', now, -1);
		MakoPaceLog('W', impl.fg_real_wait * 1000.0, -1);
	}
	return impl.fg_gen_ready + impl.fg_real_wait - (MakoPaceLead() ? impl.mako_lead : 0.0) - now;
}

DirectPresenter* Presenter::Direct() const noexcept {
	return m_impl->direct.get();
}

void Presenter::OnDirectShown() noexcept {
	GameMenuIdleTick();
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
	if (m_impl->fg_real != &frame) {
		m_impl->DropPendingReal();
	} else {
		m_impl->fg_real = nullptr;
	}
	m_impl->FlushDynamic();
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
