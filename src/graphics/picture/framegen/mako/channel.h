// One message socket to mako-fg-host: its control socket, or the one of a context. One request, one reply.
#pragma once
#include "graphics/picture/framegen/mako/protocol.h"

#include <span>
#include <string>

namespace Picture::FrameGen::Mako {

class Channel {
public:
	Channel() = default;
	~Channel() { Close(); }
	Channel(const Channel&)            = delete;
	Channel& operator=(const Channel&) = delete;

	// A new pair of sockets: this end becomes the channel, `theirs` is for the program (the caller closes it). False: none was made.
	bool Open(int* theirs);
	void Disconnect(); // both ends notice that it is over; Close is still due
	bool IsOpen() const { return m_fd >= 0; }
	int  Fd() const { return m_fd; }
	void Close();

	void SetReplyTimeout(int seconds);
	bool Send(const Protocol::Request& request);
	bool SendWithFiles(const Protocol::Request& request, std::span<const int> files); // at most kMaxFiles; the caller keeps its own
	bool Receive(Protocol::Reply* reply);                                             // false: no usable answer in time
	// Send and Receive. False: no usable answer (`why` says), or the program refused (its text in `why`).
	bool Call(const Protocol::Request& request, Protocol::Reply* reply, std::string* why);
	// Sends no more and waits for the program to close its end. False: it did not in the reply's time.
	bool Finish();

	static constexpr size_t kMaxFiles = 5;

private:
	int m_fd = -1;
};

} // namespace Picture::FrameGen::Mako
