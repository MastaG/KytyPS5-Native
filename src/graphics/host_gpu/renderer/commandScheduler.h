#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_

#include "common/common.h"
#include "common/threads.h"
#include "common/uniqueFunction.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace Libs::Graphics {

class CommandScheduler {
public:
	// On the queue that is asked for, if the device has it (GraphicContext::present_queue, flip_queue), else the graphics queue. What needs that one makes a detour
	// (BeginCommand), in the order in which it was submitted, and all of it on this scheduler's one time line.
	enum class Work : uint8_t { Graphics, Presents, Flips };
	CommandScheduler(RenderContext& context, GraphicContext& graphics, Work work = Work::Graphics);
	~CommandScheduler();
	KYTY_CLASS_NO_COPY(CommandScheduler);

	void           Begin();
	void           Flush();
	void           Flush(SubmitInfo& submit);
	void           Finish();
	// `graphics`: draws, blits and the like will be recorded, which a compute queue cannot run. On the graphics queue it makes no difference.
	CommandBuffer& BeginCommand(bool graphics = false) { return BeginCommand(graphics, Behind::All); }
	// What a detour waits for on the scheduler's own queue. All: whatever was submitted here before it. Named: only the submissions that were named with Needs while it was recorded, once
	// DetoursWaitForNamed is on; whoever asks for it names one for everything that both queues touch.
	enum class Behind : uint8_t { All, Named };
	CommandBuffer& BeginCommand(bool graphics, Behind behind);
	// What is being recorded touches something that the submission `tick` touched last. To read it on both sides counts too: either may have changed an image's layout.
	void Needs(uint64_t tick);
	void DetoursWaitForNamed(bool on) noexcept { m_named_only = on; }
	// For a scheduler that always has a command buffer open (Begin): what follows needs the graphics queue. What was recorded so far goes ahead of it.
	void NeedGraphics();
	// After BeginCommand, instead of Submit: nothing was recorded, and nothing is submitted. False: something was.
	[[nodiscard]] bool DropUnused();
	[[nodiscard]] bool     OwnQueue() const noexcept { return m_detour_pool != nullptr; } // not the graphics queue
	[[nodiscard]] uint32_t QueueFamily() const noexcept { return m_family; }
	// Of the queue that will run what is being recorded: another one on a detour.
	[[nodiscard]] uint32_t RecordingFamily() const noexcept { return m_recording_family; }
	// Everything makes the detour from the next command buffer on, or what asks for it alone.
	void AllOverGraphics(bool all) noexcept { m_all_over_graphics = all; }
	[[nodiscard]] bool AllGoesOverGraphics() const noexcept { return m_all_over_graphics; }
	[[nodiscard]] uint64_t Detours() const noexcept { return m_detours.load(std::memory_order_relaxed); } // so far; any thread
	[[nodiscard]] uint64_t DetoursThatWaited() const noexcept { return m_detours_waited.load(std::memory_order_relaxed); } // ... for the own queue
	// The next submission here waits on the GPU for what `other` has submitted, up to `tick`. For two schedulers with one queue its order is enough: nothing happens.
	void After(CommandScheduler& other, uint64_t tick);
	uint64_t       Submit(SubmitInfo submit = {});
	// Deferred callbacks can observe an externally owned drain, but cannot initiate shutdown:
	// the priority runner cannot join itself.
	void                      Shutdown();
	void                      Wait(uint64_t tick);
	void                      PopPendingOperations();
	void                      DrainPriorityOperations();
	void                      WaitPriorityOperations(uint64_t tick);
	// Guest-memory completions use the priority queue; normal callbacks maintain GPU resources.
	void                      DeferOperation(Common::UniqueFunction<void>&& operation);
	void                      DeferPriorityOperation(Common::UniqueFunction<void>&& operation);
    // Only completions of the presenter's own: of a frame, or of the copy of a display buffer, whose label goes to 0 then. No other writes to guest memory.
    void DeferPresentationCompletion(Common::UniqueFunction<void>&& operation);
    [[nodiscard]] bool HasPendingMemoryPriorityOperations();
	[[nodiscard]] bool        HasPendingPriorityOperations();
	[[nodiscard]] static bool InDeferredOperation() noexcept;

