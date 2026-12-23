// Which of the images that a game's own FSR 3 works with can be lent to the system while it does not run (memory/lentMemory.h).
//
// Only its histories, two of the upscaled colour and two of the brightness: FidelityFX never lets them share memory with anything. Its other
// images are scratch, and a game may put its own render targets there: one does, and lost its particles when they were given back.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/lentMemory.h"

namespace Picture::Adapters {

class Fsr3Images { // the caller's lock is held
public:
	// An image that one of its jobs binds, by the name FidelityFX gives it. The last one of a name counts.
	void               Bound(const std::string& name, const Gpu::Texture& image);
	[[nodiscard]] bool Empty() const { return images_.empty(); }

	// The memory of the histories without what any other image touches. None unless they lie in one run: between them could be anything.
	[[nodiscard]] std::vector<Memory::LentMemory::Range> Lendable() const;

private:
	using Extent = std::pair<uint64_t, uint64_t>; // address, bytes; 0 bytes: of a format whose size is not known
	std::map<std::string, Extent> images_;
};

} // namespace Picture::Adapters
