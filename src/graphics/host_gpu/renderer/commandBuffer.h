#pragma once

#include "common/assert.h"
#include "common/common.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <array>
#include <cstdint>

namespace Libs::Graphics {

struct GraphicContext;
class RenderContext;
class CommandScheduler;

struct SubmitInfo {
	static constexpr uint32_t MaxSemaphores = 4;

	std::array<vk::Semaphore, MaxSemaphores>          wait_semaphores {};
	std::array<uint64_t, MaxSemaphores>               wait_ticks {};
	std::array<vk::PipelineStageFlags, MaxSemaphores> wait_stages {};
	std::array<vk::Semaphore, MaxSemaphores>          signal_semaphores {};
	std::array<uint64_t, MaxSemaphores>               signal_ticks {};
	uint32_t                                          num_wait_semaphores   = 0;
	uint32_t                                          num_signal_semaphores = 0;
	// On a detour (CommandScheduler) the signals come from the graphics queue, with the work, not from the scheduler's own queue behind it: for whoever submits to the graphics queue
	// itself and signals the same time line there next (LSFG's model), which must not go back.
	bool                                              signals_with_work     = false;

	void AddWait(vk::Semaphore semaphore, uint64_t tick = 1,
	             vk::PipelineStageFlags stage = vk::PipelineStageFlagBits::eAllCommands) {
		EXIT_IF(semaphore == nullptr || num_wait_semaphores >= MaxSemaphores);
		wait_semaphores[num_wait_semaphores] = semaphore;
		wait_ticks[num_wait_semaphores]      = tick;
		wait_stages[num_wait_semaphores++]   = stage;
	}

	void AddSignal(vk::Semaphore semaphore, uint64_t tick = 1) {
		EXIT_IF(semaphore == nullptr || num_signal_semaphores >= MaxSemaphores);
		signal_semaphores[num_signal_semaphores] = semaphore;
		signal_ticks[num_signal_semaphores++]    = tick;
	}
};

// The scheduler's current Vulkan command buffer. The object stays the same while the buffer behind it is submitted and
// replaced (a wait of a stream buffer can do that), so take Handle() anew after anything that may wait.
class CommandBuffer {
public:
	~CommandBuffer() = default;

	KYTY_CLASS_NO_COPY(CommandBuffer);

	[[nodiscard]] bool IsInvalid() const noexcept { return m_buffer == nullptr; }

	[[nodiscard]] vk::CommandBuffer Handle() const;
	// True once anything took the handle to record since Begin.
	[[nodiscard]] bool Used() const noexcept { return m_used; }
	[[nodiscard]] GraphicContext&   GetGraphics() const noexcept { return m_graphics; }
	[[nodiscard]] RenderContext&    GetContext() const noexcept { return m_context; }

private:
	explicit CommandBuffer(CommandScheduler& scheduler);

	void Begin();
	void End() const;

	RenderContext&    m_context;
	GraphicContext&   m_graphics;
	vk::CommandBuffer m_buffer = nullptr;
	mutable bool      m_used   = false;

	friend class CommandScheduler;
};

} // namespace Libs::Graphics
