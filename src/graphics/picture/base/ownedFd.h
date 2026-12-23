// A file descriptor with one owner: closed when the owner goes, or gives it away.
#pragma once
#include <unistd.h>
#include <utility>

namespace Picture {

class OwnedFd {
public:
	OwnedFd() = default;
	explicit OwnedFd(int fd): fd_(fd) {}
	OwnedFd(OwnedFd&& from) noexcept: fd_(std::exchange(from.fd_, -1)) {}
	OwnedFd& operator=(OwnedFd&& from) noexcept {
		if (this != &from) {
			Reset();
			fd_ = std::exchange(from.fd_, -1);
		}
		return *this;
	}
	~OwnedFd() { Reset(); }

	[[nodiscard]] int Get() const { return fd_; } // -1: none
	explicit          operator bool() const { return fd_ >= 0; }
	void              Reset() {
		if (fd_ >= 0) close(std::exchange(fd_, -1));
	}

private:
	int fd_ = -1;
};

} // namespace Picture
