#include "graphics/picture/framegen/helix/generator.h"

#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/framegen/helix/link.h"
#include "graphics/picture/framegen/helix/moments.h"
#include "graphics/picture/framegen/hud/step.h"
#include "graphics/picture/framegen/mako/guides.h"

#include <algorithm>
#include <array>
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

class Helix final: public Mako::Generator {
public:
	Helix(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, void (*works)(), Settings settings)
	    : m_scheduler(scheduler), m_guides(graphics, scheduler, guides), m_hud(graphics, errands, [&scheduler](uint64_t tick) { return scheduler.IsFree(tick); }), m_works(works),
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

	[[nodiscard]] bool NeedsGraphicsQueue() const override { return false; } // (copies and compute passes)
	[[nodiscard]] bool Failed() const override { return m_link->Failed(); }
	[[nodiscard]] bool Ready() const override { return m_link->Ready(); }
	void               Reset() override {
		m_fresh = true;
		m_hud.Skip();
	}
	[[nodiscard]] bool RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) override;
	[[nodiscard]] bool Schedule() override;
	void               RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) override;
	void               Submitted(uint64_t tick) override {
		m_last_tick = std::max(m_last_tick, tick);
		if (std::exchange(m_awaits, false)) m_pictures[m_picture++ % m_pictures.size()] = {tick, m_done};
		m_guides.Submitted(tick);
		m_hud.Submitted(tick);
	}
	void SetHudMoves(bool on) override {
		m_hud.Want(on && !Failed());
		if (m_hud.Wanted() && !m_guides.TitleHasHudless()) m_hud.Cannot("nothing to do: this title's profile names no picture without HUD");
	}

	[[nodiscard]] bool CanDynamic() const override { return true; }
	[[nodiscard]] bool TakeGuides(GuideFrame* out, uint64_t boundary) override { return Ready() && m_guides.Take(boundary, out); }
	[[nodiscard]] bool RecordInputDynamic(vk::CommandBuffer command, const FrameRef& real, const GuideFrame* guides) override;
	[[nodiscard]] bool RecordOutputAt(vk::CommandBuffer command, const FrameRef& output, float t) override;
	[[nodiscard]] bool InTwo() const override { return true; } // (the program works between the two)
	[[nodiscard]] bool WantsEveryPair() const override { return true; } // (a history begins with a frame alone: no picture for the whole next pair)
	void               AddTo(SubmitInfo* submit) override { *submit = std::exchange(m_submit, {}); }
	void               AwaitPicture(uint64_t tick) override;

private:
	bool Refuse(const GuideFrame& guides) {
		m_guides.Drop(guides);
		Reset();
		return false;
	}
	void Copy(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides, bool no_hud);
	enum class Goes : uint8_t { FromProgram, ToProgram };
	void Hand(vk::CommandBuffer command, Goes goes, std::initializer_list<Wire::Image> images) const;
	bool Input(vk::CommandBuffer command, const FrameRef& real, const GuideFrame& guides, SubmitInfo* submit);
	void Ask(const Order& order);
	void Output(vk::CommandBuffer command, const FrameRef& output, float t, SubmitInfo* submit);
	bool LookAtHud(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides);
	[[nodiscard]] Hud::Image Shared(Wire::Image image) const { return {static_cast<vk::Image>(m_link->Image(image).image), vk::ImageLayout::eGeneral}; }

	CommandScheduler&           m_scheduler;
	Mako::Guides                m_guides;
	Hud::Step                   m_hud; // elements of the HUD that go with the scene
	void                        (*const m_works)();
	const std::shared_ptr<Link> m_link; // shared with its errands, the last of which ends it

	Wire::Frame m_frame {};
	bool        m_fresh     = true; // the next frame begins a history
	bool        m_linear    = false;
	Pair        m_pair; // what the program was asked for since the last frame
	bool        m_dynamic   = false;
	bool        m_no_hud    = false; // the last frame came with a picture without HUD
	uint64_t    m_said = 0, m_done = 0; // the timeline's last values: of a submission here, and of the program, through with what it was asked for
	bool        m_awaits = false; // the next submission waits for m_done
	struct Awaited {
		uint64_t tick = 0, done = 0; // the submission that waits, and the value it waits for
	};
	std::array<Awaited, 8> m_pictures {}; // the last ones: more than can wait for the display
	size_t                 m_picture = 0;
	SubmitInfo  m_submit;               // the dynamic cadence: for the next submission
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

