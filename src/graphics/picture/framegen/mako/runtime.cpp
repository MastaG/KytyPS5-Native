// Kyty's runtime for MAKO FG's model, as a generator (generator.h: what comes from MAKO FG and what from Kyty). Per real frame, in the
// presenter's submissions on Kyty's queue:
//   Input:   the real frame goes into the older history image; this frame's guides (motion vectors, depth) become the flow tensor. For a
//            title with a picture without its HUD, that picture takes the real frame's place and the real frame goes into image 2.
//   Output:  MAKO FG's compositor (transport.spv, mode 2) writes the frame at time t straight into the presenter's, from the two history
//            images, the flow, the 211 weights, a zero mask and a zero camera-motion block; what only one real frame shows is filled in
//            from that frame, and the HUD is put back: unmoved, or each element where it is at time t (hud/step.h).
// Bounds: two or three history images at the output size, one flow tensor at the largest guide size and one mask buffer at the output size
// (1.25 bytes a pixel), all replaced on a size or format change and freed with the generator; descriptor sets for eight recordings.
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/framegen/hud/step.h"
#include "graphics/picture/framegen/mako/dump.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/picture/framegen/mako/gpuBuffer.h"
#include "graphics/picture/framegen/mako/guides.h"
#include "graphics/picture/framegen/mako/history.h"
#include "graphics/picture/framegen/mako/historyImages.h"
#include "graphics/picture/framegen/mako/memoryNeed.h"
#include "graphics/picture/framegen/mako/modelOnGpu.h"
#include "graphics/picture/framegen/mako/motion.h"
#include "graphics/picture/framegen/mako/opticalFlow.h"
#include "graphics/picture/framegen/mako/passes.h"
#include "graphics/picture/framegen/mako/passTimes.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

namespace Picture::FrameGen::Mako {
namespace {

using Libs::Graphics::CommandScheduler;
using Libs::Graphics::GraphicContext;
using Libs::Graphics::SubmitInfo;

constexpr auto kHdr10 = vk::Format::eA2B10G10R10UnormPack32;

struct ScreenSize { // as the shaders take it
	int32_t w, h;
};

class Runtime final: public Generator {
public:
	Runtime(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& source, TellUnusable unusable, RuntimeSettings settings);
	~Runtime() override;

	[[nodiscard]] bool Failed() const override { return m_failed || m_model->Now() == ModelOnGpu::State::Failed; }
	[[nodiscard]] bool Ready() const override { return !m_failed && m_model->Now() == ModelOnGpu::State::Made; }
	void               Reset() override;
	[[nodiscard]] bool RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* /*submit*/) override {
		return Input(command, real, false, nullptr);
	}
	[[nodiscard]] bool Schedule() override;
	void               RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* /*submit*/) override { Output(command, output, 0.5f); }
	void               Submitted(uint64_t tick) override;
	void               SetHudMoves(Hud::Wish wish) override;
	[[nodiscard]] bool NeedsGraphicsQueue() const override { return !m_settings.own_queue; }

	[[nodiscard]] bool CanDynamic() const override { return true; }
	[[nodiscard]] bool TakeGuides(GuideFrame* out, uint64_t boundary) override { return Ready() && m_guides.Take(boundary, out); }
	[[nodiscard]] bool RecordInputDynamic(vk::CommandBuffer command, const FrameRef& real, const GuideFrame* guides) override {
		return Input(command, real, true, guides);
	}
	void RecordOutputAt(vk::CommandBuffer command, const FrameRef& output, float t) override { Output(command, output, t); }

private:
	bool        Fail(const std::string& why); // answers false
	std::string Use() const; // of the model, for the log
	void        FreeAll();   // waits for the last submission

	bool Input(vk::CommandBuffer command, const FrameRef& real, bool dynamic, const GuideFrame* given);
	bool Takes(const FrameRef& real);
	bool EnsureTargets(const FrameRef& real);
	void PrepareTargets(vk::CommandBuffer command);
	void CopyReal(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& real);
	bool Usable(const GuideFrame& f);
	bool EnsureFlow(Size guides);
	bool MakeFlow(vk::CommandBuffer command, const Passes::Sets& sets, const GuideFrame& f, Dump::Sample sample);
	bool TakeHudless(vk::CommandBuffer command, const Passes::Sets& sets, const GuideFrame& f);
	bool CanTake(const FrameGen::GuidePlane& hudless);
	void LookAtHud(vk::CommandBuffer command, const GuideFrame& f);

