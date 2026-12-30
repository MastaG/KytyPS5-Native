#include "graphics/picture/framegen/helix/link.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <utility>

namespace Picture::FrameGen::Helix {
namespace {

constexpr double kStartSeconds = 60; // the program's start, with Wine's, and its shaders
constexpr int    kPictureMs    = 1000;
constexpr double kEndSeconds   = 3;
constexpr double kLookSeconds  = 0.02; // a patient wait looks so often whether the machine stood still

bool Readable(int socket, int ms) {
	pollfd p {socket, POLLIN, 0};
	int    r = 0;
	do {
		r = poll(&p, 1, ms);
	} while (r < 0 && errno == EINTR);
	return r > 0;
}

// The other end is closed. (After a shutdown of this end's writing alone.)
bool PeerGone(int socket) {
	pollfd p {socket, 0, 0};
	return poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR)) != 0;
}

VkFormat FormatOf(Wire::Image image, bool ten_bit) {
	if (image == Wire::kDepth) return VK_FORMAT_R32_SFLOAT;
	if (image == Wire::kMotion) return VK_FORMAT_R16G16_SFLOAT;
	return ten_bit ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R8G8B8A8_UNORM;
}

int32_t DeviceLocalType(const vk::PhysicalDeviceMemoryProperties& memory, uint32_t allowed) {
	for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
		if ((allowed & (1u << i)) != 0 && (memory.memoryTypes[i].propertyFlags & vk::MemoryPropertyFlagBits::eDeviceLocal)) return static_cast<int32_t>(i);
	}
	return -1;
}

} // namespace

void Link::Fail(const std::string& why, bool late) {
	Over none = Over::No;
	if (!m_over.compare_exchange_strong(none, late && m_settings.patient ? Over::Late : Over::Failed)) return;
	std::fprintf(stderr, "[HelixSR FG] %s: %s\n", HowEnded() == Ended::Late ? "given up for now" : "off", why.c_str());
}

// ---- PRESENT

void Link::Start() {
	m_errands.Add([self = shared_from_this()] { return self->StepStart(); });
}

void Link::Open(const Kind& kind, uint64_t last_tick) {
	m_ready.store(false);
	m_errands.Add([self = shared_from_this(), kind, last_tick, closed = false]() mutable {
		closed = closed || self->StepClose(last_tick);
		return closed && self->StepOpen(kind);
	});
}

void Link::End(uint64_t last_tick) {
	m_leaving.store(true);
	m_errands.Add([self = shared_from_this(), last_tick] { return self->StepEnd(last_tick); });
}

void Link::Ask(uint64_t input, const Wire::Frame& frame) {
	{
		std::lock_guard lock(m_mutex);
		m_jobs.push_back({input, frame});
	}
	m_more.notify_one();
}

// ---- The stage's thread

bool Link::IsOver(const std::string& why, bool late) {
	Fail(why, late);
	return true;
}

