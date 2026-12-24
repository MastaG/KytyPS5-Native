// The FSR 3.1 server's place in this process: a thread of its own for each connection, one at a time.
#pragma once
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/fsr31/settings.h"

namespace Picture::Upscale::Fsr31 {

// One for the process. It is never destroyed, because its thread may run until the process ends. Any thread may call it; one call at a time.
class Host {
public:
	// Serves the connection until Kyty closes its end, and gives its memory back before it returns: Serve in server.h (tests give another).
	using ServeFn = void (*)(OwnedFd socket, const Settings& settings);
	Host(ServeFn serve, Settings settings): serve_(serve), settings_(std::move(settings)) {}

	// Starts a server. Returns Kyty's end of its socket (SOCK_SEQPACKET, closed on exec), or -1: errno says why. First waits for the former
	// server, kFormerSec at most, so that the two do not hold their memory at the same time.
	int Start();
	// Waits until the server has ended. Kyty's end of the socket must be closed, or it never does.
	// True: it has, or there is none to wait for. False: it has not within `timeout_s`. It is then given up: it still ends when it can, but no
	// later call waits for it, so the next Join answers true although it may still run.
	bool Join(double timeout_s);

private:
	static constexpr double kFormerSec = 5.0; // as long as a stop waits (session.cpp, kEndSec)

	// Set by the thread as it ends. The thread and this object share it: a server that was given up can still set its own, and does not touch
	// that of the next one.
	struct End {
		std::mutex              mutex;
		std::condition_variable told;
		bool                    reached = false;
	};
	bool JoinHeld(double timeout_s); // mutex_ is held

	const ServeFn        serve_;
	const Settings       settings_;
	std::mutex           mutex_; // for the two below. It is held during a wait: a second caller waits too, then finds no server or the next one
	std::thread          thread_;
	std::shared_ptr<End> end_;
};

} // namespace Picture::Upscale::Fsr31
