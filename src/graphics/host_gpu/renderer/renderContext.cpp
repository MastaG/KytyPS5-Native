#include "graphics/host_gpu/renderer/renderContext.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/renderer/sync.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/presentation/videoOut.h"
#include "kernel/memory.h"
#include "libs/errno.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace Libs::Graphics {

RenderContext::RenderContext(GraphicContext& graphics, const std::filesystem::path& shader_store)
    : m_graphics(graphics), m_render_executor(*this), m_command_scheduler(*this, graphics),
      m_descriptor_heap(graphics, m_command_scheduler.GetMasterSemaphore()),
      m_pipeline_cache(graphics, &m_image_heap, shader_store), m_sampler_cache(graphics),
      m_buffer_cache(graphics, m_command_scheduler, m_page_manager, m_texture_cache),
      m_texture_cache(graphics, m_command_scheduler, m_page_manager, m_buffer_cache),
      m_image_heap(*this, m_page_manager), m_occlusion_queries(graphics, m_command_scheduler) {
	EXIT_NOT_IMPLEMENTED(!Common::Thread::IsMainThread());
	if (graphics.ray_query_enabled) {
		m_ray_tracing = std::make_unique<RayTracing>(*this);
	}
}

RenderContext::~RenderContext() {
	ShutdownGpu();
	m_command_scheduler.Shutdown();
}

void RenderContext::InitializeGpu(VideoOut::VideoOutDriver* video_out) {
	EXIT_IF(m_gpu != nullptr);
	m_video_out = video_out;
	m_gpu       = std::make_unique<GuestGpu>(*this);
}

void RenderContext::ShutdownGpu() {
	// The GPU object outlives the drain: a late EOP flip interrupt run there finds it no longer accepting work.
	if (m_gpu != nullptr) {
		m_gpu->Shutdown();
	}
	if (m_video_out != nullptr) {
		if (m_command_scheduler.Active()) {
			m_command_scheduler.Finish();
		}
		m_command_scheduler.DrainPriorityOperations();
	}
	m_gpu.reset();
	m_video_out = nullptr;
}

GuestGpu& RenderContext::GetGpu() const {
	EXIT_IF(m_gpu == nullptr);
	return *m_gpu;
}

VideoOut::VideoOutDriver& RenderContext::GetVideoOut() const {
	EXIT_IF(m_video_out == nullptr);
	return *m_video_out;
}

bool RenderContext::HandleFault(PageFaultAccess access, uint64_t fault_vaddr) noexcept {
	// The host reports the faulting byte, not the instruction's access width. Both caches
	// resolve its page; guessing a width can cross the end of a valid guest mapping.
	constexpr uint64_t fault_size = 1;
	if (!IsMapped(fault_vaddr, fault_size)) {
		return false;
	}
	// The access retries once the image write-backs over its page land.
	if (WaitWriteBacks(fault_vaddr, fault_size)) {
		return true;
	}
	if (access == PageFaultAccess::Write) {
		m_buffer_cache.InvalidateMemory(fault_vaddr, fault_size);
		m_texture_cache.InvalidateMemory(fault_vaddr, fault_size);
		m_image_heap.InvalidateMemory(fault_vaddr, fault_size);
	} else {
		m_buffer_cache.ReadMemory(fault_vaddr, fault_size);
	}
	return true;
}

bool RenderContext::WaitWriteBacks(uint64_t vaddr, uint64_t size) {
	const auto tick = m_texture_cache.WriteBackTick(vaddr, size);
	if (tick == 0) {
		return false;
	}
	// The GPU thread can fault inside a draw, so it submits without running deferred operations.
	if (GuestGpu::IsGpuThread()) {
		m_command_scheduler.Wait(tick);
	} else if (tick == m_command_scheduler.CurrentTick()) {
		GetGpu().SendCommandSync([this, tick] { m_command_scheduler.Wait(tick); });
	}
	m_command_scheduler.WaitPriorityOperations(tick);
	return true;
}

