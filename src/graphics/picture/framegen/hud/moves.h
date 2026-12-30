// The Vulkan side of the HUD elements that go with the scene, for pictures of one size: the shaders, their buffer, and the commands of the two parts. Made as an
// errand (../madeAside.h), for that compiles the shaders; used on PRESENT.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/hud/rules.h"

#include <array>

namespace Picture::FrameGen::Hud {

// A picture as the shaders read it: a view of the whole of it, and the layout it is in.
struct Seen {
	vk::ImageView   view   = nullptr;
	vk::ImageLayout layout = vk::ImageLayout::eUndefined;
};

class Moves {
public:
	struct Wanted {
		Size picture;
	};
	explicit Moves(Libs::Graphics::GraphicContext& graphics): m_graphics(graphics) {}
	~Moves(); // the GPU is done with it
	Moves(const Moves&)            = delete;
	Moves& operator=(const Moves&) = delete;

	[[nodiscard]] const char* Make(const Wanted& wanted); // null: made; else what could not be
	[[nodiscard]] bool        Serves(const Wanted& wanted) const { return wanted.picture == m_picture; }

	// `skip`: each pass runs only where there is something for it, which the GPU finds out; what comes out is the same to the bit.
	// The elements of a real frame, and if it `follows` the one looked at before, what each of them has gone. What it reads is there for compute shaders to read.
	void Look(vk::CommandBuffer command, Constants constants, bool follows, bool skip, const Seen& real, const Seen& without_hud, vk::Buffer guides);
	// That frame's HUD on a picture between the two, at constants.t. The GPU runs it after that Look and before the next one, whichever queue it goes to: with
	// `skip` its list lies where the older frame's shapes were. `out`: GENERAL, written by compute shaders before.
	void Put(vk::CommandBuffer command, Constants constants, bool ten_bit, bool skip, const Seen& real, const Seen& without_hud, vk::ImageView out);

	// What the shaders have counted up to some submission that is through; none waits for it.
	[[nodiscard]] Counts Counted() const;

private:
	struct Buffer {
		vk::Buffer    buffer     = nullptr;
		VmaAllocation allocation = nullptr;
		void*         mapped     = nullptr;
	};
	enum class Shader : uint8_t { Map, Cells, Seek, Match, Claim, PutSdr, PutHdr, Count };

	[[nodiscard]] bool MakeBuffer(Buffer* out, vk::DeviceSize bytes, vk::BufferUsageFlags usage, bool read_back);
	[[nodiscard]] bool MakeLayout();
	[[nodiscard]] bool MakePipeline(Shader shader, const uint32_t* code, size_t bytes);
	void               Bind(vk::CommandBuffer command, const Seen& real, const Seen& without_hud, vk::ImageView out, vk::Buffer guides) const;
	void               Set(vk::CommandBuffer command, Shader shader, Constants& constants, uint32_t step) const;
	void               Run(vk::CommandBuffer command, Shader shader, Constants& constants, uint32_t step, uint32_t x, uint32_t y) const;
	void               RunFor(vk::CommandBuffer command, Shader shader, Constants& constants, uint32_t step, vk::DeviceSize groups) const; // as many as stand there in m_cells

	Libs::Graphics::GraphicContext&                          m_graphics;
	Size                                                     m_picture {};
	Grid                                                     m_grid;
	Buffer                                                   m_cells, m_counts;
	bool                                                     m_new = true; // nothing is in the buffer yet
	vk::Sampler                                              m_sampler = nullptr;
	vk::DescriptorSetLayout                                  m_set     = nullptr;
	vk::PipelineLayout                                       m_layout  = nullptr;
	std::array<vk::Pipeline, static_cast<size_t>(Shader::Count)> m_pipelines {};
};

} // namespace Picture::FrameGen::Hud
