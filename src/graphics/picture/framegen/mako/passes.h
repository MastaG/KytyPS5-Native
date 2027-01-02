// The runtime's compute passes: their layouts, pipelines and descriptor sets, and one way to record any of them.
//
//   Copy       makoCopy.comp      the real frame into the history
//   Flow       makoFlow.comp      the title's motion and depth into the flow tensor
//   Transport  transport.spv      MAKO FG's compositor: the generated frame (not Kyty's: model.h)
//   Fill       makoFill.comp      what only one of the two real frames shows, from that frame alone
//   Hudless    makoHudless.comp   the title's picture without HUD into the history
//   Paste      makoHudPaste.comp  the HUD back on the generated frame
//   Scale      fgScale.comp       the frame at the size optical flow measures, where a queue without blits may have to do it
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/mako/model.h"
#include "graphics/picture/framegen/mako/motion.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <variant>
#include <vector>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Mako {

enum class Pass : uint8_t { Copy, Flow, Transport, Fill, Hudless, Paste, Scale, Count };

class Passes {
public:
	// `both_queues`: recorded for the graphics queue and for the presenter's own. Without it there is no Scale.
	Passes(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, bool both_queues)
	    : m_graphics(graphics), m_scheduler(scheduler), m_both_queues(both_queues) {}

	const char* Create(const Model& model); // null: made; else what could not be (Destroy frees the rest)
	void        Destroy();                  // the GPU is done with them

	// The descriptor sets of one recording, one a pass. At most kRing recordings are on the GPU: Next waits for the oldest.
	using Sets = std::array<vk::DescriptorSet, static_cast<size_t>(Pass::Count)>;
	const Sets& Next();
	void        Submitted(uint64_t tick); // all handed out since the last call went into this submission

	// A binding is the image or the buffer the pass' layout names at its place.
	using Binding = std::variant<vk::DescriptorImageInfo, vk::DescriptorBufferInfo>;
	vk::DescriptorImageInfo         Sampled(vk::ImageView view, vk::ImageLayout layout = vk::ImageLayout::eGeneral) const { return {m_sampler, view, layout}; }
	vk::DescriptorImageInfo         Filtered(vk::ImageView view, vk::ImageLayout layout = vk::ImageLayout::eGeneral) const { return {m_linear, view, layout}; } // (for Scale)
	static vk::DescriptorImageInfo  Storage(vk::ImageView view) { return {nullptr, view, vk::ImageLayout::eGeneral}; }
	static vk::DescriptorBufferInfo Whole(vk::Buffer buffer) { return {buffer, 0, VK_WHOLE_SIZE}; }

	struct Groups {
		uint32_t x, y;
	};
	static Groups Tiles8(uint32_t w, uint32_t h) { return {(w + 7) / 8, (h + 7) / 8}; }
	// One dispatch. `hdr`: the pipeline that writes rgb10a2, for the passes that have two (Transport, Paste).
	template <class Constants>
	void Record(vk::CommandBuffer command, const Sets& sets, Pass pass, std::initializer_list<Binding> bindings, const Constants& constants, Groups groups,
	            bool hdr = false) const {
		static_assert(sizeof(Constants) % 4 == 0);
		Bind(sets, pass, bindings);
		Begin(command, sets, pass, hdr);
		Dispatch(command, pass, &constants, sizeof(constants), groups);
	}

	// The flow is five dispatches of one binding (makoFlow.comp), recorded apart from it: other passes may come between.
	void BindFlow(const Sets& sets, vk::Buffer guides, vk::Buffer tensor) const { Bind(sets, Pass::Flow, {Whole(guides), Whole(tensor)}); }
	void RecordFlow(vk::CommandBuffer command, const Sets& sets, FlowConstants constants) const;

private:
	struct Layout {
		std::vector<vk::DescriptorType> types;
		vk::DescriptorSetLayout         set  = nullptr;
		vk::PipelineLayout              pipe = nullptr;
	};
	enum class Program : uint8_t { Copy, Flow, TransportSdr, TransportHdr, Fill, Hudless, PasteSdr, PasteHdr, Scale, Count };
	static Program Of(Pass pass, bool hdr);

	vk::Sampler MakeSampler(vk::Filter filter) const; // null: failed
	bool MakeLayout(Pass pass, std::initializer_list<vk::DescriptorType> types, uint32_t push_bytes);
	bool MakePipeline(Program program, Pass pass, std::span<const uint32_t> code);
	bool MakeLayouts();
	bool MakePipelines(const Model& model);
	bool MakeSets();

	void Bind(const Sets& sets, Pass pass, std::initializer_list<Binding> bindings) const;
	void Begin(vk::CommandBuffer command, const Sets& sets, Pass pass, bool hdr) const;
	void Dispatch(vk::CommandBuffer command, Pass pass, const void* constants, uint32_t bytes, Groups groups) const;

	const Layout& Of(Pass pass) const { return m_layouts[static_cast<size_t>(pass)]; }
	uint32_t      Count() const { return static_cast<uint32_t>(m_both_queues ? Pass::Count : Pass::Scale); } // of the passes there are

	static constexpr uint32_t kRing = 8;
	struct Recording {
		Sets     sets {};
		uint64_t tick = 0; // its submission
	};

	Libs::Graphics::GraphicContext&                             m_graphics;
	Libs::Graphics::CommandScheduler&                           m_scheduler;
	const bool                                                  m_both_queues;
	vk::Sampler                                                 m_sampler = nullptr, m_linear = nullptr;
	std::array<Layout, static_cast<size_t>(Pass::Count)>        m_layouts {};
	std::array<vk::Pipeline, static_cast<size_t>(Program::Count)> m_pipelines {};
	vk::DescriptorPool                                          m_pool = nullptr;
	std::array<Recording, kRing>                                m_ring {};
	uint32_t                                                    m_next = 0;
	std::vector<uint32_t>                                       m_handed_out; // of m_ring, not submitted yet
};

} // namespace Picture::FrameGen::Mako