void Helix::Copy(vk::CommandBuffer command, vk::Buffer buffer, const FrameRef& real, const GuideFrame& guides, bool no_hud) {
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

bool Helix::RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) {
	if (!Ready()) return false;
	m_guides.GiveBackDone();
	GuideFrame guides {};
	if (real.guides == kNoGuides || !m_guides.Take(real.guides, &guides)) {
		Reset();
		return false;
	}
	m_dynamic = false;
	return Input(command, real, guides, submit);
}

// `guides` are given back, whatever comes of it.
bool Helix::Input(vk::CommandBuffer command, const FrameRef& real, const GuideFrame& guides, SubmitInfo* submit) {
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
	Copy(command, buffer, real, guides, no_hud);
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

	if (m_done != 0) submit->AddWait(m_link->Timeline(), m_done); // the program is through with the images
	m_said = std::max(m_said, m_done) + 1;
	submit->AddSignal(m_link->Timeline(), m_said);
	m_pair.Begin();
	return true;
}

// After the submission that signals m_said, or before it: the program is told once the GPU is there.
void Helix::Ask(const Order& order) {
	m_frame.before = order.before;
	m_frame.count  = order.moment.count;
	m_frame.index  = order.moment.index;
	m_link->Ask(m_said, m_frame);
	m_done = m_said + 1;
}

bool Helix::Schedule() {
	if (m_dynamic) return !Failed();
	Ask(m_pair.Rest()); // (halfway; always: the next frame waits for what follows it)
	if (m_frame.reset != 0 || Failed()) return false;
	m_works();
	return true;
}

void Helix::Output(vk::CommandBuffer command, const FrameRef& output, float t, SubmitInfo* submit) {
	m_link->Copies().Out(static_cast<VkCommandBuffer>(command), m_scheduler.RecordingFamily(), m_link->Image(Wire::kOutput), static_cast<VkImageView>(output.view), output.extent, m_linear);
	if (m_frame.own_hud != 0 && m_hud.Takes(Shared(Wire::kReal), Shared(Wire::kNoHud), output.image)) {
		Hand(command, Goes::FromProgram, {Wire::kReal, Wire::kNoHud});
		Between(command, vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eShaderWrite, vk::PipelineStageFlagBits::eComputeShader,
		        vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite);
		m_hud.Put(command, t);
		Hand(command, Goes::ToProgram, {Wire::kReal, Wire::kNoHud});
	}
	submit->AddWait(m_link->Timeline(), m_done, vk::PipelineStageFlagBits::eComputeShader);
	m_awaits = true;
}

// (A picture's own submission is the last of these up to its present_tick, also where that is by now the one that drew it for the display.)
void Helix::AwaitPicture(uint64_t tick) {
	uint64_t done = 0;
	for (const auto& picture: m_pictures) {
		if (picture.tick <= tick) done = std::max(done, picture.done);
	}
	if (done != 0) (void)m_link->Await(done);
}

void Helix::RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) {
	Output(command, output, kHalfway.At(), submit);
}

bool Helix::RecordInputDynamic(vk::CommandBuffer command, const FrameRef& real, const GuideFrame* guides) {
	m_dynamic = true;
	if (guides == nullptr) return true; // the first of a history, without depth and motion: the history begins with the one after it, which has them
	if (!Ready()) return Refuse(*guides);
	m_guides.GiveBackDone();
	if (const Order rest = m_fresh ? Order {} : m_pair.Rest(); rest != Order {}) Ask(rest); // (into the image of the pictures that are shown: the last one was copied)
	return Input(command, real, *guides, &m_submit);
}

bool Helix::RecordOutputAt(vk::CommandBuffer command, const FrameRef& output, float t) {
	if (m_frame.reset != 0 || m_fresh || Failed()) return false; // (m_fresh: started over since the pair, whose HUD has been let go)
	const Order order = m_pair.For(t);
	if (order == Order {}) return false;
	Ask(order);
	Output(command, output, order.moment.At(), &m_submit);
	m_said = m_done + 1;
	m_submit.AddSignal(m_link->Timeline(), m_said); // before that the program makes no other picture in the place of this one
	m_works();
	return true;
}

} // namespace

std::unique_ptr<Mako::Generator> MakeGenerator(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, void (*works)(), Settings settings) {
	return std::make_unique<Helix>(graphics, scheduler, errands, guides, works, std::move(settings));
}

} // namespace Picture::FrameGen::Helix