	void Output(vk::CommandBuffer command, const FrameRef& output, float t);
	void Retime(vk::CommandBuffer command, const Passes::Sets& sets, float t);
	void Compose(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output, float t);
	void FillUncovered(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output);
	bool PutHudBack(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output, float t);
	void PasteHud(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output);

	// MAKO FG interpolates the title's pictures without HUD, and the newest real frame's HUD is put back.
	bool           HudlessSource() const { return m_settings.hud.on && m_guides.TitleHasHudless(); }
	bool           Hdr() const { return m_format == kHdr10; }
	ScreenSize     Screen() const { return {static_cast<int32_t>(m_extent.width), static_cast<int32_t>(m_extent.height)}; }
	Passes::Groups ScreenGroups() const { return Passes::Tiles8(m_extent.width, m_extent.height); }
	Dump::Shape    DumpShape() const { return {m_extent, m_flow_size.w, m_flow_size.h, m_format}; }

	GraphicContext&       m_graphics;
	CommandScheduler&     m_scheduler;
	const TellUnusable    m_unusable;
	const RuntimeSettings m_settings;
	// The motion this runtime was made for (another choice during play makes a new one). A build without the FidelityFX SDK runs the
	// title's motion, unless the player asked for the other by name: then OpticalFlow says that it cannot.
	const bool m_measure = m_settings.optical_flow && (OpticalFlow::Built() || m_settings.optical_flow_asked);
	bool       m_failed  = false;
	bool       m_freed   = false; // FreeAll was here

	Guides                            m_guides;
	const std::shared_ptr<ModelOnGpu> m_model;  // shared with the errand that makes it
	Passes&                           m_passes; // the model's
	OpticalFlow                       m_optical_flow;
	PassTimes                         m_times {m_graphics, m_settings.latency_log};
	Hud::Step                         m_hud; // the elements of the HUD
	Dump                              m_dump {m_graphics, m_scheduler, m_settings.dump, m_settings.hud.on, m_settings.own_queue};

	History       m_history;
	HistoryImages m_images {m_graphics, m_settings.own_queue};
	GpuBuffer     m_mask; // of the HUD, as MAKO FG's compositor reads it: zeros from its making on, for the HUD is put back instead (Paste)
	GpuBuffer     m_flow; // the flow tensor
	vk::Extent2D  m_extent {};
	vk::Format    m_format = vk::Format::eUndefined;
	bool          m_clear  = false; // the mask is new, with anything in it

	vk::Format     m_told_format = vk::Format::eUndefined; // the last one the log has as not taken
	UnusableGuides m_unusable_guides;

	// The last pair's flow, made again when a frame at another time is asked for.
	Size          m_flow_size;
	FlowConstants m_flow_made {};
	bool          m_can_retime = false;

	uint64_t m_last_tick = 0;
	uint64_t m_generated = 0, m_without_guides = 0, m_retimed = 0;
	vk::Rect2D m_marked; // the last frame's
	vk::Extent2D m_told_hudless {}; // the size of a picture without HUD that the log has last, where it is not the frame's
	uint64_t m_hudless = 0, m_not_hudless = 0, m_stale_hud = 0; // real frames of a title with a picture without HUD
};

bool Runtime::Fail(const std::string& why) {
	if (!m_failed) std::fprintf(stderr, "[MAKO FG] Kyty's runtime: %s; frame generation stays off\n", why.c_str());
	m_failed = true;
	return false;
}

Runtime::Runtime(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& source, TellUnusable unusable, RuntimeSettings settings)
    : m_graphics(graphics), m_scheduler(scheduler), m_unusable(unusable), m_settings(std::move(settings)), m_guides(graphics, scheduler, source),
      m_model(std::make_shared<ModelOnGpu>(graphics, scheduler, m_settings.model_dir, Use(), m_settings.own_queue)), m_passes(m_model->passes),
      m_optical_flow(graphics, scheduler, errands, m_settings.optical_flow_asked, m_settings.own_queue), m_hud(graphics, errands, [&scheduler](uint64_t tick) { return scheduler.IsFree(tick); }) {
	errands.Add([model = m_model] {
		model->Make();
		return true;
	});
}

