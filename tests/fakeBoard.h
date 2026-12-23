// What a start of an upscaler finds on the board, for picture_run_tests: the kernel's way to take over an image of another process, and Kyty's own server
// at the end of its socket. The real session, link and image import run over it. For one source file: it defines functions of the C library.
#pragma once
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <drm/amdgpu_drm.h>
#include <drm/drm.h>
#include <fcntl.h>
#include <linux/kfd_ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/wire.h"
#include "picture/fakeServer.h"

namespace FakeBoard {
namespace Wire = Picture::Upscale::Wire;

// The server's: what it does, and what it has been asked. It answers until its socket is closed.
struct Server {
	std::atomic<bool>            there {false};      // false: no server comes up
	std::atomic<int32_t>         trial_status {0};
	std::atomic<bool>            holds_trial {false}; // it works on the trial until this is false
	std::atomic<bool>            late {false};        // it answers none of the game's frames: its memory is gone
	std::atomic<bool>            dies {false};        // at the game's next frame, and what it took is back before Kyty knows
	std::atomic<long>            takes {0}, holds {0}; // MiB: from the layout to its end, and now
	std::atomic<long>            swapped {0};          // of that, as with a helper
	std::atomic<int>             started {0}, ended {0};
	std::mutex                   mutex; // for the next
	std::vector<Wire::WireFrame> frames;

	std::vector<Wire::WireFrame> Frames() {
		std::lock_guard lock(mutex);
		return frames;
	}
};
inline Server g_server;
inline std::atomic<int> g_images {0}; // mapped now

// An image as RADV hands it over: a file, and its T# where the kernel keeps it. Here that is in the file.
inline int ImageFile(const Wire::WireRegion& r) {
	const auto t = Picture::Gpu::LinearTexture(0, r.w, r.h, r.format);
	uint32_t   words[10] {1, 0x100213feu};
	std::memcpy(&words[2], t.fields, sizeof(t.fields));
	const int fd = memfd_create("run-test-image", MFD_CLOEXEC);
	CHECK(write(fd, words, sizeof(words)) == static_cast<ssize_t>(sizeof(words)));
	return fd;
}
inline void Serve(Picture::OwnedFd socket) {
	Wire::WireLayout layout {};
	if (recv(socket.Get(), &layout, sizeof(layout), 0) == static_cast<ssize_t>(sizeof(layout))) {
		auto   reply = PictureTests::FakeServer::Accepts();
		int    files[Wire::kRegions];
		for (size_t i = 0; i < Wire::kRegions; i++) files[i] = ImageFile(layout.r[i]);
		iovec  io {&reply, sizeof(reply)};
		msghdr m {};
		alignas(cmsghdr) char control[CMSG_SPACE(sizeof(files))] {};
		m.msg_iov        = &io;
		m.msg_iovlen     = 1;
		m.msg_control    = control;
		m.msg_controllen = sizeof(control);
		cmsghdr* c       = CMSG_FIRSTHDR(&m);
		c->cmsg_level    = SOL_SOCKET;
		c->cmsg_type     = SCM_RIGHTS;
		c->cmsg_len      = CMSG_LEN(sizeof(files));
		std::memcpy(CMSG_DATA(c), files, sizeof(files));
		g_server.holds = g_server.takes.load();
		(void)sendmsg(socket.Get(), &m, MSG_NOSIGNAL);
		for (const int f: files) close(f);
		for (Wire::WireFrame f {}; recv(socket.Get(), &f, sizeof(f), 0) == static_cast<ssize_t>(sizeof(f));) {
			{
				std::lock_guard lock(g_server.mutex);
				g_server.frames.push_back(f);
			}
			while (f.id == 0 && g_server.holds_trial) usleep(1000);
			if (f.id != 0 && g_server.late) continue;
			if (f.id != 0 && g_server.dies) {
				g_server.holds = 0;
				break;
			}
			const Wire::WireDone done {Wire::kDoneMagic, f.id == 0 ? g_server.trial_status.load() : 0, f.id, 3, 2, 1, 0};
			if (send(socket.Get(), &done, sizeof(done), MSG_NOSIGNAL) < 0 || done.status != 0) break;
		}
	}
	socket.Reset();
	g_server.holds = 0;
	g_server.ended++;
}

// ---- The kernel ----
constexpr int kDrm = 1000001, kKfd = 1000002; // no files of this process
inline std::mutex                             g_kernel_mutex;
inline std::map<uint32_t, std::vector<uint8_t>> g_metadata; // by GEM handle

// 0 or -1; `mine` false: a call that is not about these files.
inline int Kernel(int fd, unsigned long request, void* argument, bool* mine) {
	*mine = fd == kDrm || fd == kKfd;
	std::lock_guard lock(g_kernel_mutex);
	if (fd == kDrm && request == DRM_IOCTL_PRIME_FD_TO_HANDLE) {
		auto*                p = static_cast<drm_prime_handle*>(argument);
		std::vector<uint8_t> words(40);
		CHECK(pread(p->fd, words.data(), words.size(), 0) == 40);
		p->handle             = static_cast<uint32_t>(g_metadata.size() + 1);
		g_metadata[p->handle] = std::move(words);
	} else if (fd == kDrm && request == DRM_IOCTL_AMDGPU_GEM_METADATA) {
		auto*       p         = static_cast<drm_amdgpu_gem_metadata*>(argument);
		const auto& words     = g_metadata.at(p->handle);
		p->data.data_size_bytes = static_cast<uint32_t>(words.size());
		std::memcpy(p->data.data, words.data(), words.size());
	} else if (fd == kKfd && request == AMDKFD_IOC_IMPORT_DMABUF) {
		static uint64_t handles = 0;
		static_cast<kfd_ioctl_import_dmabuf_args*>(argument)->handle = ++handles;
	} else if (fd == kKfd && request == AMDKFD_IOC_MAP_MEMORY_TO_GPU) {
		g_images++;
	} else if (fd == kKfd && request == AMDKFD_IOC_FREE_MEMORY_OF_GPU) {
		g_images--;
	}
	return 0;
}
} // namespace FakeBoard

