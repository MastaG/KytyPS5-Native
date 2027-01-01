#include "graphics/host_gpu/renderer/commandScheduler.h"

#include "common/assert.h"
#include "common/debugCounters.h"
#include "graphics/host_gpu/graphicContext.h"

#include <utility>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <unordered_map>

namespace Libs::Graphics {

static thread_local CommandScheduler* g_deferred_callback_scheduler = nullptr;

// Separate metadata to retain the class and queued-operation ABI in the incremental build.
// Access under the scheduler's operation mutex, then the registry mutex. Count includes
// queued and running presentation callbacks until their final action finishes.
static std::mutex g_presentation_counts_mutex;
static std::unordered_map<const CommandScheduler*, size_t> g_presentation_counts;

static void AddPresentation(const CommandScheduler* scheduler) {
    std::lock_guard lock(g_presentation_counts_mutex);
    ++g_presentation_counts[scheduler];
}
static void RemovePresentation(const CommandScheduler* scheduler) {
    std::lock_guard lock(g_presentation_counts_mutex);
    auto it=g_presentation_counts.find(scheduler);
    EXIT_IF(it==g_presentation_counts.end() || it->second==0);
    if(--it->second==0) g_presentation_counts.erase(it);
}
static size_t CountPresentation(const CommandScheduler* scheduler) {
    std::lock_guard lock(g_presentation_counts_mutex);
    auto it=g_presentation_counts.find(scheduler);
    return it==g_presentation_counts.end()?0:it->second;
}

CommandScheduler::CommandPool::CommandPool(GraphicContext& graphics, MasterSemaphore& master, uint32_t family)
    : m_graphics(graphics), m_master(master) {
	EXIT_IF(family == static_cast<uint32_t>(-1));
	vk::CommandPoolCreateInfo create {};
	create.queueFamilyIndex = family;
	create.flags            = vk::CommandPoolCreateFlagBits::eTransient |
	                          vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
	const auto result       = graphics.device.createCommandPool(&create, nullptr, &m_pool);
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess || m_pool == nullptr);
}

CommandScheduler::CommandPool::~CommandPool() {
	m_graphics.device.destroyCommandPool(m_pool, nullptr);
}

size_t CommandScheduler::CommandPool::Grow() {
	const auto first = m_ticks.size();
	m_ticks.resize(first + GrowStep);
	m_buffers.resize(first + GrowStep);

	vk::CommandBufferAllocateInfo allocate {};
	allocate.commandPool        = m_pool;
	allocate.level              = vk::CommandBufferLevel::ePrimary;
	allocate.commandBufferCount = static_cast<uint32_t>(GrowStep);
	EXIT_IF(m_graphics.device.allocateCommandBuffers(&allocate, m_buffers.data() + first) !=
	        vk::Result::eSuccess);
	return first;
}

vk::CommandBuffer CommandScheduler::CommandPool::Commit() {
	auto       gpu_tick = m_master.KnownGpuTick();
	const auto search   = [this, &gpu_tick](size_t begin, size_t end) -> std::optional<size_t> {
		for (size_t index = begin; index < end; ++index) {
			if (gpu_tick >= m_ticks[index]) {
				m_ticks[index] = m_master.CurrentTick();
				return index;
			}
		}
		return std::nullopt;
	};

	auto found = search(m_hint, m_ticks.size());
	if (!found) {
		m_master.Refresh();
		gpu_tick = m_master.KnownGpuTick();
		found    = search(m_hint, m_ticks.size());
	}
	if (!found) {
		found = search(0, m_hint);
	}
	if (!found) {
		found           = Grow();
		m_ticks[*found] = m_master.CurrentTick();
	}

	m_hint = (*found + 1) % m_ticks.size();
	return m_buffers[*found];
}

bool CommandScheduler::InDeferredOperation() noexcept {
	return g_deferred_callback_scheduler != nullptr;
}

namespace {
vk::Queue QueueFor(const GraphicContext& graphics, CommandScheduler::Work work) {
	const vk::Queue own = work == CommandScheduler::Work::Presents ? graphics.present_queue : work == CommandScheduler::Work::Flips ? graphics.flip_queue : nullptr;
	return own != nullptr ? own : graphics.queue;
}
} // namespace

