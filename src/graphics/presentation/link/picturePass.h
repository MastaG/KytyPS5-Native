#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTUREPASS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTUREPASS_H_

#include "graphics/host_gpu/graphicContext.h"
#include "graphics/presentation/link/sizes.h"
#include "protocol/wishes.h"

namespace Libs::Link {

// Draws a picture of the title's into one for the app: smaller, when the app's screen is, and as an SDR TV is given it, or with `hdr` as one in HDR: PQ stays as it is
// and SDR has its white at 250 nits (the presentation's shader, gpu_video_out_overlay.frag, which takes the mean of all that falls on a pixel here).
class PicturePass {
public:
	PicturePass(Graphics::GraphicContext& graphics, bool hdr, bool fine); // `fine`: SDR with 10 bits a colour
	~PicturePass(); // (the GPU has done with it)
	KYTY_CLASS_NO_COPY(PicturePass);
	[[nodiscard]] bool Hdr() const { return m_hdr; }
	[[nodiscard]] bool Fine() const { return m_fine; }
	[[nodiscard]] bool IsRight() const { return m_pipeline != nullptr; } // false: there was no memory for it, and it cannot draw

	struct Source {
		vk::ImageView view; // in eShaderReadOnlyOptimal
		Size          size;
		uint32_t      flags = 0; // the shader's: VideoOutSourceFlags, 1 premultiplied alpha, 16 opaque
		KytyLink::SdrLook look = {}; // where SDR is made of it
	};
	// Into the upper left corner of `target` (eColorAttachmentOptimal, `whole` in size), `shown` in size. `first`: the rest becomes black, else it is laid over
	// what is there. Without a source all of it becomes black.
	void Draw(vk::CommandBuffer command, const Source* source, vk::ImageView target, Size whole, Size shown, bool first);

private:
	Graphics::GraphicContext& m_graphics;
	const bool                m_hdr;
	const bool                m_fine;
	vk::Sampler               m_sampler;
	vk::DescriptorSetLayout   m_set;
	vk::PipelineLayout        m_layout;
	vk::Pipeline              m_pipeline;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTUREPASS_H_