	[[nodiscard]] bool Active() const noexcept { return m_active; }
	void                           CheckActive() const;
	CommandBuffer&                 Current();
	[[nodiscard]] uint64_t         CurrentTick() const noexcept { return m_master.CurrentTick(); }
	[[nodiscard]] bool             IsFree(uint64_t tick);
	[[nodiscard]] MasterSemaphore& GetMasterSemaphore() noexcept { return m_master; }
	[[nodiscard]] RenderContext&   Context() const noexcept { return m_context; }
	[[nodiscard]] GraphicContext&  Graphics() const noexcept { return m_graphics; }

private:
	class CommandPool {
	public:
		CommandPool(GraphicContext& graphics, MasterSemaphore& master, uint32_t family);
		~CommandPool();
		KYTY_CLASS_NO_COPY(CommandPool);

		vk::CommandBuffer Commit();

	private:
		static constexpr size_t GrowStep = 4;

		size_t Grow();

		GraphicContext&                m_graphics;
		MasterSemaphore&               m_master;
		vk::CommandPool                m_pool = nullptr;
		std::vector<vk::CommandBuffer> m_buffers;
		std::vector<uint64_t>          m_ticks;
		size_t                         m_hint = 0;
	};

	enum class OperationState { Open, Draining, Closed };

	struct PendingOperation {
		Common::UniqueFunction<void> callback;
		uint64_t                     tick = 0;
	};

	void BeginNext();
	[[nodiscard]] uint64_t DetourWaitsFor();
	[[nodiscard]] bool     WasDetour(uint64_t tick) const;
	void Send(vk::Queue queue, const SubmitInfo& submit, vk::CommandBuffer buffer, uint64_t tick);
	void PriorityOperationsThread(std::stop_token stop);
	void QueueOperation(Common::UniqueFunction<void>&& operation, bool priority, bool presentation = false);
	void RunOperation(Common::UniqueFunction<void>&& operation);

	MasterSemaphore              m_master;
	RenderContext&               m_context;
	GraphicContext&              m_graphics;
	vk::Queue                    m_queue       = nullptr;
	Common::Mutex*               m_queue_mutex = nullptr;
	uint32_t                     m_family      = 0;
	CommandPool                  m_command_pool;
	std::unique_ptr<CommandPool> m_detour_pool;           // of the graphics queue; only with a queue of its own
	vk::Semaphore                m_detour_done = nullptr; // a time line: the tick whose detour is over
	bool                         m_on_detour   = false;   // what is being recorded goes that way
	bool                         m_all_over_graphics = false;
	uint32_t                     m_recording_family  = m_family;
	uint64_t                     m_last_own       = 0;    // the tick of the last submission whose commands the own queue runs
	uint64_t                     m_graphics_after = 0;    // what the graphics queue runs from now on comes after the own queue's submissions up to this tick
	uint64_t                     m_detour_ticks   = 0;    // bit n: the submission before the last n ones was a detour
	Behind                       m_behind         = Behind::All;
	bool                         m_named_only     = false;
	uint64_t                     m_needs          = 0;    // Needs: the latest
	std::atomic<uint64_t>        m_detours {0}, m_detours_waited {0};
	vk::Semaphore                m_after       = nullptr; // After: the other's time line, and how far
	uint64_t                     m_after_tick  = 0;
	CommandBuffer                m_command;
	bool                         m_active = false; // Begin has been called
	std::queue<PendingOperation> m_pending_operations;
	std::queue<PendingOperation> m_priority_operations;
	std::mutex                   m_operation_mutex;
	std::condition_variable      m_operation_available;
	std::jthread                 m_priority_thread;
	uint64_t                     m_priority_active_tick = 0; // 0 while none runs
	OperationState               m_operation_state      = OperationState::Open;
	uint64_t                     m_deferred_tick        = 0; // tick of the last deferred operation
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_