CommandScheduler::CommandScheduler(RenderContext& context, GraphicContext& graphics, Work work)
    : m_master(graphics), m_context(context), m_graphics(graphics), m_queue(QueueFor(graphics, work)),
      m_queue_mutex(m_queue == graphics.queue ? &graphics.queue_mutex : work == Work::Flips ? &graphics.flip_queue_mutex : &graphics.present_queue_mutex),
      m_family(m_queue == graphics.queue ? graphics.queue_family : graphics.present_queue_family),
      m_command_pool(graphics, m_master, m_family), m_command(*this),
      m_priority_thread([this](std::stop_token stop) { PriorityOperationsThread(stop); }) {
	if (m_queue == graphics.queue) return;
	m_detour_pool = std::make_unique<CommandPool>(graphics, m_master, graphics.queue_family);
	vk::SemaphoreTypeCreateInfo type {};
	type.semaphoreType = vk::SemaphoreType::eTimeline;
	vk::SemaphoreCreateInfo create {};
	create.pNext = &type;
	EXIT_IF(graphics.device.createSemaphore(&create, nullptr, &m_detour_done) != vk::Result::eSuccess);
}

CommandScheduler::~CommandScheduler() {
	Shutdown();
	if (m_detour_done != nullptr) m_graphics.device.destroySemaphore(m_detour_done, nullptr);
}

void CommandScheduler::Shutdown() {
	{
		std::unique_lock lock(m_operation_mutex);
		if (m_operation_state == OperationState::Closed) {
			return;
		}
		if (g_deferred_callback_scheduler == this) {
			EXIT_IF(m_operation_state == OperationState::Open);
			// A priority callback cannot join its own runner, while a normal callback can be
			// executing inside the shutdown owner's final PopPendingOperations. The owning
			// thread will finish shutdown after this callback returns.
			return;
		}
		if (m_operation_state == OperationState::Draining) {
			m_operation_available.wait(
			    lock, [this] { return m_operation_state == OperationState::Closed; });
			return;
		}
		m_operation_state = OperationState::Draining;
	}
	if (!m_command.IsInvalid()) {
		Submit();
	}
	m_master.Wait(CurrentTick() - 1);
	PopPendingOperations();
	DrainPriorityOperations();
	m_priority_thread.request_stop();
	m_operation_available.notify_all();
	if (m_priority_thread.joinable()) {
		m_priority_thread.join();
	}
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(!m_pending_operations.empty() || !m_priority_operations.empty() ||
		        m_priority_active_tick != 0);
		m_operation_state = OperationState::Closed;
	}
	m_operation_available.notify_all();
}

void CommandScheduler::Begin() {
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(m_operation_state != OperationState::Open);
	}
	m_active = true;

	if (m_command.IsInvalid()) {
		BeginNext();
	}
}

void CommandScheduler::Flush() {
	SubmitInfo submit;
	Flush(submit);
}

void CommandScheduler::Flush(SubmitInfo& submit) {
	// The command processor flushes after every label, interrupt and suspend point. When nothing was
	// recorded (always so while the BC-250 native path renders), the submission would only cost a
	// CS ioctl, so the command buffer stays open unless something waits on its tick.
	static const bool keep_empty = [] {
		const char* v = std::getenv("KYTY_KEEP_EMPTY_SUBMITS");
		return v != nullptr && v[0] == '1';
	}();
	if (!keep_empty && !m_command.IsInvalid() && !m_command.Used() && submit.num_wait_semaphores == 0 &&
	    submit.num_signal_semaphores == 0) {
		std::lock_guard lock(m_operation_mutex);
		if (m_deferred_tick != CurrentTick()) {
			return;
		}
	}
	Submit(submit);
	BeginNext();
}

void CommandScheduler::Finish() {
	CheckActive();
	if (!m_command.IsInvalid()) {
		Submit();
	}
	m_master.Wait(CurrentTick() - 1);
	BeginNext();
	PopPendingOperations();
}

