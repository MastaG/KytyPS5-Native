#include "graphics/picture/framegen/mako/timeline.h"

namespace Picture::FrameGen::Mako {

bool Timeline::Create(int* fd) {
	VkExportSemaphoreCreateInfo shared {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
	shared.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkSemaphoreTypeCreateInfo type {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
	type.pNext         = &shared;
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	type.initialValue  = 0;
	VkSemaphoreCreateInfo info {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
	info.pNext = &type;
	{
		std::lock_guard lock(m_mutex);
		if (m_vk.vkCreateSemaphore(m_device, &info, nullptr, &m_semaphore) != VK_SUCCESS) m_semaphore = VK_NULL_HANDLE;
	}
	if (m_semaphore == VK_NULL_HANDLE) return false;
	VkSemaphoreGetFdInfoKHR get {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
	get.semaphore  = m_semaphore;
	get.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
	return m_vk.vkGetSemaphoreFdKHR(m_device, &get, fd) == VK_SUCCESS && *fd >= 0;
}

void Timeline::Destroy() {
	std::lock_guard lock(m_mutex);
	if (m_semaphore != VK_NULL_HANDLE) m_vk.vkDestroySemaphore(m_device, m_semaphore, nullptr);
	m_semaphore = VK_NULL_HANDLE;
	std::lock_guard waits(m_waits_mutex);
	m_awaited  = 0;
	m_released = false;
}

bool Timeline::Await(uint64_t value) {
	std::lock_guard lock(m_waits_mutex);
	if (!m_released) m_awaited = value;
	return !m_released;
}

void Timeline::Release() {
	std::lock_guard lock(m_mutex);
	uint64_t        last = 0;
	{
		std::lock_guard waits(m_waits_mutex);
		m_released = true;
		last       = m_awaited;
	}
	if (m_semaphore == VK_NULL_HANDLE || last == 0) return;
	uint64_t now = 0;
	if (m_vk.vkGetSemaphoreCounterValue(m_device, m_semaphore, &now) != VK_SUCCESS || now >= last) return;
	VkSemaphoreSignalInfo signal {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
	signal.semaphore = m_semaphore;
	signal.value     = last;
	(void)m_vk.vkSignalSemaphore(m_device, &signal);
}

bool Timeline::Stuck(int looks) {
	std::lock_guard lock(m_mutex);
	uint64_t        now = 0, last = 0;
	{
		std::lock_guard waits(m_waits_mutex);
		last = m_awaited;
	}
	const bool waits = m_semaphore != VK_NULL_HANDLE && last != 0 && m_vk.vkGetSemaphoreCounterValue(m_device, m_semaphore, &now) == VK_SUCCESS && now < last;
	const bool still = m_looks > 0 && now == m_seen;
	m_looks          = !waits ? 0 : still ? m_looks + 1 : 1;
	m_seen           = now;
	return m_looks > looks;
}

Timeline::Wait Timeline::WaitFor(uint64_t value, uint64_t ns) {
	std::lock_guard lock(m_mutex);
	if (m_semaphore == VK_NULL_HANDLE) return Wait::Gone;
	VkSemaphoreWaitInfo wait {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
	wait.semaphoreCount = 1;
	wait.pSemaphores    = &m_semaphore;
	wait.pValues        = &value;
	const VkResult r    = m_vk.vkWaitSemaphores(m_device, &wait, ns);
	return r == VK_SUCCESS ? Wait::Reached : r == VK_TIMEOUT ? Wait::NotYet : Wait::Gone;
}

} // namespace Picture::FrameGen::Mako
