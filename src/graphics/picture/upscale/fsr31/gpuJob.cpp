#include "graphics/picture/upscale/fsr31/gpuJob.h"

#include "graphics/picture/base/base.h"

namespace Picture::Upscale::Fsr31 {
namespace {
bool Over(VkResult wait) { // the job is: its fence says so, or the device is lost and with it all work
	return wait == VK_SUCCESS || wait == VK_ERROR_DEVICE_LOST;
}
} // namespace

bool GpuJob::Did(VkResult r, const char* what) {
	const bool did = device_.Short().Did(r);
	if (!did) LogJson("{\"event\":\"fsr3_error\",\"what\":\"%s\",\"result\":%d}", what, static_cast<int>(r));
	return did;
}

GpuJob::~GpuJob() {
	const DeviceFunctions& vk = device_.Vk();
	if (clock_ != VK_NULL_HANDLE) vk.vkDestroyQueryPool(device_.Get(), clock_, nullptr);
	if (fence_ != VK_NULL_HANDLE) vk.vkDestroyFence(device_.Get(), fence_, nullptr);
	if (pool_ != VK_NULL_HANDLE) vk.vkDestroyCommandPool(device_.Get(), pool_, nullptr);
}

bool GpuJob::Make() {
	const DeviceFunctions&  vk     = device_.Vk();
	const VkDevice          device = device_.Get();
	VkCommandPoolCreateInfo pool {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pool.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	pool.queueFamilyIndex = device_.Family();
	bool ok               = Did(vk.vkCreateCommandPool(device, &pool, nullptr, &pool_), "vkCreateCommandPool");

	VkCommandBufferAllocateInfo command {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	command.commandPool        = pool_;
	command.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	command.commandBufferCount = 1;
	ok                         = ok && Did(vk.vkAllocateCommandBuffers(device, &command, &command_), "vkAllocateCommandBuffers");

	const VkFenceCreateInfo fence {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	ok = ok && Did(vk.vkCreateFence(device, &fence, nullptr, &fence_), "vkCreateFence");

	VkQueryPoolCreateInfo clock {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
	clock.queryType  = VK_QUERY_TYPE_TIMESTAMP;
	clock.queryCount = 2;
	if (device_.Timestamps()) ok = ok && Did(vk.vkCreateQueryPool(device, &clock, nullptr, &clock_), "vkCreateQueryPool");
	return ok;
}

VkCommandBuffer GpuJob::Begin() {
	VkCommandBufferBeginInfo info {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	info.flags    = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	const bool ok = Did(device_.Vk().vkResetCommandPool(device_.Get(), pool_, 0), "vkResetCommandPool") &&
	                Did(device_.Vk().vkBeginCommandBuffer(command_, &info), "vkBeginCommandBuffer");
	return ok ? command_ : VK_NULL_HANDLE;
}

void GpuJob::StartClock() {
	if (clock_ == VK_NULL_HANDLE) return;
	device_.Vk().vkCmdResetQueryPool(command_, clock_, 0, 2);
	device_.Vk().vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, clock_, 0);
}

void GpuJob::StopClock() {
	if (clock_ != VK_NULL_HANDLE) device_.Vk().vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, clock_, 1);
}

bool GpuJob::End() {
	return Did(device_.Vk().vkEndCommandBuffer(command_), "vkEndCommandBuffer");
}

bool GpuJob::Submit() {
	VkSubmitInfo info {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	info.commandBufferCount = 1;
	info.pCommandBuffers    = &command_;
	runs_ = Did(device_.Vk().vkResetFences(device_.Get(), 1, &fence_), "vkResetFences") &&
	        Did(device_.Vk().vkQueueSubmit(device_.Queue(), 1, &info, fence_), "vkQueueSubmit");
	return runs_;
}

bool GpuJob::Wait(uint64_t id, const std::function<bool()>& wanted) {
	VkResult r;
	do {
		r = device_.Vk().vkWaitForFences(device_.Get(), 1, &fence_, VK_TRUE, kWaitNs);
	} while (r == VK_TIMEOUT && wanted());
	runs_            = !Over(r);
	if (device_.Short().Did(r)) return true;
	LogJson("{\"event\":\"fsr3_error\",\"what\":\"fence\",\"result\":%d,\"invocation\":%llu}", static_cast<int>(r), static_cast<unsigned long long>(id));
	return false;
}

bool GpuJob::Done(uint64_t limit_ns) {
	runs_ = runs_ && !Over(device_.Vk().vkWaitForFences(device_.Get(), 1, &fence_, VK_TRUE, limit_ns));
	return !runs_;
}

float GpuJob::GpuMs() {
	if (clock_ == VK_NULL_HANDLE) return 0;
	uint64_t       ticks[2] {};
	const VkResult r = device_.Vk().vkGetQueryPoolResults(device_.Get(), clock_, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
	if (r != VK_SUCCESS || ticks[1] < ticks[0]) return 0;
	return static_cast<float>(static_cast<double>(ticks[1] - ticks[0]) * device_.TickNs() * 1e-6);
}

} // namespace Picture::Upscale::Fsr31
