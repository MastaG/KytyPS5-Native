#include "graphics/picture/framegen/helix/generator.h"

#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/framegen/helix/link.h"
#include "graphics/picture/framegen/helix/moments.h"
#include "graphics/picture/framegen/hud/step.h"
#include "graphics/picture/framegen/mako/guides.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <initializer_list>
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

constexpr vk::Format kTenBit = vk::Format::eA2B10G10R10UnormPack32;

class Helix final: public Generator {
public:
	Helix(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, void (*works)(), TellUnusable unusable, Settings settings)
	    : m_scheduler(scheduler), m_guides(graphics, scheduler, guides), m_hud(graphics, errands, [&scheduler](uint64_t tick) { return scheduler.IsFree(tick); }), m_works(works), m_unusable(unusable),
	      m_link(std::make_shared<Link>(graphics, scheduler, errands, std::move(settings))) {
		m_link->Start();
	}
	~Helix() override {
		if (m_last_tick != 0) m_scheduler.Wait(m_last_tick);
		m_hud.Free();
		m_guides.GiveBackAll();
		m_guides.DestroyBuffer();
		m_link->End(m_last_tick);
	}

	[[nodiscard]] bool Failed() const override { return m_link->Failed(); }
	[[nodiscard]] Ended HowEnded() const override { return m_link->HowEnded(); }
	[[nodiscard]] bool Ready() const override { return m_link->Ready(); }
	void               Reset() override {
		m_fresh = true;
		if (!m_coming) m_hud.Skip(); // (the picture on its way still gets the HUD of its pair: Through)
	}
	void               Submitted(uint64_t tick) override {
		m_last_tick = std::max(m_last_tick, tick);
		m_guides.Submitted(tick);
		m_hud.Submitted(tick);
	}
	void SetHudMoves(Hud::Wish wish) override {
		m_hud.Want(Failed() ? Hud::Wish::Off : wish);
		if (m_hud.Wanted() && !m_guides.TitleHasHudless()) m_hud.Cannot("nothing to do: this title's profile names no picture without HUD");
	}

	[[nodiscard]] bool TakeGuides(GuideFrame* out, uint64_t boundary) override {
		if (!Ready()) return false;
		m_guides.GiveBackDone();
		return m_guides.Take(boundary, out);
	}
	[[nodiscard]] bool Give(vk::CommandBuffer command, const FrameRef& real, const GuideFrame& guides, SubmitInfo* submit) override;
	[[nodiscard]] bool Ask(float t) override;
	[[nodiscard]] bool There(bool wait) override;
	void               Copy(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) override;
	void               Drop() override {
		m_said = m_done;
		Through();
	}
	void EndPair() override;

private:
	bool Refuse(const GuideFrame& guides) {
		m_guides.Drop(guides);
		Reset();
		return false;
	}
	[[nodiscard]] bool Takes(const FrameRef& real);
	void Input(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides, bool no_hud);
	enum class Goes : uint8_t { FromProgram, ToProgram };
	void Hand(vk::CommandBuffer command, Goes goes, std::initializer_list<Wire::Image> images) const;
	void Tell(const Order& order);
	void Through() { // with the picture that was on its way
		m_coming = false;
		if (m_fresh) m_hud.Skip();
	}
	bool LookAtHud(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides);
	[[nodiscard]] Hud::Image Shared(Wire::Image image) const { return {static_cast<vk::Image>(m_link->Image(image).image), vk::ImageLayout::eGeneral}; }

	CommandScheduler&           m_scheduler;
	Mako::Guides                m_guides;
	Hud::Step                   m_hud; // elements of the HUD that go with the scene
	void                        (*const m_works)();
	const TellUnusable          m_unusable;
	bool                        m_told_works = false;
	const std::shared_ptr<Link> m_link; // shared with its errands, the last of which ends it

	Wire::Frame m_frame {};
	bool        m_fresh     = true; // the next frame begins a history
	bool        m_linear    = false;
	Pair        m_pair; // what the program was asked for since the last frame
	bool        m_no_hud    = false; // the last frame came with a picture without HUD
	uint64_t    m_said = 0, m_done = 0; // the timeline's last values: what the program waits for before a picture, and what it is through with it at
	bool        m_coming = false;       // a picture was asked for, and is neither copied nor dropped
	float       m_at     = 0;           // ... it is so far between the two frames
	vk::Format  m_told_format = vk::Format::eUndefined;
	uint64_t    m_last_tick = 0, m_frames = 0;
};