bool RenderContext::InvalidateMemory(uint64_t vaddr, uint64_t size, bool discard_gpu_copies) {
	// Host I/O into the range, even one running past its mapping, would fail on its inaccessible
	// pages, and a later write-back would overwrite it.
	(void)WaitWriteBacks(vaddr, size);
	if (!IsMapped(vaddr, size)) {
		return false;
	}
	if (discard_gpu_copies) {
		m_buffer_cache.DiscardGpuCopies(vaddr, size);
	} else {
		m_buffer_cache.InvalidateMemory(vaddr, size);
	}
	m_texture_cache.InvalidateMemory(vaddr, size);
	m_image_heap.InvalidateMemory(vaddr, size);
	return true;
}

uint32_t RenderContext::DownloadMemoryForDebug(uint64_t vaddr, uint64_t size) {
	const auto queued = m_texture_cache.DownloadRegionForDebug(vaddr, size);
	const auto tick   = m_command_scheduler.CurrentTick();
	m_command_scheduler.Finish();
	m_command_scheduler.WaitPriorityOperations(tick);
	return queued;
}

bool RenderContext::IsMapped(uint64_t vaddr, uint64_t size) const noexcept {
	if (!GuestRange {vaddr, size}.Valid()) {
		return false;
	}
	std::shared_lock lock(m_mapped_ranges_mutex);
	return m_mapped_ranges.Contains(vaddr, size);
}

void RenderContext::MapMemory(uint64_t vaddr, uint64_t size) {
	std::lock_guard lock(m_mapped_ranges_mutex);
	m_mapped_ranges.Add(vaddr, size);
	// In Native GPU primary mode, host Vulkan PrepareBda() never runs to drain m_bda_sync.
	if (!NativeGpu::PrimaryRendering()) {
		m_buffer_cache.QueueBdaSync(vaddr, size);
	}
}

void RenderContext::UnmapMemory(uint64_t vaddr, uint64_t size) {
    const std::pair<uint64_t,uint64_t> range{vaddr,size};
    UnmapMemoryBatch(std::span(&range,1));
}

