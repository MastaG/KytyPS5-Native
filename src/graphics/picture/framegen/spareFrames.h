// The frames that the presenter's pool has only because frame generation keeps some waiting: 32 MiB each at 4K.
#pragma once
#include <cstddef>

namespace Picture::FrameGen {

class SpareFrames {
public:
	// A generator is made, with `images` frames in the pool that have an image.
	void Began(size_t images) {
		before_ = most_ != 0 ? most_ : images; // (what the last one left may not all have gone yet)
		most_   = 0;
	}
	void Ended() { most_ = before_ != 0 ? before_ : 1; }
	// Whether one of `images` frames is to go; asked until it says no. After that the pool is as large as the game makes it.
	[[nodiscard]] bool OneGoes(size_t images) {
		if (most_ != 0 && images > most_) return true;
		most_ = 0;
		return false;
	}

private:
	size_t before_ = 0, most_ = 0; // most_ 0: none has to go
};

} // namespace Picture::FrameGen