std::string Runtime::Use() const {
	return std::string("Motion: ") +
	       (m_measure ? "FSR 3 optical flow between the frames (KYTY_MAKO_FG_VARIANT=flow, the default)"
	                  : "the title's motion vectors (KYTY_MAKO_FG_VARIANT=game, or no optical flow in this build)") +
	       "; HUD: " +
	       (HudlessSource()     ? "the title's HUD-less frames are interpolated and the newest real frame's HUD is put back"
	        : m_settings.hud.on ? "none (the title's profile names no HUD-less frame)"
	                            : "off (KYTY_MAKO_FG_HUD_MASK=0)") +
	       "; no camera-motion model";
}

Runtime::~Runtime() {
	FreeAll();
}

void Runtime::FreeAll() {
	if (std::exchange(m_freed, true)) return;
	if (m_last_tick != 0) m_scheduler.Wait(m_last_tick);
	m_dump.Destroy();
	m_times.Destroy();
	m_guides.GiveBackAll();
	m_images.Destroy();
	m_mask.Destroy(m_graphics);
	m_optical_flow.Destroy();
	m_hud.Free();
	m_flow.Destroy(m_graphics);
	m_guides.DestroyBuffer();
	m_model->Leave();
}

void Runtime::Reset() {
	m_history.Forget();
	m_optical_flow.Forget();
}

void Runtime::Submitted(uint64_t tick) {
	m_last_tick = std::max(m_last_tick, tick);
	m_dump.Submitted(tick);
	m_passes.Submitted(tick);
	m_guides.Submitted(tick);
	m_hud.Submitted(tick);
	if (m_failed) FreeAll(); // (now, not only with the object: the presenter drops a failed one at its next flip or vblank. The submission may have used what it holds)
}

void Runtime::SetHudMoves(Hud::Wish wish) {
	m_hud.Want(Failed() ? Hud::Wish::Off : wish);
	if (m_hud.Wanted() && !HudlessSource()) m_hud.Cannot(m_settings.hud.on ? "nothing to do: this title's profile names no picture without HUD" : "nothing to do: KYTY_MAKO_FG_HUD_MASK=0");
}

bool Runtime::Schedule() {
	if (!m_history.Interpolates()) return false;
	m_generated++;
	if (m_generated == 1 || m_generated % 3600 == 0) {
		const auto n = [](uint64_t v) { return static_cast<unsigned long long>(v); };
		std::fprintf(stderr,
		             "[MAKO FG] Kyty's runtime: %llu frames generated (flow %ux%u, motion: %s; %llu real frames "
		             "without guides; HUD-less frames interpolated on %llu frames, %llu without one (%llu of those with the frame before's "
		             "HUD); %llu flows re-timed for the dynamic cadence)\n",
		             n(m_generated), m_flow_size.w, m_flow_size.h,
		             !m_measure                ? "the title's motion vectors"
		             : m_optical_flow.Failed() ? "the title's motion vectors (FSR 3 optical flow failed, see above)"
		                                       : "FSR 3 optical flow",
		             n(m_without_guides), n(m_hudless), n(m_not_hudless), n(m_stale_hud), n(m_retimed));
	}
	return true;
}

