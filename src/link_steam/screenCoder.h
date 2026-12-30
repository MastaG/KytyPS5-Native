#ifndef EMULATOR_SRC_LINK_STEAM_SCREENCODER_H_
#define EMULATOR_SRC_LINK_STEAM_SCREENCODER_H_

#include "graphics/host_gpu/graphicContext.h"
#include "graphics/presentation/link/coder.h"
#include "graphics/presentation/link/picturePass.h"
#include "link_steam/capture.h"
#include "session/hostPictures.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Libs::LinkSteam {

// Makes the coded picture for the app out of gamescope's, on the graphics card: in the app's size, and in SDR where the app's screen shows no HDR. It has a Vulkan device of its own, and the coder one
// beside it (link/coder.h). One thread. A picture is finished when Code returns, so that gamescope's buffer can go back.
class ScreenCoder {
public:
	enum class Done : uint8_t {
		Yes,
		NoRoom, // no memory for pictures of this size: smaller ones may do
		Cannot  // not on this machine
	};

	ScreenCoder() = default;
	~ScreenCoder() { End(); }
	ScreenCoder(const ScreenCoder&)            = delete;
	ScreenCoder& operator=(const ScreenCoder&) = delete;

	bool Begin(std::string& why);
	void End();

	// `coded` points into this object until the next call. `why`: a word or two for the player.
	Done Code(const Capture::Picture& picture, const KytyLink::PictureWanted& wanted, KytyLink::PictureFacts& facts, KytyLink::CoderOutput& coded, std::string& why);
	// gamescope has taken these buffers back.
	void Forget(const std::vector<uint32_t>& buffers);

private:
	struct Buffer { // one of gamescope's, as an image of ours
		vk::Image        image;
		vk::DeviceMemory memory;
		vk::ImageView    view;
	};
	struct Kind {
		uint32_t width = 0, height = 0;
		bool     hdr = false, full = false;

		bool operator==(const Kind&) const = default;
	};

	bool    MakeDevice(std::string& why);
	Buffer* Import(const Capture::Picture& picture);
	void    Free(Buffer& buffer);
	void    FreeTarget();
	Done    MakeTarget(const Kind& kind, std::string& why);
	bool    Draw(const Buffer& from, const Capture::Picture& picture, const KytyLink::PictureWanted& wanted, Link::Size shown);

	Graphics::GraphicContext           m_graphics;
	std::optional<Link::Coder>         m_coder;
	std::unique_ptr<Link::PicturePass> m_pass;
	Graphics::VulkanImage              m_image; // that the coder reads
	vk::ImageView                      m_view;
	Kind                               m_made;
	vk::CommandPool                    m_pool;
	vk::CommandBuffer                  m_command;
	vk::Fence                          m_fence;
	std::map<uint32_t, Buffer>         m_buffers;
	bool                               m_layouts = false; // the card can be told how the rows of an image lie
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_SCREENCODER_H_