void CommandScheduler::Wait(uint64_t tick) {
	EXIT_IF(tick > CurrentTick());
	if (tick == CurrentTick()) {
		CheckActive();
		// A stream-buffer wrap can wait while a draw is being prepared through a reference to
		// Current(). The wrapper stays stable while its pooled Vulkan buffer is retired. Deferred
		// resources are released only at the next GPU operation boundary.
		const bool detour         = m_on_detour; // (what is still to come needs the graphics queue as well)
		const auto submitted_tick = Submit();
		EXIT_IF(submitted_tick != tick);
		m_master.Wait(tick);
		BeginCommand(detour);
	} else {
		m_master.Wait(tick);
	}
}

void CommandScheduler::PopPendingOperations() {
	m_master.Refresh();
	for (;;) {
		PendingOperation operation;
		{
			std::lock_guard lock(m_operation_mutex);
			if (m_pending_operations.empty() ||
			    !m_master.IsFree(m_pending_operations.front().tick)) {
				return;
			}
			operation = std::move(m_pending_operations.front());
			m_pending_operations.pop();
		}
		WaitPriorityOperations(operation.tick);
		RunOperation(std::move(operation.callback));
	}
}

void CommandScheduler::DeferOperation(Common::UniqueFunction<void>&& operation) {
	QueueOperation(std::move(operation), false);
}

void CommandScheduler::DeferPriorityOperation(Common::UniqueFunction<void>&& operation) {
	QueueOperation(std::move(operation), true);
}

void CommandScheduler::DeferPresentationCompletion(Common::UniqueFunction<void>&& operation) {
    QueueOperation(std::move(operation),true,true);
}

void CommandScheduler::QueueOperation(Common::UniqueFunction<void>&& operation, bool priority, bool presentation) {
	CheckActive();
	EXIT_IF(!operation);
	std::unique_lock lock(m_operation_mutex);
	if (m_operation_state == OperationState::Open) {
        if (presentation) {
            EXIT_IF(!priority);
            AddPresentation(this);
            operation = [this, callback=std::move(operation)]() mutable {
                callback();
                // Remove before the active tick is cleared. A concurrent reader may
                // conservatively see this completed callback as memory-affecting.
                RemovePresentation(this);
            };
        }
		auto& queue = priority ? m_priority_operations : m_pending_operations;
		queue.push({std::move(operation), CurrentTick()});
		m_deferred_tick = CurrentTick();
		lock.unlock();
		if (priority) {
			m_operation_available.notify_one();
		}
		return;
	}
	if (g_deferred_callback_scheduler != this) {
		m_operation_available.wait(lock,
		                           [this] { return m_operation_state == OperationState::Closed; });
	}
	lock.unlock();
	operation();
}

bool CommandScheduler::HasPendingMemoryPriorityOperations() {
    std::lock_guard lock(m_operation_mutex);
    const size_t total=m_priority_operations.size()+(m_priority_active_tick!=0);
    const size_t presentation=CountPresentation(this);
    // Any unknown/memory completion retains the original full drain. A count
    // mismatch is conservative too.
    return total!=presentation;
}

bool CommandScheduler::HasPendingPriorityOperations() {
	std::lock_guard lock(m_operation_mutex);
	return !m_priority_operations.empty() || m_priority_active_tick != 0;
}

void CommandScheduler::PriorityOperationsThread(std::stop_token stop) {
	while (!stop.stop_requested()) {
		PendingOperation operation;
		{
			std::unique_lock lock(m_operation_mutex);
			m_operation_available.wait(lock, [this, &stop] {
				return stop.stop_requested() || !m_priority_operations.empty();
			});
			if (stop.stop_requested()) {
				return;
			}
			operation = std::move(m_priority_operations.front());
			m_priority_operations.pop();
			m_priority_active_tick = operation.tick;
		}
		m_master.Wait(operation.tick);
		if (!stop.stop_requested()) {
			RunOperation(std::move(operation.callback));
		}
		{
			std::lock_guard lock(m_operation_mutex);
			m_priority_active_tick = 0;
		}
		m_operation_available.notify_all();
	}
}

