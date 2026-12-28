#include "graphics/presentation/link/control.h"

#include "common/logging/log.h"
#include "graphics/presentation/clockText.h"
#include "graphics/presentation/link/pairing.h"

#include <array>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace Libs::Link::Control {

namespace {

constexpr std::string_view HEAD   = "KytyLink 1\n";
constexpr std::string_view UNPAIR = "unpair ";

std::string PathIn(const std::string& folder) {
	return folder + "/control";
}

} // namespace

int Listen(const std::string& folder, std::string& why) {
	const std::string path = PathIn(folder);
	sockaddr_un       at {};
	at.sun_family = AF_UNIX;
	if (path.size() >= sizeof(at.sun_path)) {
		why = path + " is too long for a socket";
		return -1;
	}
	path.copy(at.sun_path, path.size());
	const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	(void)unlink(path.c_str()); // of one that has crashed: the folder is ours
	if (fd < 0 || bind(fd, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) != 0 || listen(fd, 4) != 0) {
		why = path + ": " + std::strerror(errno);
		if (fd >= 0) {
			close(fd);
		}
		return -1;
	}
	return fd;
}

void Remove(const std::string& folder) {
	(void)unlink(PathIn(folder).c_str());
}

void Serve(int listening, Pairing& pairing) {
	const int fd = accept4(listening, nullptr, nullptr, SOCK_CLOEXEC);
	if (fd < 0) {
		return; // it has gone again
	}
	const timeval moment {.tv_sec = 0, .tv_usec = 200000};
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &moment, sizeof(moment));
	(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &moment, sizeof(moment));
	ucred     who {};
	socklen_t size = sizeof(who);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) == 0 && (who.uid == geteuid() || who.uid == 0)) {
		std::array<char, 128> question {};
		if (const ssize_t got = recv(fd, question.data(), question.size(), 0); got > 0) {
			const std::string answer = Answer(pairing, {question.data(), static_cast<size_t>(got)});
			(void)send(fd, answer.data(), answer.size(), MSG_NOSIGNAL); // (one that does not wait for it asks again)
		}
	}
	close(fd);
}

std::string Answer(Pairing& pairing, std::string_view question) {
	std::string why;
	if (question == "ask") {
		if (const auto now = pairing.New(); now.may == NewDevices::May::Full) {
			why = "the list is full";
		} else if (now.may == NewDevices::May::Locked) {
			why = "too many wrong codes: locked until " + ClockText(now.until_s);
		} else {
			pairing.LetAsk(true);
		}
	} else if (question == "ask-no-more") {
		pairing.LetAsk(false);
	} else if (question == "turn-away") {
		pairing.TurnAway();
	} else if (question.starts_with(UNPAIR)) {
		if (!pairing.Unpair(std::string(question.substr(UNPAIR.size())), why)) {
			Log::WriteToConsoleAndLog(fmt::format("KytyLink: a device could not be unpaired: {}\n", why));
		}
	} else if (question != "list") {
		why = "not a question";
	}
	std::string out(HEAD);
	if (!why.empty()) {
		return out + "error " + why + "\nend\n";
	}
	const auto now = pairing.New();
	switch (now.may) {
		case NewDevices::May::No: out += "new no\n"; break;
		case NewDevices::May::Now: out += "new now\n"; break;
		case NewDevices::May::Always: out += "new always\n"; break;
		case NewDevices::May::Locked: out += "new locked " + std::to_string(now.until_s) + "\n"; break;
		case NewDevices::May::Full: out += "new full\n"; break;
	}
	if (!now.code.empty()) {
		out += "asks " + now.device + "\n";
	}
	for (const auto& d: pairing.List()) {
		out += "device " + (d.id.empty() ? "-" : d.id) + (d.connected ? " 1 " : " 0 ") + std::to_string(d.days) + " " + d.name + "\n";
	}
	return out + "end\n";
}

} // namespace Libs::Link::Control