// `given`: the guides of the dynamic cadence, taken before (null: none); at 2x they are taken here.
bool Runtime::Input(vk::CommandBuffer command, const FrameRef& real, bool dynamic, const GuideFrame* given) {
	m_can_retime = false;
	m_marked     = real.marked;
	m_guides.NextFrame(m_last_tick);
	if (!Ready() || !Takes(real) || !EnsureTargets(real)) {
		if (given != nullptr) m_guides.Drop(*given);
		m_hud.Skip();
		return false;
	}
	m_dump.Write(false);
	m_guides.GiveBackDone();
	m_times.Start(command);
	PrepareTargets(command);
	const auto& sets   = m_passes.Next();
	auto        sample = Dump::Sample::None;
	if (dynamic) {
		m_dump.Drop();
	} else {
		sample = m_dump.NextFrame(m_history.HasFrame());
	}
	CopyReal(command, sets, real);
	m_times.Mark(command, "copy of the real frame");
	if (sample == Dump::Sample::Kept && !m_dump.RecordKept(command, m_images.Image(m_history.Older()), DumpShape())) sample = Dump::Sample::None;

	History::Frame frame;
	frame.image2   = m_images.Has(2);
	frame.sample   = sample != Dump::Sample::None;
	frame.held_out = sample == Dump::Sample::Kept;
	GuideFrame f {};
	bool    have = given != nullptr;
	if (dynamic) {
		if (have) f = *given;
	} else {
		have = m_guides.Take(real.guides, &f);
	}
	if (have) {
		frame.motion = Usable(f);
		if (frame.motion) {
			frame.without_hud = MakeFlow(command, sets, f, sample);
			m_can_retime      = dynamic;
		}
		m_guides.Read(f, dynamic);
	} else {
		m_without_guides++;
	}
	// The next measurement would be over two frames, from the one before this to the one after it: twice the motion of that pair.
	if (!frame.motion) m_optical_flow.Forget();
	if (frame.without_hud && sample == Dump::Sample::None) {
		LookAtHud(command, f);
	} else {
		m_hud.Skip();
	}
	m_history.Add(frame);
	if (m_history.HudIsStale()) m_stale_hud++;
	if (sample == Dump::Sample::After && !frame.motion) m_dump.Drop();
	return true;
}

// A loading screen or a film can come in another format: the images and the model stay, for the frames after it.
bool Runtime::Takes(const FrameRef& real) {
	if (real.format == vk::Format::eR8G8B8A8Unorm || real.format == kHdr10) return true;
	if (std::exchange(m_told_format, real.format) != real.format) {
		std::fprintf(stderr, "[MAKO FG] Kyty's runtime: frames in Vulkan format %d are shown alone (it takes R8G8B8A8 and A2B10G10R10)\n", static_cast<int>(real.format));
	}
	Reset(); // (the next one that it takes does not follow the last)
	m_unusable(Unfit::Format);
	return false;
}

bool Runtime::EnsureTargets(const FrameRef& real) {
	if (m_images.Has(0) && real.extent == m_extent && real.format == m_format) return true;
	if (m_last_tick != 0) m_scheduler.Wait(m_last_tick);
	m_images.Destroy();
	m_mask.Destroy(m_graphics);
	m_extent = real.extent;
	m_format = real.format;
	if (const char* what = m_images.Create(m_extent, m_format, HudlessSource())) return Fail(what);
	if (!m_mask.Create(m_graphics, MaskBytes({m_extent.width, m_extent.height}), vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst, false,
	                   m_settings.own_queue)) {
		return Fail("mask buffer");
	}
	m_clear = true;
	m_history.Restart();
	const int images = m_images.Has(2) ? 3 : 2;
	std::fprintf(stderr, "[MAKO FG] Kyty's runtime: frames %ux%u (%s), history (%d images) and mask %.1f MiB\n", m_extent.width, m_extent.height,
	             Hdr() ? "HDR10" : "SDR", images, static_cast<double>(images * uint64_t {m_extent.width} * m_extent.height * 4 + m_mask.size) / 1048576.0);
	return true;
}

void Runtime::PrepareTargets(vk::CommandBuffer command) {
	m_images.Prepare(command);
	PassBarrier(command);
	if (!m_clear) return;
	command.fillBuffer(m_mask.buffer, 0, VK_WHOLE_SIZE, 0);
	command.fillBuffer(m_model->camera.buffer, 0, VK_WHOLE_SIZE, 0);
	PassBarrier(command);
	m_clear = false;
}

void Runtime::CopyReal(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& real) {
	const struct {
		ScreenSize size;
		int32_t    mode; // makoCopy.comp: a plain copy
	} constants {Screen(), 0};
	m_passes.Record(command, sets, Pass::Copy,
	                {m_passes.Sampled(real.view, vk::ImageLayout::eShaderReadOnlyOptimal), Passes::Storage(m_images.View(m_history.Older()))}, constants,
	                ScreenGroups());
}