extern "C" {
int ioctl(int fd, unsigned long request, ...) noexcept {
	va_list more;
	va_start(more, request);
	void* const argument = va_arg(more, void*);
	va_end(more);
	bool      mine   = false;
	const int answer = FakeBoard::Kernel(fd, request, argument, &mine);
	if (mine) return answer;
	static const auto real = reinterpret_cast<int (*)(int, unsigned long, void*)>(dlsym(RTLD_NEXT, "ioctl"));
	return real(fd, request, argument);
}
int open(const char* path, int flags, ...) {
	mode_t mode = 0;
	if ((flags & (O_CREAT | O_TMPFILE)) != 0) {
		va_list more;
		va_start(more, flags);
		mode = va_arg(more, mode_t);
		va_end(more);
	}
	if (std::string_view(path) == "/dev/kfd") return FakeBoard::kKfd;
	static const auto real = reinterpret_cast<int (*)(const char*, int, mode_t)>(dlsym(RTLD_NEXT, "open"));
	return real(path, flags, mode);
}
}

namespace Picture::Upscale::Fsr31 {
int Host::Start() {
	if (!FakeBoard::g_server.there) return -1;
	int ends[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) == 0);
	FakeBoard::g_server.started++;
	std::thread([end = OwnedFd(ends[1])]() mutable { FakeBoard::Serve(std::move(end)); }).detach();
	return ends[0];
}
bool Host::Join(double) { // (Kyty's end of the socket is closed by then)
	while (FakeBoard::g_server.ended < FakeBoard::g_server.started) usleep(1000);
	return true;
}
void Serve(OwnedFd, const Settings&) {}
} // namespace Picture::Upscale::Fsr31
