#include "graphics/picture/framegen/helix/generator.h"

#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/framegen/helix/link.h"
#include "graphics/picture/framegen/mako/guides.h"

#include <algorithm>
#include <string>
#include <utility>

namespace Picture::FrameGen::Helix {
namespace {

using Libs::Graphics::CommandScheduler;
using Libs::Graphics::GraphicContext;
using Libs::Graphics::SubmitInfo;
using Mako::FrameRef;

void Between(vk::CommandBuffer command, vk::PipelineStageFlags from, vk::AccessFlags wrote, vk::PipelineStageFlags to, vk::AccessFlags uses) {
	vk::MemoryBarrier all {};
	all.srcAccessMask = wrote;
	all.dstAccessMask = uses;
	command.pipelineBarrier(from, to, {}, 1, &all, 0, nullptr, 0, nullptr);
}

void CopyPlane(vk::CommandBuffer command, vk::Buffer from, const GuidePlane& plane, const Mako::SharedImage& to) {
	vk::BufferImageCopy region {};
	region.bufferOffset     = plane.offset;
	region.bufferRowLength  = plane.pitch;
	region.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	region.imageExtent      = vk::Extent3D {plane.width, plane.height, 1};
	command.copyBufferToImage(from, static_cast<vk::Image>(to.image), vk::ImageLayout::eGeneral, 1, &region);
}

class Helix final: public Mako::Generator {
public:
	Helix(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, void (*works)(), Settings settings)
	    : m_guides(graphics, scheduler, guides), m_works(works), m_link(std::make_shared<Link>(graphics, scheduler, errands, std::move(settings))) {
		m_link->Start();
	}
	~Helix() override {
		m_guides.GiveBackAll(); // (waits for the last copies out of the buffer)
		m_guides.DestroyBuffer();
		m_link->End(m_last_tick);
	}

	[[nodiscard]] bool Failed() const override { return m_link->Failed(); }
	[[nodiscard]] bool Ready() const override { return m_link->Ready(); }
	void               Reset() override { m_fresh = true; }
	[[nodiscard]] bool RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) override;
	[[nodiscard]] bool Schedule() override;
	void               RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) override;
	void               Submitted(uint64_t tick) override {
		m_last_tick = std::max(m_last_tick, tick);
		m_guides.Submitted(tick);
	}
	void SetHudMoves(bool /*on*/) override {} // (HelixSR puts the HUD on itself)

	// Halfway only: the rest is not called.
	[[nodiscard]] bool CanDynamic() const override { return false; }
	[[nodiscard]] bool TakeGuides(GuideFrame* /*out*/, uint64_t /*boundary*/) override { return false; }
	[[nodiscard]] bool RecordInputDynamic(vk::CommandBuffer /*command*/, const FrameRef& /*real*/, const GuideFrame* /*guides*/) override { return false; }
	void               RecordOutputAt(vk::CommandBuffer /*command*/, const FrameRef& /*output*/, float /*t*/) override {}

private:
	bool Refuse(const GuideFrame& guides) {
		m_guides.Drop(guides);
		m_fresh = true;
		return false;
	}
	void Copy(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides, bool no_hud);

	Mako::Guides                m_guides;
	void                        (*const m_works)();
	const std::shared_ptr<Link> m_link; // shared with its errands, the last of which ends it

	Wire::Frame m_frame {};
	bool        m_fresh     = true; // the next frame begins a history
	bool        m_linear    = false;
	uint64_t    m_done      = 0; // the timeline's value when the program is through with the last frame
	uint64_t    m_last_tick = 0, m_frames = 0;
};

void Helix::Copy(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides, bool no_hud) {
	// (The native GPU wrote the buffer through its own mappings, and had finished before this flip.)
	Between(command, vk::PipelineStageFlagBits::eAllCommands, vk::AccessFlagBits::eMemoryWrite, vk::PipelineStageFlagBits::eTransfer,
	        vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eTransferWrite);
	CopyPlane(command, buffer, guides.depth, m_link->Image(Wire::kDepth));
	CopyPlane(command, buffer, guides.motion, m_link->Image(Wire::kMotion));
	if (no_hud) CopyPlane(command, buffer, guides.hudless, m_link->Image(Wire::kNoHud));
	m_link->Copies().In(static_cast<VkCommandBuffer>(command), static_cast<VkImageView>(real.view), m_link->Image(Wire::kReal), real.extent, m_linear);
	Between(command, vk::PipelineStageFlagBits::eTransfer | vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eTransferWrite | vk::AccessFlagBits::eShaderWrite,
	        vk::PipelineStageFlagBits::eAllCommands, vk::AccessFlagBits::eMemoryRead);
}

bool Helix::RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) {
	if (!Ready()) return false;
	m_guides.GiveBackDone();
	GuideFrame guides {};
	if (real.guides == kNoGuides || !m_guides.Take(real.guides, &guides)) {
		m_fresh = true;
		return false;
	}
	std::string      why;
	const vk::Buffer buffer = m_guides.Refresh(m_last_tick, &why);
	if (!buffer) {
		if (!why.empty()) m_link->Fail(why);
		return Refuse(guides);
	}
	const Link::Kind kind {real.extent, {guides.capacity_w, guides.capacity_h}, real.hdr, m_guides.TitleDepthInverted()};
	if (!m_link->IsFor(kind)) {
		m_link->Open(kind, m_last_tick);
		return Refuse(guides);
	}
	const bool no_hud = guides.hudless_ok && vk::Extent2D {guides.hudless.width, guides.hudless.height} == real.extent && guides.hudless.pitch >= guides.hudless.width;
	m_linear          = real.linear && !real.hdr;
	Copy(command, buffer, real, guides, no_hud);
	m_guides.Read(guides, false);

	m_frame       = {Wire::kFrameMagic, std::exchange(m_fresh, false) || guides.reset ? 1u : 0u, ++m_frames, guides.motion.width, guides.motion.height, no_hud ? 1u : 0u, 0};
	std::copy_n(guides.mv_scale, 2, m_frame.mv_scale);
	std::copy_n(guides.jitter, 2, m_frame.jitter);
	m_frame.near_plane = guides.near_plane;
	m_frame.far_plane  = guides.far_plane;
	m_frame.fov_y      = guides.fov_y;
	m_frame.frame_ms   = guides.frame_ms;

	if (m_done != 0) submit->AddWait(m_link->Timeline(), m_done); // the program is through with the images
	submit->AddSignal(m_link->Timeline(), m_done + 1);
	return true;
}

bool Helix::Schedule() {
	m_link->Ask(m_done + 1, m_frame); // (always: the next frame waits for what follows it)
	m_done += 2;
	if (m_frame.reset != 0 || Failed()) return false;
	m_works();
	return true;
}

void Helix::RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) {
	m_link->Copies().Out(static_cast<VkCommandBuffer>(command), m_link->Image(Wire::kOutput), static_cast<VkImageView>(output.view), output.extent, m_linear);
	submit->AddWait(m_link->Timeline(), m_done, vk::PipelineStageFlagBits::eComputeShader);
}

} // namespace

std::unique_ptr<Mako::Generator> MakeGenerator(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, void (*works)(), Settings settings) {
	return std::make_unique<Helix>(graphics, scheduler, errands, guides, works, std::move(settings));
}

} // namespace Picture::FrameGen::Helix