void CommandScheduler::DrainPriorityOperations() {
	EXIT_IF(g_deferred_callback_scheduler == this);
	std::unique_lock lock(m_operation_mutex);
	m_operation_available.wait(
	    lock, [this] { return m_priority_operations.empty() && m_priority_active_tick == 0; });
}

void CommandScheduler::WaitPriorityOperations(uint64_t tick) {
	EXIT_IF(g_deferred_callback_scheduler == this);
	std::unique_lock lock(m_operation_mutex);
	m_operation_available.wait(lock, [this, tick] {
		const bool active_before_or_at =
		    m_priority_active_tick != 0 && m_priority_active_tick <= tick;
		const bool queued_before_or_at =
		    !m_priority_operations.empty() && m_priority_operations.front().tick <= tick;
		return !active_before_or_at && !queued_before_or_at;
	});
}

void CommandScheduler::RunOperation(Common::UniqueFunction<void>&& operation) {
	auto* previous                = g_deferred_callback_scheduler;
	g_deferred_callback_scheduler = this;
	operation();
	g_deferred_callback_scheduler = previous;
}

bool CommandScheduler::IsFree(uint64_t tick) {
	if (m_master.IsFree(tick)) {
		return true;
	}
	m_master.Refresh();
	return m_master.IsFree(tick);
}

void CommandScheduler::CheckActive() const {
	EXIT_IF(!Active());
}

CommandBuffer& CommandScheduler::Current() {
	EXIT_IF(m_command.IsInvalid());
	return m_command;
}

CommandBuffer& CommandScheduler::BeginCommand(bool graphics, Behind behind) {
	EXIT_IF(!m_command.IsInvalid());
	m_behind           = behind;
	m_needs            = 0;
	m_on_detour        = (graphics || m_all_over_graphics) && m_detour_pool != nullptr;
	m_recording_family = m_on_detour ? m_graphics.queue_family : m_family;
	m_command.m_buffer = (m_on_detour ? *m_detour_pool : m_command_pool).Commit();
	m_command.Begin();
	return m_command;
}

void CommandScheduler::Send(vk::Queue queue, const SubmitInfo& submit, vk::CommandBuffer buffer, uint64_t tick) {
	vk::TimelineSemaphoreSubmitInfo timeline_info {};
	timeline_info.waitSemaphoreValueCount   = submit.num_wait_semaphores;
	timeline_info.pWaitSemaphoreValues      = submit.wait_ticks.data();
	timeline_info.signalSemaphoreValueCount = submit.num_signal_semaphores;
	timeline_info.pSignalSemaphoreValues    = submit.signal_ticks.data();

	vk::SubmitInfo submit_info {};
	submit_info.pNext                = &timeline_info;
	submit_info.waitSemaphoreCount   = submit.num_wait_semaphores;
	submit_info.pWaitSemaphores      = submit.wait_semaphores.data();
	submit_info.pWaitDstStageMask    = submit.wait_stages.data();
	submit_info.commandBufferCount   = buffer != nullptr ? 1 : 0;
	submit_info.pCommandBuffers      = &buffer;
	submit_info.signalSemaphoreCount = submit.num_signal_semaphores;
	submit_info.pSignalSemaphores    = submit.signal_semaphores.data();

	const auto result = queue.submit(1, &submit_info, nullptr);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::QueueSubmits);
	if (result != vk::Result::eSuccess) {
		EXIT("vkQueueSubmit failed: %s, tick=%" PRIu64 "\n", vk::to_string(result).c_str(), tick);
	}
}

void CommandScheduler::NeedGraphics() {
	if (!OwnQueue() || m_on_detour) return;
	CheckActive();
	if (!DropUnused()) Submit();
	BeginCommand(true);
}

bool CommandScheduler::DropUnused() {
	EXIT_IF(m_command.IsInvalid());
	if (m_command.Used()) return false;
	m_command.End(); // (its buffer goes back unsubmitted: the pool gives it out again once this tick is over)
	m_command.m_buffer = nullptr;
	return true;
}

