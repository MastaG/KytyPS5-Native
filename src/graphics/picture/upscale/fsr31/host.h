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

// One for the process. It is never destroyed: its thread may run until the process has gone. Any thread; the calls take turns.
class Host {
public:
	// Serves the connection until Kyty closes its end, and has given back what it can when it returns: server.h's Serve (tests: another).
	using ServeFn = void (*)(OwnedFd socket, const Settings& settings);
	Host(ServeFn serve, Settings settings): serve_(serve), settings_(std::move(settings)) {}

	// Starts a server. Returns Kyty's end of its socket (SOCK_SEQPACKET, closed on exec), or -1: errno says why. Waits up to 5 s for the former
	// server's end first, so that the two never hold their memory together.
	int Start();
	// After Kyty has closed its end: waits until the server's memory is back. False: not in this time; the thread then ends on its own.
	bool Join(double timeout_s);

private:
	// The end of one thread, the thread's own as much as the host's: one that ends late says so to nobody, not to the next one's host.
	struct End {
		std::mutex              mutex;
		std::condition_variable told;
		bool                    reached = false;
	};
	bool JoinHeld(double timeout_s);

	const ServeFn        serve_;
	const Settings       settings_;
	std::mutex           mutex_; // for the two below, and held while waiting: who comes second gets the answer of what is then
	std::thread          thread_;
	std::shared_ptr<End> end_;
};

} // namespace Picture::Upscale::Fsr31
