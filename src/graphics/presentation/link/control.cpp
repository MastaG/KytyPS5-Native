#include "graphics/presentation/link/control.h"

#include "common/logging/log.h"
#include "graphics/presentation/link/pairing.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace Libs::Link::Control {

namespace {

constexpr std::string_view HEAD   = "KytyLink 1\n";
constexpr std::string_view END    = "end\n";
constexpr std::string_view UNPAIR = "unpair ";
constexpr std::string_view STARTS = "starts ";

std::string PathIn(const std::string& folder) {
	return folder + "/control";
}

bool AddressOf(const std::string& folder, sockaddr_un& at) {
	const std::string path = PathIn(folder);
	at                     = {};
	at.sun_family          = AF_UNIX;
	return path.size() < sizeof(at.sun_path) && path.copy(at.sun_path, path.size()) == path.size();
}

// This user or root, which the plugin runs as.
bool IsOurs(int fd) {
	ucred     who {};
	socklen_t size = sizeof(who);
	return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) == 0 && (who.uid == geteuid() || who.uid == 0);
}

void WaitsAtMost(int fd, int ms) {
	const timeval moment {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &moment, sizeof(moment));
	(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &moment, sizeof(moment));
}

} // namespace

int Listen(const std::string& folder, std::string& why) {
	const std::string path = PathIn(folder);
	sockaddr_un       at;
	if (!AddressOf(folder, at)) {
		why = path + " is too long for a socket";
		return -1;
	}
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

int Serve(int listening, Pairing& pairing) {
	const int fd = accept4(listening, nullptr, nullptr, SOCK_CLOEXEC);
	if (fd < 0) {
		return -1; // it has gone again
	}
	WaitsAtMost(fd, 200);
	if (IsOurs(fd)) {
		std::array<char, 128> room {};
		if (const ssize_t got = recv(fd, room.data(), room.size(), 0); got > 0) {
			const std::string_view question(room.data(), static_cast<size_t>(got));
			if (question == "watch") {
				return fd;
			}
			const std::string answer = Answer(pairing, question);
			(void)send(fd, answer.data(), answer.size(), MSG_NOSIGNAL); // (one that does not wait for it asks again)
		}
	}
	close(fd);
	return -1;
}

std::string Answer(Pairing& pairing, std::string_view question) {
	std::string why;
	if (question == "new allowed") {
		(void)pairing.LetAsk(true, why);
	} else if (question == "new blocked") {
		(void)pairing.LetAsk(false, why);
	} else if (question == "told") {
		(void)pairing.Tell(why);
	} else if (question == "turn-away") {
		pairing.TurnAway();
	} else if (question.starts_with(UNPAIR)) {
		(void)pairing.Unpair(std::string(question.substr(UNPAIR.size())), why);
	} else if (const bool on = question.ends_with(" allowed"); question.starts_with(STARTS) && (on || question.ends_with(" blocked"))) {
		(void)pairing.LetStart(std::string(question.substr(STARTS.size(), question.size() - STARTS.size() - 8)), on, why); // (both words have eight letters)
	} else if (question != "list") {
		why = "not a question";
	}
	if (!why.empty()) {
		return std::string(HEAD) + "error " + why + "\n" + std::string(END);
	}
	return TextOf({pairing.List(), pairing.New()}, false);
}

std::string TextOf(const State& state, bool with_code) {
	std::string out(HEAD);
	switch (state.now.may) {
		case NewDevices::May::Blocked: out += "new blocked\n"; break;
		case NewDevices::May::Allowed: out += "new allowed\n"; break;
		case NewDevices::May::Full: out += "new full\n"; break;
	}
	if (state.now.guessed) {
		out += "guessed\n";
	}
	if (!state.now.code.empty()) {
		out += "asks " + state.now.device + "\n";
		if (with_code) {
			out += "code " + state.now.code + "\n";
		}
	}
	for (const auto& d: state.devices) {
		out += "device " + (d.id.empty() ? "-" : d.id) + (d.connected ? " 1 " : " 0 ") + std::to_string(d.days) + " " + d.name + "\n";
	}
	for (const auto& d: state.devices) {
		if (!d.may_start) {
			out += "watch-only " + d.id + "\n";
		}
	}
	if (state.now.unsaved) {
		out += "not-saved\n";
	}
	return out + std::string(END);
}

// ---- The other end

int Call(const std::string& folder) {
	sockaddr_un at;
	const int   fd = AddressOf(folder, at) ? socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0) : -1;
	if (fd < 0) {
		return -1;
	}
	WaitsAtMost(fd, 1000);
	if (connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) != 0 || !IsOurs(fd)) {
		close(fd);
		return -1;
	}
	return fd;
}

// What is not known is left out: it is of another build.
std::optional<State> Read(std::string_view answer, std::string& error) {
	if (!answer.starts_with(HEAD) || !answer.ends_with("\nend\n")) {
		error = "no answer";
		return std::nullopt;
	}
	State state;
	for (size_t at = HEAD.size(); at < answer.size();) {
		const auto             end  = answer.find('\n', at);
		const std::string_view line = answer.substr(at, end - at);
		const auto             cut  = std::min(line.find(' '), line.size());
		const std::string_view word = line.substr(0, cut), rest = line.substr(std::min(cut + 1, line.size()));
		at = end + 1;
		if (word == "error") {
			error = rest;
			return std::nullopt;
		}
		if (word == "new") {
			state.now.may = rest == "allowed" ? NewDevices::May::Allowed : rest == "full" ? NewDevices::May::Full : NewDevices::May::Blocked;
		} else if (word == "guessed") {
			state.now.guessed = true;
		} else if (word == "asks") {
			state.now.device = rest;
		} else if (word == "code") {
			state.now.code = rest;
		} else if (word == "not-saved") {
			state.now.unsaved = true;
		} else if (word == "device") { // <id or -> <0 or 1> <days> <name>
			const auto   id = rest.find(' '), days = id != rest.npos ? rest.find(' ', id + 3) : rest.npos;
			LinkedDevice device;
			if (days == rest.npos) {
				continue;
			}
			device.id        = rest.substr(0, id) == "-" ? std::string_view() : rest.substr(0, id);
			device.connected = rest[id + 1] == '1';
			(void)std::from_chars(rest.data() + id + 3, rest.data() + days, device.days);
			device.name = rest.substr(days + 1);
			state.devices.push_back(std::move(device));
		} else if (word == "watch-only") {
			for (auto& device: state.devices) {
				device.may_start = device.may_start && device.id != rest;
			}
		}
	}
	return state;
}

} // namespace Libs::Link::Control