// Whose the shared images are: the program's between two submissions here, and in one of them the queue's that runs it, which can be another each time (the presenter's own
// or the graphics queue). The pictures that CopyPass copies it hands over and back itself; what else touches them comes between a pair of these.
void Helix::Hand(vk::CommandBuffer command, Goes goes, std::initializer_list<Wire::Image> images) const {
	const uint32_t                                    here = m_scheduler.RecordingFamily();
	std::array<vk::ImageMemoryBarrier, Wire::kImages> hand {};
	uint32_t                                          count = 0;
	for (const auto image: images) {
		auto& b               = hand[count++];
		b.srcAccessMask       = vk::AccessFlagBits::eMemoryWrite;
		b.dstAccessMask       = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
		b.oldLayout           = vk::ImageLayout::eGeneral;
		b.newLayout           = vk::ImageLayout::eGeneral;
		b.srcQueueFamilyIndex = goes == Goes::FromProgram ? VK_QUEUE_FAMILY_EXTERNAL : here;
		b.dstQueueFamilyIndex = goes == Goes::FromProgram ? here : VK_QUEUE_FAMILY_EXTERNAL;
		b.image               = Shared(image).image;
		b.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	}
	command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands, {}, 0, nullptr, 0, nullptr, count, hand.data());
}

void Helix::Input(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides, bool no_hud) {
	// (The native GPU wrote the buffer through its own mappings, and had finished before this flip.)
	Between(command, vk::PipelineStageFlagBits::eAllCommands, vk::AccessFlagBits::eMemoryWrite, vk::PipelineStageFlagBits::eTransfer,
	        vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eTransferWrite);
	Hand(command, Goes::FromProgram, {Wire::kNoHud, Wire::kDepth, Wire::kMotion});
	CopyPlane(command, buffer, guides.depth, m_link->Image(Wire::kDepth));
	CopyPlane(command, buffer, guides.motion, m_link->Image(Wire::kMotion));
	if (no_hud) CopyPlane(command, buffer, guides.hudless, m_link->Image(Wire::kNoHud));
	m_link->Copies().In(static_cast<VkCommandBuffer>(command), m_scheduler.RecordingFamily(), static_cast<VkImageView>(real.view), m_link->Image(Wire::kReal), real.extent, m_linear);
	Hand(command, Goes::FromProgram, {Wire::kReal});
	if (no_hud && real.marked.extent.width != 0) { // it belongs to the scene, though the picture without HUD does not have it: else it would stand still
		vk::ImageCopy region {};
		region.srcSubresource = region.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		region.srcOffset = region.dstOffset = vk::Offset3D {real.marked.offset.x, real.marked.offset.y, 0};
		region.extent                       = vk::Extent3D {real.marked.extent.width, real.marked.extent.height, 1};
		Between(command, vk::PipelineStageFlagBits::eTransfer | vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eTransferWrite | vk::AccessFlagBits::eShaderWrite,
		        vk::PipelineStageFlagBits::eTransfer, vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eTransferWrite);
		command.copyImage(Shared(Wire::kReal).image, vk::ImageLayout::eGeneral, Shared(Wire::kNoHud).image, vk::ImageLayout::eGeneral, 1, &region);
	}
	Between(command, vk::PipelineStageFlagBits::eTransfer | vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eTransferWrite | vk::AccessFlagBits::eShaderWrite,
	        vk::PipelineStageFlagBits::eAllCommands, vk::AccessFlagBits::eMemoryRead);
}

// Whether Kyty puts the HUD on the picture that comes: then HelixSR is to make one without. As MAKO FG's runtime (mako/runtime.cpp).
bool Helix::LookAtHud(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides) {
	const bool ten_bit = real.format == kTenBit;
	const auto format  = ten_bit ? kTenBit : vk::Format::eR8G8B8A8Unorm;
	if (!m_hud.Wanted() || m_linear || real.format != format) { // (its shaders write into the presenter's frame as it is)
		m_hud.Skip();
		return false;
	}
	const Mako::HudSettings usual;
	m_hud.Look(command,
	           {.size        = {real.extent.width, real.extent.height},
	            .format      = format,
	            .real        = Shared(Wire::kReal),
	            .without_hud = Shared(Wire::kNoHud),
	            .guides      = buffer,
	            .motion      = {guides.motion.offset, guides.motion.pitch, {guides.motion.width, guides.motion.height}, {guides.mv_scale[0], guides.mv_scale[1]}},
	            .limits      = {.weigh = Hud::Limits::Weigh::Mako, .lo = usual.PasteLo(ten_bit), .hi = usual.PasteHi(ten_bit)}},
	           !m_fresh && !guides.reset);
	return m_hud.Follows();
}

// The shared images have 8 bits a colour, or 10 for PQ (Wire::Open::ten_bit); a frame of linear light in SDR is encoded on its way into them. A film or a loading screen can come in another
// format: the program stays, for the frames after it.
bool Helix::Takes(const FrameRef& real) {
	if (real.format == kTenBit || !real.hdr) return true;
	if (std::exchange(m_told_format, real.format) != real.format) {
		std::fprintf(stderr, "[HelixSR FG] HDR frames in Vulkan format %d are shown alone (it takes A2B10G10R10)\n", static_cast<int>(real.format));
	}
	m_unusable(Unfit::Format);
	return false;
}

