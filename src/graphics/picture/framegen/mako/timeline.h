// The timeline semaphore Kyty and mako-fg-host share: Kyty's submissions signal the inputs and wait for the generated frames, the program
// does the reverse (Protocol::Turns has the numbers). Any thread: the watch for the program's end may signal it.
#pragma once
#include "graphics/picture/framegen/mako/vulkanFunctions.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace Picture::FrameGen::Mako {

class Timeline {
public:
	Timeline(const VulkanFunctions& functions, VkDevice device): m_vk(functions), m_device(device) {}

	bool Create(int* fd); // *fd: for the program, the caller closes it. False: none, or one that cannot be shared (Destroy frees it)
	void Destroy();       // the GPU is done with it

	VkSemaphore Handle() const { return m_semaphore; }
	// A submission waits for `value`.
	void Awaited(uint64_t value) { m_awaited = value; }
	// The program will not signal any more: does it in its place, up to the last value a submission waits for.
	void Release();

	enum class Wait { Reached, NotYet, Gone };
	Wait WaitFor(uint64_t value, uint64_t ns); // Gone: destroyed, or the device was lost

private:
	const VulkanFunctions& m_vk;
	const VkDevice         m_device;
	std::mutex             m_mutex;
	VkSemaphore            m_semaphore = VK_NULL_HANDLE;
	std::atomic<uint64_t>  m_awaited {0}; // (no lock: WaitFor holds it for as long as it waits)
};

} // namespace Picture::FrameGen::Mako