void CommandScheduler::After(CommandScheduler& other, uint64_t tick) {
	if (m_queue == other.m_queue || tick <= m_after_tick || other.IsFree(tick)) return;
	EXIT_IF(m_after != nullptr && m_after != other.m_master.Handle()); // (one other at a time)
	EXIT_IF(tick >= other.CurrentTick());                              // (not submitted yet: the queue would stand, for good if the other waits for this one)
	m_after      = other.m_master.Handle();
	m_after_tick = tick;
}

// (False too for one so long ago that nobody knows any more: it is waited for then.)
bool CommandScheduler::WasDetour(uint64_t tick) const {
	const uint64_t back = CurrentTick() - 1 - tick;
	return tick != 0 && tick < CurrentTick() && back < 64 && ((m_detour_ticks >> back) & 1u) != 0;
}

void CommandScheduler::Needs(uint64_t tick) {
	EXIT_IF(m_command.IsInvalid() || tick > CurrentTick());
	if (!m_on_detour || tick == CurrentTick()) return; // (these commands themselves)
	if (WasDetour(tick)) return;                       // (the graphics queue's order. What that one needed in its turn it waited for)
	m_needs = std::max(m_needs, tick);
}

// The tick up to which the detour that is being submitted waits for the own queue; 0: it does not. What an earlier one waited for holds for all behind it on the graphics queue. That the one right
// before was a detour says nothing by itself: it may have waited for less.
uint64_t CommandScheduler::DetourWaitsFor() {
	const bool     named = m_named_only && m_behind == Behind::Named;
	const uint64_t tick  = named ? m_needs : m_last_own;
	if (tick <= m_graphics_after || (named && IsFree(tick))) return 0;
	m_graphics_after = tick;
	return tick;
}

uint64_t CommandScheduler::Submit(SubmitInfo submit) {
	EXIT_IF(m_command.IsInvalid());
	if (const auto after = std::exchange(m_after, nullptr); after != nullptr) submit.AddWait(after, std::exchange(m_after_tick, 0));

	m_command.End();
	auto buffer = m_command.m_buffer;
	EXIT_IF(m_queue == nullptr);
	uint64_t tick;
	if (std::exchange(m_on_detour, false)) {
		// The graphics queue runs it, behind what it needs of the own queue (Behind); and a submission without commands takes its place on the scheduler's own queue: what comes after it
		// waits for it, and its tick comes in its turn. So a tick that is reached says of everything up to it that it is done, on either queue, also where the detour did not wait for what was
		// before it: a signal comes after all that its queue was given earlier, and that is every pass and, by the submissions like this one, every detour. (One thread submits here at a time.)
		tick = m_master.NextTick();
		SubmitInfo detour = submit;
		if (submit.signals_with_work) {
			submit.num_signal_semaphores = 0;
		} else {
			detour.num_signal_semaphores = 0;
		}
		// Never for another detour, whose tick the own queue signals: that would take the way over both queues, and the title's frame would get in between: the second of two such submissions
		// for a picture then came a frame late.
		if (const uint64_t after = DetourWaitsFor(); after != 0) {
			detour.AddWait(m_master.Handle(), after);
			m_detours_waited.fetch_add(1, std::memory_order_relaxed);
		}
		m_detour_ticks = (m_detour_ticks << 1u) | 1u;
		detour.AddSignal(m_detour_done, tick);
		m_detours.fetch_add(1, std::memory_order_relaxed);
		{
			Common::LockGuard lock(m_graphics.queue_mutex);
			Send(m_graphics.queue, detour, buffer, tick);
		}
		submit.num_wait_semaphores = 0;
		submit.AddWait(m_detour_done, tick);
		submit.AddSignal(m_master.Handle(), tick);
		Common::LockGuard lock(*m_queue_mutex);
		Send(m_queue, submit, nullptr, tick);
	} else {
		Common::LockGuard lock(*m_queue_mutex);
		tick = m_master.NextTick();
		m_last_own     = tick;
		m_detour_ticks = m_detour_ticks << 1u;
		submit.AddSignal(m_master.Handle(), tick);
		Send(m_queue, submit, buffer, tick);
	}

	m_command.m_buffer = nullptr;
	return tick;
}

void CommandScheduler::BeginNext() {
	CheckActive();
	BeginCommand();
}

} // namespace Libs::Graphics
