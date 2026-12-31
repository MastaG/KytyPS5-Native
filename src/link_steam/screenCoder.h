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
// beside it (link/coder.h). One thread. gamescope's buffer can go back when Code or Finish has said anything but Late.
class ScreenCoder {
public:
	enum class Done : uint8_t {
		Yes,
		Late,   // the card is still drawing it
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
	// Waits for the card so long at most. After Late only Finish goes on, as often as it takes: until the card has said that it is done, nothing that it draws with is used again, and nobody reads the picture.
	Done Code(const Capture::Picture& picture, const KytyLink::PictureWanted& wanted, int wait_ms, KytyLink::PictureFacts& facts, KytyLink::CoderOutput& coded, std::string& why);
	Done Finish(int wait_ms, KytyLink::PictureFacts& facts, KytyLink::CoderOutput& coded, std::string& why);
	// Nobody wants the late one any more. True: the card is done with it.
	bool IsFree(int wait_ms);
	// gamescope has taken these buffers back. (One that is being drawn from is kept until that is done.)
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

	struct Drawing { // by the card, until m_fence says otherwise
		KytyLink::PictureWanted wanted;
		Link::Size              shown;
	};

	bool       MakeDevice(std::string& why);
	vk::Result Wait(int wait_ms) const;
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
	std::optional<Drawing>             m_drawing;
	std::map<uint32_t, Buffer>         m_buffers;
	std::vector<uint32_t>              m_forgotten; // of these
	bool                               m_layouts = false; // the card can be told how the rows of an image lie
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_SCREENCODER_H_