// Whether a flow tensor can be made from these guides: their planes agree, and the buffers are there.
bool Runtime::Usable(const GuideFrame& f) {
	if (f.motion.width != f.depth.width || f.motion.height != f.depth.height || f.motion.width < 8 || f.motion.height < 8) {
		m_unusable_guides.Another(m_unusable);
		return false;
	}
	m_unusable_guides.Over();
	std::string why;
	if (!m_guides.Refresh(m_last_tick, &why)) return why.empty() ? false : Fail(why);
	return EnsureFlow({f.motion.width, f.motion.height});
}

bool Runtime::EnsureFlow(Size guides) {
	const Size           grid = m_measure ? VectorGrid(MeasuredSize({m_extent.width, m_extent.height})) : Size {};
	const vk::DeviceSize need = (TensorWords(guides) + uint64_t {grid.w} * grid.h) * 4;
	if (m_flow.buffer && m_flow.size >= need) return true;
	if (m_last_tick != 0) m_scheduler.Wait(m_last_tick);
	m_flow.Destroy(m_graphics);
	if (m_flow.Create(m_graphics, need, vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst, false, m_settings.own_queue)) return true;
	return Fail("flow buffer");
}

// This frame's guides into the flow tensor, and its picture without HUD into the history. True: it had one.
bool Runtime::MakeFlow(vk::CommandBuffer command, const Passes::Sets& sets, const GuideFrame& f, Dump::Sample sample) {
	vk::BufferMemoryBarrier written {}; // by the title's submissions
	written.srcAccessMask       = vk::AccessFlagBits::eMemoryWrite;
	written.dstAccessMask       = vk::AccessFlagBits::eShaderRead;
	written.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.buffer              = m_guides.Buffer();
	written.offset              = 0;
	written.size                = VK_WHOLE_SIZE;
	command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eComputeShader, {}, {}, written, {});
	m_passes.BindFlow(sets, m_guides.Buffer(), m_flow.buffer);
	m_flow_size = {f.motion.width, f.motion.height};
	m_flow_made = TitleMotion({f.motion.offset, f.motion.pitch}, {f.depth.offset, f.depth.pitch}, m_flow_size, f.mv_scale,
	                          sample == Dump::Sample::After ? 2 : 1, m_guides.TitleDepthInverted());
	// Measured motion needs the picture MAKO FG interpolates, so its flow comes last. (Not for a held-out sample: that needs the title's
	// motion over two frames.)
	const bool measure = m_measure && !m_optical_flow.Failed() && sample == Dump::Sample::None;
	if (!measure) {
		m_passes.RecordFlow(command, sets, m_flow_made);
		m_times.Mark(command, "flow tensor");
	}
	const bool without_hud = m_images.Has(2) && TakeHudless(command, sets, f);
	if (without_hud) m_times.Mark(command, "picture without HUD");
	if (measure) {
		const OpticalFlow::Frame picture {m_images.Image(m_history.Older()), m_images.View(m_history.Older()), m_extent, m_format};
		m_optical_flow.Record(command, m_passes, sets, picture, m_last_tick, m_flow.buffer, &m_flow_made); // (else the title's motion stays)
		m_times.Mark(command, "optical flow");
		m_passes.RecordFlow(command, sets, m_flow_made);
		m_times.Mark(command, "flow tensor");
	} else {
		m_optical_flow.Forget(); // (it did not see this frame)
	}
	return without_hud;
}

// A picture without HUD of the frame's size, or a smaller one of its shape (to a pixel of rounding), which is scaled. Any other would be
// stretched, and all of the frame would look like HUD beside it.
bool Runtime::CanTake(const FrameGen::GuidePlane& hudless) {
	const vk::Extent2D size {hudless.width, hudless.height};
	if (size == m_extent) return hudless.pitch >= size.width;
	const uint64_t across = uint64_t {size.width} * m_extent.height, down = uint64_t {size.height} * m_extent.width;
	const bool     shape  = (across > down ? across - down : down - across) <= std::max(m_extent.width, m_extent.height);
	const bool     fits   = size.width != 0 && size.height != 0 && size.width <= m_extent.width && size.height <= m_extent.height && shape &&
	                  hudless.pitch >= size.width && m_settings.hud.scaled;
	if (size != std::exchange(m_told_hudless, size)) {
		std::fprintf(stderr, "[MAKO FG] Kyty's runtime: the title's HUD-less frames are %ux%u, the display's %ux%u: %s\n", size.width, size.height,
		             m_extent.width, m_extent.height,
		             fits                 ? "scaled"
		             : !m_settings.hud.scaled ? "left out (KYTY_MAKO_FG_HUDLESS_SCALE=0)"
		                                  : "left out, not a smaller one of the same shape");
	}
	return fits;
}

