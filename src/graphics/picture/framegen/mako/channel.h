// One message socket to mako-fg-host: its control socket, or the one of a context. One request, one answer.
#pragma once
#include "graphics/picture/framegen/mako/protocol.h"

#include <cstddef>
#include <span>
#include <utility>

namespace Picture::FrameGen::Mako {

class Channel {
public:
	Channel() = default;
	~Channel() { Close(); }
	Channel(const Channel&)            = delete;
	Channel& operator=(const Channel&) = delete;
	Channel(Channel&& from) noexcept: m_fd(std::exchange(from.m_fd, -1)) {}

	// A new pair of sockets: this end becomes the channel, `theirs` is for the program (the caller closes it). False: none was made.
	bool Open(int* theirs);
	void Disconnect(); // both ends notice that it is over; Close is still due
	bool IsOpen() const { return m_fd >= 0; }
	int  Fd() const { return m_fd; }
	void Close();

	// These two never wait: there is room for a request, for only one is out at a time.
	bool Send(const Protocol::Request& request);
	bool SendWithFiles(const Protocol::Request& request, std::span<const int> files); // at most kMaxFiles; the caller keeps its own

	enum class Answer { There, NotYet, Gone };
	// The answer to the last request, waited for `wait_ms` at most. There: in `reply`, be it that the program refuses (Reply::failed). Gone: it
	// has ended, or sent something else than an answer.
	Answer Receive(Protocol::Reply* reply, int wait_ms);

	void StopSending(); // the program closes its end once it is done with what was sent
	bool TheirsIsClosed(); // it has. What it still said before is passed over

	static constexpr size_t kMaxFiles = 5;

private:
	int m_fd = -1;
};

} // namespace Picture::FrameGen::Mako
