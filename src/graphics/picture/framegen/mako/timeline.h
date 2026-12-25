// The timeline semaphore Kyty and mako-fg-host share: Kyty's submissions signal the inputs and wait for the generated frames, the program
// does the reverse (Protocol::Turns has the numbers). Any thread: the watch for the program's end may signal it.
#pragma once
#include "graphics/picture/framegen/mako/vulkanFunctions.h"

#include <cstdint>
#include <mutex>

namespace Picture::FrameGen::Mako {

class Timeline {
public:
	Timeline(const VulkanFunctions& functions, VkDevice device): m_vk(functions), m_device(device) {}

	bool Create(int* fd); // *fd: for the program, the caller closes it. False: none, or one that cannot be shared (Destroy frees it)
	void Destroy();       // the GPU is done with it

	VkSemaphore Handle() const { return m_semaphore; }
	// Asked before a submission waits for `value`, which the program is to signal. False: it is released already, and nobody would.
	[[nodiscard]] bool Await(uint64_t value);
	// The program will not signal any more: does it in its place, up to the last value a submission waits for. None may wait from here on.
	void Release();

	// For one who looks every now and then, always the same: a submission waits for the program, and it has signalled nothing for so many `looks`.
	// (Looks and not seconds: a machine that was suspended meanwhile is no hung program.)
	[[nodiscard]] bool Stuck(int looks);

	enum class Wait { Reached, NotYet, Gone };
	Wait WaitFor(uint64_t value, uint64_t ns); // Gone: destroyed, or the device was lost

private:
	const VulkanFunctions& m_vk;
	const VkDevice         m_device;
	std::mutex             m_mutex; // of the semaphore; WaitFor holds it for as long as it waits
	VkSemaphore            m_semaphore = VK_NULL_HANDLE;
	std::mutex             m_waits_mutex; // of the two below: the presenter is not to wait for WaitFor
	uint64_t               m_awaited  = 0;
	bool                   m_released = false;

	uint64_t m_seen  = 0; // Stuck's: the value at the last look, and at how many looks a submission waited with it there
	int      m_looks = 0;
};

} // namespace Picture::FrameGen::Mako
