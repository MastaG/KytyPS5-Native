#include "graphics/picture/upscale/fsr31/host.h"

#include <chrono>

#include <pthread.h>
#include <sys/socket.h>

#include "graphics/picture/base/base.h"

namespace Picture::Upscale::Fsr31 {

int Host::Start() {
	std::lock_guard lock(mutex_);
	(void)JoinHeld(kFormerSec);
	int ends[2] {-1, -1};
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) != 0) return -1;
	end_    = std::make_shared<End>();
	thread_ = std::thread([this, socket = OwnedFd(ends[1]), end = end_]() mutable {
		pthread_setname_np(pthread_self(), "kyty_fsr3");
		serve_(std::move(socket), settings_);
		LogJson("{\"event\":\"fsr3_stopped\"}");
		std::lock_guard lock(end->mutex);
		end->reached = true;
		end->told.notify_all();
	});
	return ends[0];
}

bool Host::Join(double timeout_s) {
	std::lock_guard lock(mutex_);
	return JoinHeld(timeout_s);
}

bool Host::JoinHeld(double timeout_s) {
	if (!thread_.joinable()) return true;
	std::unique_lock lock(end_->mutex);
	const bool       done = end_->told.wait_for(lock, std::chrono::duration<double>(timeout_s), [this] { return end_->reached; });
	lock.unlock();
	if (done) {
		thread_.join();
	} else {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"server did not stop\",\"timeout_s\":%.1f}", timeout_s);
		thread_.detach();
	}
	return done;
}

} // namespace Picture::Upscale::Fsr31
