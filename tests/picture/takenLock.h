// Guest memory whose lock another thread holds: every attempt to read without waiting fails, and is counted.
#pragma once
#include "graphics/picture/gpu/guestRead.h"

namespace PictureTests {

class TakenLock {
public:
	TakenLock() {
		Count() = 0;
		Picture::Gpu::SetGuestBacking({.try_copy = [](uint64_t, void*, size_t) {
			Count()++;
			return Picture::Gpu::GuestBacking::Try::NotNow;
		}});
	}
	~TakenLock() { Picture::Gpu::SetGuestBacking({}); }
	TakenLock(const TakenLock&)            = delete;
	TakenLock& operator=(const TakenLock&) = delete;
	[[nodiscard]] int Attempts() const { return Count(); }

private:
	static int& Count() {
		static int attempts = 0;
		return attempts;
	}
};

} // namespace PictureTests