// The real frame to image 2, its picture without HUD in its place in the history. False: it came without one.
bool Runtime::TakeHudless(vk::CommandBuffer command, const Passes::Sets& sets, const GuideFrame& f) {
	if (!f.hudless_ok || !CanTake(f.hudless)) {
		m_not_hudless++;
		return false;
	}
	const uint32_t image = m_history.Older();
	PassBarrier(command);
	vk::ImageCopy whole {};
	whole.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	whole.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	whole.extent         = vk::Extent3D {m_extent.width, m_extent.height, 1};
	command.copyImage(m_images.Image(image), vk::ImageLayout::eGeneral, m_images.Image(2), vk::ImageLayout::eGeneral, whole);
	PassBarrier(command);
	const struct {
		ScreenSize size, hudless;
		uint32_t   offset, pitch; // in 4-byte words
		uint32_t   packed10;
	} constants {Screen(), {static_cast<int32_t>(f.hudless.width), static_cast<int32_t>(f.hudless.height)}, static_cast<uint32_t>(f.hudless.offset / 4),
	             f.hudless.pitch, Hdr() ? 1u : 0u};
	m_passes.Record(command, sets, Pass::Hudless,
	                {Passes::Whole(m_guides.Buffer()), Passes::Storage(m_images.View(image)), m_passes.Sampled(m_images.View(2))}, constants, ScreenGroups());
	if (m_marked.extent.width != 0) { // (else HUD, and put back out of the newest frame)
		vk::ImageCopy marked = whole;
		marked.srcOffset = marked.dstOffset = vk::Offset3D {m_marked.offset.x, m_marked.offset.y, 0};
		marked.extent                       = vk::Extent3D {m_marked.extent.width, m_marked.extent.height, 1};
		PassBarrier(command);
		command.copyImage(m_images.Image(2), vk::ImageLayout::eGeneral, m_images.Image(image), vk::ImageLayout::eGeneral, marked);
		PassBarrier(command);
	}
	m_hudless++;
	return true;
}

// What moves in the HUD, for the pictures between the frame before, if there is one, and this.
void Runtime::LookAtHud(vk::CommandBuffer command, const GuideFrame& f) {
	if (!m_hud.Wanted()) return m_hud.Skip();
	PassBarrier(command);
	const Hud::Limits limits {.weigh = Hud::Limits::Weigh::Mako, .lo = m_settings.hud.PasteLo(Hdr()), .hi = m_settings.hud.PasteHi(Hdr())};
	const Hud::Motion motion {f.motion.offset, f.motion.pitch, {f.motion.width, f.motion.height}, {f.mv_scale[0], f.mv_scale[1]}};
	m_hud.Look(command,
	           {.size        = {m_extent.width, m_extent.height},
	            .format      = m_format,
	            .real        = {m_images.Image(2), vk::ImageLayout::eGeneral},
	            .without_hud = {m_images.Image(m_history.Older()), vk::ImageLayout::eGeneral},
	            .guides      = m_guides.Buffer(),
	            .motion      = motion,
	            .limits      = limits},
	           m_history.HasFrame());
	m_times.Mark(command, "HUD looked for");
}

// t: the generated frame's time between the pair (0.5 at 2x; the dynamic cadence's phase otherwise).
void Runtime::Output(vk::CommandBuffer command, const FrameRef& output, float t) {
	if (m_failed) return;
	PassBarrier(command);
	m_times.Start(command);
	const auto& sets = m_passes.Next();
	if (m_can_retime && t != m_flow_made.t) {
		Retime(command, sets, t);
		m_times.Mark(command, "flow tensor again");
	}
	Compose(command, sets, output, t);
	m_times.Mark(command, "MAKO FG's blend");
	PassBarrier(command);
	FillUncovered(command, sets, output);
	m_times.Mark(command, "fill");
	if (m_history.PutHudBack()) {
		PassBarrier(command);
		m_times.Mark(command, PutHudBack(command, sets, output, t) ? "HUD put where it is" : "HUD put back");
	}
	m_times.Generated();
	if (output.view) {
		m_dump.Record(command, {m_images.Image(m_history.Older()), m_images.Image(m_history.Newer()), output.image, m_flow.buffer}, DumpShape(), t);
	}
}

