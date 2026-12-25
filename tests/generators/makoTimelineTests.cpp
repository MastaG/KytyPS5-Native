// The timeline shared with MAKO FG's program when that program ends: no submission may be left waiting for it.
#include "graphics/picture/framegen/mako/timeline.h"
#include "picture/check.h"

#include <atomic>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

using Picture::FrameGen::Mako::Timeline;

namespace {
std::atomic<uint64_t> g_value;

Picture::FrameGen::Mako::VulkanFunctions Functions() {
	Picture::FrameGen::Mako::VulkanFunctions f;
	f.vkCreateSemaphore = [](VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore* out) {
		*out    = reinterpret_cast<VkSemaphore>(0x99);
		g_value = 0;
		return VK_SUCCESS;
	};
	f.vkDestroySemaphore  = [](VkDevice, VkSemaphore, const VkAllocationCallbacks*) {};
	f.vkGetSemaphoreFdKHR = [](VkDevice, const VkSemaphoreGetFdInfoKHR*, int* fd) {
		*fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
		return VK_SUCCESS;
	};
	f.vkGetSemaphoreCounterValue = [](VkDevice, VkSemaphore, uint64_t* out) {
		*out = g_value;
		return VK_SUCCESS;
	};
	f.vkSignalSemaphore = [](VkDevice, const VkSemaphoreSignalInfo* info) {
		CHECK(info->value > g_value); // a timeline only goes up
		g_value = info->value;
		return VK_SUCCESS;
	};
	f.vkWaitSemaphores = [](VkDevice, const VkSemaphoreWaitInfo* info, uint64_t) { return g_value >= info->pValues[0] ? VK_SUCCESS : VK_TIMEOUT; };
	return f;
}

struct Made {
	Made() {
		int fd = -1;
		CHECK(timeline.Create(&fd) && fd >= 0);
		::close(fd);
	}
	~Made() { timeline.Destroy(); }
	Picture::FrameGen::Mako::VulkanFunctions functions = Functions();
	Timeline                                 timeline {functions, VK_NULL_HANDLE};
};
} // namespace

PICTURE_TEST(MakoTimelineRelease) {
	Made m;
	CHECK(m.timeline.Await(3));
	m.timeline.Release(); // the program has ended: what waits for 3 goes on
	CHECK(g_value == 3);
	CHECK(!m.timeline.Await(5)); // and nothing may wait any more: the answer to the last request can be older than its end
	m.timeline.Release();
	CHECK(g_value == 3);

	Made unused; // it ends before anything waited
	unused.timeline.Release();
	CHECK(g_value == 0 && !unused.timeline.Await(1));
}

PICTURE_TEST(MakoTimelineStuck) {
	const auto looks = [](Timeline& t) { // until it says so; 9: it does not
		int n = 1;
		while (n < 9 && !t.Stuck(3)) n++;
		return n;
	};
	Made m;
	CHECK(looks(m.timeline) == 9); // nobody waits, however long
	CHECK(m.timeline.Await(3) && looks(m.timeline) == 4);
	g_value = 1; // it goes on, slowly
	CHECK(!m.timeline.Stuck(3) && !m.timeline.Stuck(3));
	g_value = 2;
	CHECK(!m.timeline.Stuck(3) && !m.timeline.Stuck(3) && !m.timeline.Stuck(3) && m.timeline.Stuck(3));
	g_value = 3;
	CHECK(looks(m.timeline) == 9);
	CHECK(m.timeline.Await(5) && !m.timeline.Stuck(3)); // the next one gets as long
	CHECK(looks(m.timeline) == 3);
	m.timeline.Release();
	CHECK(looks(m.timeline) == 9);
}

// The program ends just as its answer is read: whichever comes first, a wait that was let through is let go.
PICTURE_TEST(MakoTimelineReleaseMeetsAwait) {
	for (int i = 0; i < 2000; i++) {
		Made              m;
		std::atomic<bool> go {false};
		std::thread       watch([&] {
            while (!go) {}
            m.timeline.Release();
        });
		go                = true;
		const bool waits  = m.timeline.Await(3);
		watch.join();
		CHECK(g_value == (waits ? 3u : 0u));
	}
}
