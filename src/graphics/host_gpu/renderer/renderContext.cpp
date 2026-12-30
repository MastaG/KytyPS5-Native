#include "graphics/host_gpu/renderer/renderContext.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/regionDefinitions.h"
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

RenderContext::RenderContext(GraphicContext& graphics)
    : m_graphics(graphics), m_command_scheduler(*this, graphics, CommandScheduler::Work::Flips) {
	EXIT_NOT_IMPLEMENTED(!Common::Thread::IsMainThread());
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
}

void RenderContext::UnmapMemory(uint64_t vaddr, uint64_t size) {
    const std::pair<uint64_t,uint64_t> range{vaddr,size};
    UnmapMemoryBatch(std::span(&range,1));
}

void RenderContext::UnmapMemoryBatch(std::span<const std::pair<uint64_t, uint64_t>> ranges) {
	if (ranges.empty()) {
		return;
	}
	const auto subtract = [this, ranges] {
		std::lock_guard lock(m_mapped_ranges_mutex);
		for (const auto& [vaddr, size]: ranges) {
			m_mapped_ranges.Subtract(vaddr, size);
		}
	};
	// Superkeka 00c83f40: an unmap in the AMM window does not wait for the GPU thread (it may be busy with a whole frame's
	// tail). KYTY_AMM_UNMAP_SYNC=1 sends these through the GPU thread as well.
	static const bool unmap_sync = [] {
		const char* v = std::getenv("KYTY_AMM_UNMAP_SYNC");
		return v != nullptr && v[0] == '1';
	}();
	if (!unmap_sync && NativeGpu::PrimaryRendering() && std::all_of(ranges.begin(), ranges.end(), [](const auto& range) {
		    return range.first >= LibKernel::Memory::kExtendedMemoryBase &&
		           range.first + range.second <= LibKernel::Memory::kExtendedMemoryBase + LibKernel::Memory::kExtendedMemorySize;
	    })) {
		subtract();
		return;
	}
	if (CommandScheduler::InDeferredOperation()) {
		EXIT("unsupported memory unmap from an asynchronous GPU completion\n");
	}
	// Elsewhere a copy the presenter has queued may still read the range: what waits for the GPU runs first.
	// KYTY_AMM_SKIP_PRESENT_DRAIN=1 leaves out completions that are only the presentation's.
	const auto unmap = [this, subtract] {
		static const bool isolate = [] {
			const char* v = std::getenv("KYTY_AMM_SKIP_PRESENT_DRAIN");
			return v != nullptr && v[0] == '1';
		}();
		if (m_command_scheduler.Active() &&
		    (isolate ? m_command_scheduler.HasPendingMemoryPriorityOperations() : m_command_scheduler.HasPendingPriorityOperations())) {
			const auto tick = m_command_scheduler.CurrentTick();
			m_command_scheduler.Finish();
			m_command_scheduler.WaitPriorityOperations(tick);
		}
		subtract();
	};
	if (m_gpu == nullptr || m_gpu->IsStopping()) {
		unmap();
		return;
	}
	m_gpu->SendCommandSync(unmap);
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