void RenderContext::UnmapMemoryBatch(std::span<const std::pair<uint64_t,uint64_t>> ranges) {
    if(ranges.empty()) return;
	// Superkeka 00c83f40: the AMM window under native rendering. Draws, dispatches and DMA of the title run on the GPU
	// natively, so Kyty's own caches never take ranges there, and an unmap does not wait for the GPU thread (it may be busy
	// with a whole frame's tail). KYTY_AMM_UNMAP_SYNC=1 sends these through the GPU thread as before.
	static const bool unmap_sync = [] {
		const char* v = std::getenv("KYTY_AMM_UNMAP_SYNC");
		return v != nullptr && v[0] == '1';
	}();
	if (!unmap_sync && NativeGpu::PrimaryRendering() &&
	    std::all_of(ranges.begin(), ranges.end(), [](const auto& range) {
		    return range.first >= LibKernel::Memory::kExtendedMemoryBase &&
		           range.first + range.second <= LibKernel::Memory::kExtendedMemoryBase + LibKernel::Memory::kExtendedMemorySize;
	    })) {
		std::lock_guard lock(m_mapped_ranges_mutex);
		for (const auto& [vaddr, size]: ranges) {
			m_mapped_ranges.Subtract(vaddr, size);
		}
		return;
	}
    if(CommandScheduler::InDeferredOperation()) {
        EXIT("unsupported memory unmap from an asynchronous GPU completion\n");
    }
    using Clock=std::chrono::steady_clock;
    static const bool trace=[] {const char* p=std::getenv("KYTY_LOG_STREAMING_TIMING");return p && p[0]=='1';}();
    const auto queued=trace?Clock::now():Clock::time_point{};
    const auto unmap=[this,ranges,queued] {
        auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        const auto started=trace?Clock::now():Clock::time_point{};
        double finish_ms=0, callbacks_ms=0, cache_ms=0;
        unsigned registered=0,pending=0;
        // Exact ranges and original order. Keep every original lifetime barrier.
        for(const auto& [vaddr,size]:ranges) {
            const bool active=m_command_scheduler.Active();
            const bool reg=active && (m_buffer_cache.IsRegionRegistered(vaddr,size) ||
                                      m_texture_cache.IsRegionRegistered(vaddr,size));
            const bool any_pending=active && m_command_scheduler.HasPendingPriorityOperations();
            static const bool isolate=[] {const char* p=std::getenv("KYTY_AMM_SKIP_PRESENT_DRAIN");return p && p[0]=='1';}();
            // The original cache tests protect the source image and buffer.
            // Only native primary mode, uncached ranges, and classified host-frame
            // completions may skip the global Vulkan drain. Ordering of the
            // callbacks themselves, native mapping fences and cache invalidation
            // remains unchanged.
            const bool pend=any_pending &&
                (!isolate || !NativeGpu::PrimaryRendering() || reg ||
                 m_command_scheduler.HasPendingMemoryPriorityOperations());
            if(any_pending && !pend && trace) {
                static std::atomic<uint64_t> skips{0};
                const auto n=skips.fetch_add(1,std::memory_order_relaxed)+1;
                if(n==1 || n%1000==0) std::fprintf(stderr,"[present-isolation] avoided unrelated drain=%llu\n",(unsigned long long)n);
            }
            registered+=reg;pending+=pend;
            if(reg || pend) {
                const auto t=trace?Clock::now():Clock::time_point{};
                const auto tick=m_command_scheduler.CurrentTick();
                m_command_scheduler.Finish();
                const auto f=trace?Clock::now():Clock::time_point{};
                m_command_scheduler.WaitPriorityOperations(tick);
                if(trace){finish_ms+=ms(t,f);callbacks_ms+=ms(f,Clock::now());}
            }
            const auto t=trace?Clock::now():Clock::time_point{};
            m_buffer_cache.InvalidateMemory(vaddr,size);
            m_texture_cache.UnmapMemory(vaddr,size);
            m_image_heap.UnmapMemory(vaddr,size);
            {
                std::lock_guard lock(m_mapped_ranges_mutex);
                m_mapped_ranges.Subtract(vaddr,size);
            }
            if(trace)cache_ms+=ms(t,Clock::now());
        }
        if(trace) {
            const double queue=ms(queued,started),total=ms(queued,Clock::now());
            static std::atomic<unsigned> samples{0};
            static std::atomic<uint64_t> batches{0};
            if(ranges.size()>1) {
                const auto n=batches.fetch_add(1,std::memory_order_relaxed)+1;
                if(n==1 || n%100==0) std::fprintf(stderr,"[renderer-batch] batches=%llu ranges=%zu\n",(unsigned long long)n,ranges.size());
            }
            if(total>=2.0 && samples.fetch_add(1,std::memory_order_relaxed)<8000)
                std::fprintf(stderr,"[renderer-unmap] ranges=%zu queue=%.3fms finish=%.3fms callbacks=%.3fms cache=%.3fms total=%.3fms registered=%u pending=%u\n",ranges.size(),queue,finish_ms,callbacks_ms,cache_ms,total,registered,pending);
        }
    };
    // Same lifetime as the original: ranges stay valid until synchronous dispatch returns.
    if(m_gpu==nullptr || m_gpu->IsStopping()) {unmap();return;}
    m_gpu->SendCommandSync(unmap);
}

void RenderContext::PrepareBda() {
	[[maybe_unused]] static const bool logged = [] {
		Log::WriteToConsoleAndLog("GPU: using buffer device address (BDA) shader memory access.\n");
		return true;
	}();
	std::shared_lock lock(m_mapped_ranges_mutex);
	m_buffer_cache.SynchronizeBda(m_mapped_ranges);
	m_fault_process_pending = true;
}