bool Link::StepStart() {
	if (m_leaving.load()) return true;
	if (m_settings.command.empty()) return IsOver(m_settings.missing);
	if (const char* missing = m_vk.Load(m_device, false)) return IsOver(std::string("missing Vulkan function ") + missing);
	if (!m_copy.Create()) return IsOver("the copy pass could not be created");
	VkSemaphoreTypeCreateInfo type {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkSemaphoreCreateInfo info {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
	info.pNext = &type;
	if (m_vk.vkCreateSemaphore(m_device, &info, nullptr, &m_timeline) != VK_SUCCESS) return IsOver("no timeline semaphore");
	m_ready.store(true, std::memory_order_release);
	return true;
}

bool Link::Spawn(std::string* why) {
	Common::ChildLauncher::Request r;
	r.program      = m_settings.command.front();
	r.args         = m_settings.command;
	r.env          = m_settings.environment;
	r.log          = m_settings.log;
	r.ends_with_us = true;
	const int status = Common::ChildLauncher::Spawn(r, &m_child);
	if (status == 0) return true;
	*why = std::string("the program was not started: ") + std::strerror(status);
	return false;
}

bool Link::Connect(const Kind& kind, std::string* why, bool* late) {
	int status = 0;
	if (Common::ChildLauncher::Exited(m_child, 0, &status)) {
		*why = "the program ended at its start (its log: " + m_settings.log + ")";
		return false;
	}
	OwnedFd     s(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
	sockaddr_un at {};
	at.sun_family = AF_UNIX;
	std::strncpy(at.sun_path, m_settings.socket.c_str(), sizeof(at.sun_path) - 1);
	if (connect(s.Get(), reinterpret_cast<const sockaddr*>(&at), sizeof(at)) != 0) {
		if (*late = MonoSec() >= m_until; *late) *why = "the program does not answer";
		return false;
	}
	const Wire::Open open {Wire::kOpenMagic, kind.hdr ? 1u : 0u, kind.extent.width, kind.extent.height, kind.planes.width, kind.planes.height, kind.inverted ? 1u : 0u, kind.ten_bit ? 1u : 0u};
	if (send(s.Get(), &open, sizeof(open), MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof(open))) {
		*why = "the program went at the first message";
		return false;
	}
	m_socket = std::move(s);
	return true;
}

bool Link::Import(Wire::Image which, const Kind& kind, uint64_t bytes, int fd) {
	Mako::SharedImage& to    = m_images[which];
	const bool         plane = which == Wire::kDepth || which == Wire::kMotion;
	const vk::Extent2D size  = plane ? kind.planes : kind.extent;
	// As the program made it (wine_vk_export.h): the same description gives the same layout in memory.
	VkExternalMemoryImageCreateInfo shared {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
	shared.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkImageCreateInfo info {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	info.pNext       = &shared;
	info.imageType   = VK_IMAGE_TYPE_2D;
	info.format      = FormatOf(which, kind.ten_bit);
	info.extent      = {size.width, size.height, 1};
	info.mipLevels   = 1;
	info.arrayLayers = 1;
	info.samples     = VK_SAMPLE_COUNT_1_BIT;
	info.tiling      = VK_IMAGE_TILING_OPTIMAL;
	info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
	OwnedFd given(fd);
	if (m_vk.vkCreateImage(m_device, &info, nullptr, &to.image) != VK_SUCCESS) return false;
	VkMemoryRequirements need {};
	m_vk.vkGetImageMemoryRequirements(m_device, to.image, &need);
	const int32_t type = DeviceLocalType(m_graphics.physical_device_memory_properties, need.memoryTypeBits);
	if (type < 0 || need.size != bytes) return false; // (another size: another layout)
	VkMemoryDedicatedAllocateInfo own {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
	own.image = to.image;
	VkImportMemoryFdInfoKHR import {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
	import.pNext      = &own;
	import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	import.fd         = dup(given.Get()); // the memory's, once it is made
	VkMemoryAllocateInfo allocate {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	allocate.pNext           = &import;
	allocate.allocationSize  = need.size;
	allocate.memoryTypeIndex = static_cast<uint32_t>(type);
	if (m_vk.vkAllocateMemory(m_device, &allocate, nullptr, &to.memory) != VK_SUCCESS) {
		close(import.fd);
		return false;
	}
	if (m_vk.vkBindImageMemory(m_device, to.image, to.memory, 0) != VK_SUCCESS) return false;
	VkImageViewCreateInfo whole {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	whole.image            = to.image;
	whole.viewType         = VK_IMAGE_VIEW_TYPE_2D;
	whole.format           = info.format;
	whole.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	return m_vk.vkCreateImageView(m_device, &whole, nullptr, &to.view) == VK_SUCCESS;
}

std::string Link::TakeImages(const Kind& kind) {
	Wire::Opened opened {};
	iovec        io {&opened, sizeof(opened)};
	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * Wire::kImages)] {};
	msghdr       m {};
	m.msg_iov        = &io;
	m.msg_iovlen     = 1;
	m.msg_control    = control;
	m.msg_controllen = sizeof(control);
	const ssize_t got = recvmsg(m_socket.Get(), &m, MSG_CMSG_CLOEXEC);
	std::array<int, Wire::kImages> fds {-1, -1, -1, -1, -1};
	const cmsghdr* c = got > 0 ? CMSG_FIRSTHDR(&m) : nullptr;
	if (c != nullptr && c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof(fds))) std::memcpy(fds.data(), CMSG_DATA(c), sizeof(fds));
	std::string why;
	if (got != static_cast<ssize_t>(sizeof(opened)) || opened.magic != Wire::kOpenMagic) {
		why = "the program ended while it set itself up (its log: " + m_settings.log + ")";
	} else if (opened.status != 0 || fds[0] < 0) {
		opened.why[sizeof(opened.why) - 1] = 0;
		why                                = std::string("the program: ") + opened.why;
	}
	for (uint32_t i = 0; i < Wire::kImages; i++) {
		if (!why.empty()) {
			if (fds[i] >= 0) close(fds[i]);
		} else if (!Import(static_cast<Wire::Image>(i), kind, opened.bytes[i], fds[i])) {
			why = "shared image " + std::to_string(i) + " could not be taken over";
		}
	}
	return why;
}

bool Link::StepOpen(const Kind& kind) {
	if (m_leaving.load() || Failed()) return true;
	std::string why;
	bool        late = false;
	if (m_at == At::Spawn) {
		if (!Spawn(&why)) return IsOver(why);
		m_until = MonoSec() + kStartSeconds;
		m_at    = At::Connect;
	}
	if (m_at == At::Connect) {
		if (!Connect(kind, &why, &late)) return why.empty() ? false : IsOver(why, late);
		m_until = MonoSec() + kStartSeconds;
		m_at    = At::Answer;
	}
	if (!Readable(m_socket.Get(), 0)) return MonoSec() < m_until ? false : IsOver("the program does not get ready", true);
	if (why = TakeImages(kind); !why.empty()) return IsOver(why);
	m_kind   = kind;
	m_stop   = false;
	m_worker = std::thread([this] { Work(); });
	std::fprintf(stderr, "[HelixSR FG] ready: %ux%u %s, depth and motion %ux%u\n", kind.extent.width, kind.extent.height, kind.hdr ? "HDR10 PQ" : kind.ten_bit ? "SDR 10-bit" : "SDR 8-bit", kind.planes.width,
	             kind.planes.height);
	m_ready.store(true, std::memory_order_release);
	return true;
}

bool Link::StepClose(uint64_t last_tick) {
	if (!std::exchange(m_closing, true)) {
		if (m_worker.joinable()) { // (it ends what was asked for: a picture's time, or kPictureMs)
			{
				std::lock_guard lock(m_mutex);
				m_stop = true;
			}
			m_more.notify_one();
			m_worker.join();
		}
		if (m_socket) (void)shutdown(m_socket.Get(), SHUT_WR); // at which the program ends
		m_until = MonoSec() + kEndSeconds;
	}
	if (m_child.pid > 0 && !Common::ChildLauncher::Exited(m_child, 0)) {
		if (MonoSec() < m_until) return false;
		// One that is stuck in the kernel has its memory still. Its end of the socket says when it has gone.
		if (!Common::ChildLauncher::Kill(m_child, 1000) && m_settings.patient && m_socket) {
			m_errands.LeaveBehind([socket = std::make_shared<OwnedFd>(std::move(m_socket))] { return !PeerGone(socket->Get()); });
		}
	}
	m_socket.Reset();
	if (!m_scheduler.IsFree(last_tick)) return false;
	if (m_vk.vkDestroyImage != nullptr) {
		for (auto& i: m_images) i.Destroy(m_vk, m_device);
	}
	m_at      = At::Spawn;
	m_closing = false;
	return true;
}

bool Link::StepEnd(uint64_t last_tick) {
	if (!StepClose(last_tick)) return false;
	m_copy.Destroy();
	if (m_timeline != VK_NULL_HANDLE) m_vk.vkDestroySemaphore(m_device, m_timeline, nullptr);
	m_timeline = VK_NULL_HANDLE;
	std::fprintf(stderr, "[HelixSR FG] stopped: %llu pictures\n", static_cast<unsigned long long>(m_made));
	return true;
}

// ---- The worker

bool Link::Reached(uint64_t value) const {
	uint64_t now = 0;
	return m_vk.vkGetSemaphoreCounterValue(m_device, m_timeline, &now) != VK_SUCCESS || now >= value;
}

VkResult Link::Await(uint64_t value) {
	VkSemaphoreWaitInfo wait {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
	wait.semaphoreCount = 1;
	wait.pSemaphores    = &m_timeline;
	wait.pValues        = &value;
	VkResult r          = VK_TIMEOUT;
	while (r == VK_TIMEOUT) r = m_vk.vkWaitSemaphores(m_device, &wait, 100'000'000);
	return r;
}

void Link::Signal(uint64_t value) {
	VkSemaphoreSignalInfo signal {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
	signal.semaphore = m_timeline;
	signal.value     = value;
	if (m_vk.vkSignalSemaphore(m_device, &signal) != VK_SUCCESS) Fail("the timeline could not be signalled");
}

// Its answer is there, or its end. One that is patient gives the time once more, once, when the machine stood still for most of it (common/standstill.h).
bool Link::AnswerIsThere() {
	if (!m_settings.patient) return Readable(m_socket.Get(), kPictureMs);
	constexpr double kSeconds = kPictureMs / 1e3;
	for (int time = 0; time < 2; time++) {
		const double began = MonoSec();
		m_still.Begin(ToUs(began));
		for (double now = began; now - began < kSeconds;) {
			if (Readable(m_socket.Get(), static_cast<int>(kLookSeconds * 1e3))) return true;
			m_still.Look(ToUs(MonoSec()), ToUs(now + kLookSeconds));
			now = MonoSec();
		}
		const double end = MonoSec();
		if (!m_still.Since(ToUs(end)).Explains((end - began) * 1e3)) return false;
	}
	return false;
}

bool Link::Make(const Job& job) {
	const auto ended = [this](const char* when) { return Fail(std::string("the program ended ") + when + " (its log: " + m_settings.log + ")"), false; };
	Wire::Done done {};
	if (send(m_socket.Get(), &job.frame, sizeof(job.frame), MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof(job.frame))) return ended("before a picture");
	if (!AnswerIsThere()) {
		Fail("the program gave no picture within " + std::to_string(kPictureMs) + " ms", true);
		return false;
	}
	const ssize_t got = recv(m_socket.Get(), &done, sizeof(done), 0);
	if (got <= 0) return ended("at a picture");
	if (got != static_cast<ssize_t>(sizeof(done)) || done.magic != Wire::kDoneMagic || done.id != job.frame.id) {
		Fail("the program gave an answer that is none");
		return false;
	}
	if (done.status != 0) {
		Fail("the program could not make a picture: " + std::to_string(done.status) + " (its log: " + m_settings.log + ")");
		return false;
	}
	if ((done.made_w != 0 || m_made > Wire::kLooksForSize) && !m_leaving.load() && !std::exchange(m_told, true)) {
		std::fprintf(stderr, "[HelixSR FG] pictures made at %ux%u (0x0: not known; %s size asked for)\n", done.made_w, done.made_h, m_settings.full ? "full" : "half");
		if (m_settings.made_at != nullptr) m_settings.made_at(m_settings.full, done.made_w, m_kind.extent.width);
	}
	if (++m_made <= 3 || m_made % 1800 == 0) {
		std::fprintf(stderr, "[HelixSR FG] picture %llu: GPU %.2f ms, with the program %.2f ms\n", static_cast<unsigned long long>(m_made), static_cast<double>(done.gpu_ms),
		             static_cast<double>(done.cpu_ms));
	}
	return true;
}

void Link::Work() {
	for (;;) {
		Job job {};
		{
			std::unique_lock lock(m_mutex);
			m_more.wait(lock, [this] { return m_stop || !m_jobs.empty(); });
			if (m_jobs.empty()) return;
			job = m_jobs.front();
			m_jobs.pop_front();
		}
		const VkResult there = Await(job.input);
		if (there == VK_ERROR_DEVICE_LOST) return Fail("the device is lost"); // (nobody waits for a signal then)
		if (there != VK_SUCCESS) Fail("the wait for a frame's images failed");
		if (!Failed()) (void)Make(job);
		Signal(job.input + 1);
	}
}

} // namespace Picture::FrameGen::Helix
