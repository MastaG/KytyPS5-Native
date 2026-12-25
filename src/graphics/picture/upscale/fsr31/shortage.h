// Whether the server has met with a lack of memory, the GPU's or the system's: one for a server, told by each of its parts. On this board, whose
// games leave little, it is the usual reason for a failure, and Kyty tells the player so.
#pragma once
#include "graphics/picture/upscale/fsr31/deviceFunctions.h"

namespace Picture::Upscale::Fsr31 {

class Shortage {
public:
	void               Note() { seen_ = true; }
	[[nodiscard]] bool Seen() const { return seen_; }
	// Takes what Vulkan answered. True: it did what it was asked to.
	bool Did(VkResult r) {
		if (r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY) Note();
		return r == VK_SUCCESS;
	}

private:
	bool seen_ = false;
};

} // namespace Picture::Upscale::Fsr31