void RenderContext::RunGarbageCollector() {
	if (m_fault_process_pending) {
		m_fault_process_pending = false;
		m_buffer_cache.ProcessFaultBuffer();
	}
	m_image_heap.RunGarbageCollector();
	m_texture_cache.ProcessDownloadImages();
	m_texture_cache.RunGarbageCollector();
	m_buffer_cache.RunGarbageCollector();
	if (m_ray_tracing) {
		m_ray_tracing->RunGarbageCollector();
	}
}

void RenderContext::AddInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id) {
	Common::LockGuard lock(m_interrupt_mutex);

	auto it = std::find_if(
	    m_interrupt_eqs.begin(), m_interrupt_eqs.end(),
	    [eq, event_id](const auto& entry) { return entry.eq == eq && entry.event_id == event_id; });
	if (it != m_interrupt_eqs.end()) {
		return;
	}

	m_interrupt_eqs.push_back({eq, event_id});
}

void RenderContext::DeleteInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id) {
	Common::LockGuard lock(m_interrupt_mutex);

	auto it = std::find_if(
	    m_interrupt_eqs.begin(), m_interrupt_eqs.end(),
	    [eq, event_id](const auto& entry) { return entry.eq == eq && entry.event_id == event_id; });
	if (it == m_interrupt_eqs.end()) {
		return;
	}

	m_interrupt_eqs.erase(it);
}

bool AgcEventDataPacked() {
	static const bool packed = [] {
		const char* v = std::getenv("KYTY_AGC_EVENT_DATA_PACKED");
		return v != nullptr && v[0] == '1';
	}();
	return packed;
}

// Every guest end-of-pipe interrupt, from Kyty's command processor or the native tracker, passes the
// PS5 kernel's dispatch here first. A context with bit 27 set belongs to the kernel: an EOP flip's
// (sceVideoOutSubmitEopFlip) submits that flip, and any other kernel-internal one is not the title's
// either. Only the rest reach the title's event queues.
void RenderContext::TriggerInterrupt(int event_id, uint32_t context_id) {
	if ((context_id & 0x08000000u) != 0) {
		if (m_video_out != nullptr && m_gpu != nullptr) {
			(void)m_video_out->EopFlip(context_id);
		}
		return;
	}

	std::vector<InterruptEqRegistration> registrations;
	{
		Common::LockGuard lock(m_interrupt_mutex);
		for (const auto& registration: m_interrupt_eqs) {
			if (registration.event_id == event_id) {
				registrations.push_back(registration);
			}
		}
	}

	const bool watch = NativeGpu::WwatchArmed();
	if (watch && registrations.empty()) {
		NativeGpu::WwatchIrq(event_id, context_id, 0, 0, -1);
	}
	// KYTY_AGC_EVENT_DATA_PACKED=1: the event data is (context_id << 16) | event_id (upstream 8adeaa1e);
	// unset: the bare context id, as before. Every registration here has registration.event_id == event_id.
	const bool packed = AgcEventDataPacked();
	for (const auto& registration: registrations) {
		if (watch) {
			(void)Sync::TakeInterruptMerge(); // forget an earlier trigger's
		}
		auto* data = packed ? reinterpret_cast<void*>((static_cast<uintptr_t>(context_id) << 16u) |
		                                              static_cast<uintptr_t>(registration.event_id))
		                    : reinterpret_cast<void*>(static_cast<uintptr_t>(context_id));
		const auto result = LibKernel::EventQueue::KernelTriggerEvent(
		    registration.eq, static_cast<uintptr_t>(registration.event_id),
		    LibKernel::EventQueue::KERNEL_EVFILT_GRAPHICS, data);
		if (watch) {
			NativeGpu::WwatchIrq(event_id, context_id, static_cast<uint32_t>(registrations.size()), result, Sync::TakeInterruptMerge());
		}
		if (result == LibKernel::KERNEL_ERROR_EBADF || result == LibKernel::KERNEL_ERROR_ENOENT) {
			DeleteInterruptEq(registration.eq, registration.event_id);
			continue;
		}
		EXIT_NOT_IMPLEMENTED(result != OK);
	}
}

} // namespace Libs::Graphics
