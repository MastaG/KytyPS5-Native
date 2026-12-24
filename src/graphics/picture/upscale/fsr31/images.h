// The images FSR 3.1 works on: the six of the wire, which Kyty maps for the game's rings, and three that FidelityFX leaves to its caller.
#pragma once
#include <array>
#include <cstdint>

#include "graphics/picture/base/base.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/fsr31/device.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/wire.h"

namespace Picture::Upscale::Fsr31 {

struct Image { // tiled as the GPU likes it, in memory of its own
	VkImage           image  = VK_NULL_HANDLE;
	VkDeviceMemory    memory = VK_NULL_HANDLE;
	VkImageCreateInfo info {}; // as FidelityFX wants it
	uint64_t          bytes = 0;
};

class Images {
public:
	enum Working : uint32_t { kDilatedDepth, kDilatedMotion, kPreviousDepth, kWorking };
	struct Wanted {
		VkFormat format = VK_FORMAT_UNDEFINED;
		uint32_t number = 0; // the format as the log names it
		Size     size;
	};

	explicit Images(const Device& device): device_(device) {}
	~Images(); // the GPU must be done with them
	Images(const Images&)            = delete;
	Images& operator=(const Images&) = delete;

	// Both: false when one cannot be made; the log says why.
	bool MakeShared(const Wire::WireLayout& layout, ImageFiles* files); // files: a file for each, and its size
	bool MakeWorking(const std::array<Wanted, kWorking>& wanted);

	[[nodiscard]] const Image& Shared(Wire::Region region) const { return shared_[region]; }
	[[nodiscard]] const Image& Own(Working which) const { return working_[which]; }
	[[nodiscard]] uint64_t     WorkingBytes() const;

	// All nine to the layout GENERAL, at the first call; they are made by then. They stay in it: the game's rings read and write the memory
	// itself, and without compression (an image that can be shared gets none) a layout is only a name. FidelityFX moves its inputs to a layout
	// for reading, and back.
	void EnterGeneral(VkCommandBuffer command);

private:
	bool Make(const Wanted& wanted, Image* image, OwnedFd* file);
	bool Export(const Image& image, OwnedFd* file);

	const Device&                     device_;
	std::array<Image, Wire::kRegions> shared_;
	std::array<Image, kWorking>       working_;
	bool                              general_ = false;
};

} // namespace Picture::Upscale::Fsr31
