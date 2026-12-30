#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CODER_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CODER_H_

#include "graphics/host_gpu/graphicContext.h"
#include "session/hostPictures.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace Libs::Link {

// Codes the pictures with PyroWave (Hans-Kristian Arntzen, MIT). It is a library of its own with its own Vulkan device, so its queue and its shaders stay
// apart from the emulator's; the images are made here and shared with it. One thread.
class Coder {
public:
	static constexpr int SLOTS = 4; // one with the coder, two that the GPU has not finished yet, one that is recorded
	using Images               = std::array<Graphics::VulkanImage*, SLOTS>; // or fewer, and null behind them

	explicit Coder(Graphics::GraphicContext& graphics);
	~Coder(); // after Close
	KYTY_CLASS_NO_COPY(Coder);

	// Whether the library is there, without loading it when it lies beside the emulator.
	[[nodiscard]] static bool IsThere(std::string& why);

	enum class Made : uint8_t {
		Yes,
		NoRoom, // there is no memory for them: smaller ones may do
		Cannot  // no library, none that works with this GPU, or a failure that has nothing to do with their size
	};
	// What the pictures are drawn into: 8 bits; 10 in HDR, for PQ, and for an SDR picture that is `fine`. Both take 32 bits a pixel, and every GPU draws, reads and mixes both.
	[[nodiscard]] static constexpr vk::Format Format(bool hdr, bool fine) { return hdr || fine ? vk::Format::eA2B10G10R10UnormPack32 : vk::Format::eR8G8B8A8Unorm; }
	// Images for coded pictures of this size (both even), and the coder's device when there is none. What was in `images` goes: the caller has made sure that
	// it is not in use any more. `fine`: SDR with 10 bits a colour. `full`: coded in 4:4:4, colour at every pixel, and not in 4:2:0; the images are the same. When not Yes there are no images, and `why` says what is lacking.
	Made Make(uint32_t width, uint32_t height, bool hdr, bool fine, bool full, const Images& images, std::string& why);
	// Codes the picture in image `slot`, whose pixels are complete, into at most `bytes`, in packets of `most_packet` where that is possible. `out` points into
	// this object until the next call.
	bool Code(int slot, uint32_t bytes, uint32_t most_packet, KytyLink::CoderOutput& out);
	// Frees all of it, the device too. As with Make, nothing may use the images any more.
	void Close(const Images& images);

private:
	struct Library;
	struct Parts;

	void Free(const Images& images);
	Made MakeImage(int slot, uint32_t width, uint32_t height, Graphics::VulkanImage& image, std::string& why);

	Graphics::GraphicContext&          m_graphics;
	std::unique_ptr<Parts>             m;
	std::vector<uint8_t>               m_bits;
	std::vector<KytyLink::PacketPlace> m_places;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CODER_H_