// `guides` are given back, whatever comes of it.
bool Helix::Give(vk::CommandBuffer command, const FrameRef& real, const GuideFrame& guides, SubmitInfo* submit) {
	if (!Ready() || !Takes(real)) return Refuse(guides);
	std::string      why;
	const vk::Buffer buffer = m_guides.Refresh(m_last_tick, &why);
	if (!buffer) {
		if (!why.empty()) m_link->Fail(why);
		return Refuse(guides);
	}
	const Link::Kind kind {real.extent, {guides.capacity_w, guides.capacity_h}, real.hdr, real.format == kTenBit, m_guides.TitleDepthInverted()};
	if (!m_link->IsFor(kind)) {
		m_link->Open(kind, m_last_tick);
		return Refuse(guides);
	}
	const bool no_hud = guides.hudless_ok && vk::Extent2D {guides.hudless.width, guides.hudless.height} == real.extent && guides.hudless.pitch >= guides.hudless.width;
	m_linear          = real.linear && !real.hdr;
	if (std::exchange(m_no_hud, no_hud) != no_hud) Reset(); // (nothing is made between a scene with the HUD in it and one without)
	EndPair();
	if (m_done != 0) (void)m_link->Await(m_done); // the program is through with the images: as a rule long ago
	if (m_said > m_done) submit->AddWait(m_link->Timeline(), m_said); // the last submission that touched them, which can be on another queue; its signal is on its way
	Input(command, buffer, real, guides, no_hud);
	bool own_hud = false;
	if (no_hud) {
		own_hud = LookAtHud(command, buffer, real, guides);
	} else {
		m_hud.Skip();
	}
	Hand(command, Goes::ToProgram, {Wire::kReal, Wire::kNoHud, Wire::kDepth, Wire::kMotion});
	m_guides.Read(guides, false);

	m_frame       = {Wire::kFrameMagic, std::exchange(m_fresh, false) || guides.reset ? 1u : 0u, ++m_frames, guides.motion.width, guides.motion.height, no_hud ? 1u : 0u, own_hud ? 1u : 0u, {}, {}, 0, 0, 0, 0, 0, 0, 0, 0};
	std::copy_n(guides.mv_scale, 2, m_frame.mv_scale);
	std::copy_n(guides.jitter, 2, m_frame.jitter);
	m_frame.near_plane = guides.near_plane;
	m_frame.far_plane  = guides.far_plane;
	m_frame.fov_y      = guides.fov_y;
	m_frame.frame_ms   = guides.frame_ms;

	m_said = std::max(m_said, m_done) + 1;
	submit->AddSignal(m_link->Timeline(), m_said);
	m_pair.Begin();
	return true;
}

// After the submission that signals m_said.
void Helix::Tell(const Order& order) {
	m_frame.before = order.before;
	m_frame.count  = order.moment.count;
	m_frame.index  = order.moment.index;
	m_link->Ask(m_said, m_frame);
	m_done = m_said + 1;
}

bool Helix::Ask(float t) {
	if (m_frame.reset != 0 || m_fresh || Failed()) return false; // (m_fresh: started over since the pair, whose HUD has been let go)
	const Order order = m_pair.For(t);
	if (order == Order {}) return false;
	Tell(order);
	m_coming = true;
	m_at     = order.moment.At();
	if (!std::exchange(m_told_works, true)) m_works();
	return true;
}

bool Helix::There(bool wait) {
	if (m_done == 0) return true; // (nothing yet)
	if (wait) (void)m_link->Await(m_done);
	return wait || m_link->Reached(m_done);
}

void Helix::Copy(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) {
	m_link->Copies().Out(static_cast<VkCommandBuffer>(command), m_scheduler.RecordingFamily(), m_link->Image(Wire::kOutput), static_cast<VkImageView>(output.view), output.extent, m_linear);
	if (m_frame.own_hud != 0 && m_hud.Takes(Shared(Wire::kReal), Shared(Wire::kNoHud), output.image)) {
		Hand(command, Goes::FromProgram, {Wire::kReal, Wire::kNoHud});
		Between(command, vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eShaderWrite, vk::PipelineStageFlagBits::eComputeShader,
		        vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite);
		m_hud.Put(command, m_at);
		Hand(command, Goes::ToProgram, {Wire::kReal, Wire::kNoHud});
	}
	m_said = m_done + 1;
	submit->AddSignal(m_link->Timeline(), m_said); // before that the program makes no other picture in the place of this one
	Through();
}

void Helix::EndPair() {
	if (m_fresh || Failed()) return;
	if (const Order rest = m_pair.Rest(); rest != Order {}) Tell(rest);
}

} // namespace

std::unique_ptr<Generator> MakeGenerator(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, void (*works)(), TellUnusable unusable,
                                         Settings settings) {
	return std::make_unique<Helix>(graphics, scheduler, errands, guides, works, unusable, std::move(settings));
}

} // namespace Picture::FrameGen::Helix