// The flow tensor for this t: F0 = t m, F1 = -(1 - t) m (makoFlow.comp).
void Runtime::Retime(vk::CommandBuffer command, const Passes::Sets& sets, float t) {
	m_passes.BindFlow(sets, m_guides.Buffer(), m_flow.buffer);
	m_flow_made.t = t;
	m_passes.RecordFlow(command, sets, m_flow_made);
	PassBarrier(command);
	m_retimed++;
}

// MAKO FG's compositor.
void Runtime::Compose(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output, float t) {
	const ScreenSize flow {static_cast<int32_t>(m_flow_size.w), static_cast<int32_t>(m_flow_size.h)};
	const struct {
		ScreenSize size;
		int32_t    plane; // values a plane of the flow tensor
		int32_t    mode;  // 2: generate
		ScreenSize flow;
		ScreenSize scale; // the pixel space the flows scale to: the frame's
		float      t;
	} constants {Screen(), flow.w * flow.h, 2, flow, Screen(), t};
	m_passes.Record(command, sets, Pass::Transport,
	                {Passes::Storage(output.view), Passes::Whole(m_flow.buffer), m_passes.Sampled(m_images.View(m_history.Older())),
	                 m_passes.Sampled(m_images.View(m_history.Newer())), Passes::Whole(m_model->weights.buffer), Passes::Whole(m_mask.buffer),
	                 Passes::Whole(m_model->camera.buffer)},
	                constants, ScreenGroups(), output.format == kHdr10);
}

// Occlusion: the pixels only one real frame shows, from that frame alone (makoFill.comp).
void Runtime::FillUncovered(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output) {
	const ScreenSize flow {static_cast<int32_t>(m_flow_size.w), static_cast<int32_t>(m_flow_size.h)};
	const struct {
		ScreenSize size, flow;
		uint32_t   plane; // values a plane of the flow tensor
	} constants {Screen(), flow, m_flow_size.w * m_flow_size.h};
	m_passes.Record(command, sets, Pass::Fill,
	                {Passes::Storage(output.view), m_passes.Sampled(m_images.View(m_history.Older())), m_passes.Sampled(m_images.View(m_history.Newer())),
	                 Passes::Whole(m_flow.buffer)},
	                constants, ScreenGroups());
}

// True: each element where it is at t. False: unmoved, as without the switch; so are, with it, the first pair of a history and the frame before's HUD.
bool Runtime::PutHudBack(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output, float t) {
	const Hud::Image real {m_images.Image(2), vk::ImageLayout::eGeneral}, without_hud {m_images.Image(m_history.HudlessOf2()), vk::ImageLayout::eGeneral};
	if (!m_hud.Takes(real, without_hud, output.image)) {
		PasteHud(command, sets, output);
		return false;
	}
	m_hud.Put(command, t);
	return true;
}

// Image 2's HUD back on the frame interpolated from pictures without HUD (makoHudPaste.comp).
void Runtime::PasteHud(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& output) {
	const struct {
		ScreenSize size;
		float      lo, hi;
	} constants {Screen(), m_settings.hud.PasteLo(Hdr()), m_settings.hud.PasteHi(Hdr())};
	m_passes.Record(command, sets, Pass::Paste,
	                {Passes::Storage(output.view), m_passes.Sampled(m_images.View(2)), m_passes.Sampled(m_images.View(m_history.HudlessOf2()))}, constants,
	                ScreenGroups(), output.format == kHdr10);
}

} // namespace

std::unique_ptr<Generator> MakeRuntime(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& source, TellUnusable unusable,
                                       RuntimeSettings settings) {
	return std::make_unique<Runtime>(graphics, scheduler, errands, source, unusable, std::move(settings));
}

} // namespace Picture::FrameGen::Mako
