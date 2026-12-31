#include "graphics/picture/framegen/fsr3/generator.h"

#include "graphics/picture/framegen/fsr3/frameDump.h"
#include "graphics/picture/framegen/fsr3/generatorRules.h"
#include "graphics/picture/framegen/fsr3/heldGuides.h"
#include "graphics/picture/framegen/fsr3/importedGuides.h"
#include "graphics/picture/framegen/fsr3/scaler.h"
#include "graphics/picture/framegen/fsr3/workingSize.h"
#include "graphics/picture/framegen/fsr3/works.h"
#include "graphics/picture/framegen/hud/step.h"
#include "graphics/picture/framegen/madeAside.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

namespace Picture::FrameGen::Fsr3 {
namespace {

bool FormatTaken(vk::Format f) {
	return f == vk::Format::eA2B10G10R10UnormPack32 || f == vk::Format::eR8G8B8A8Unorm || f == vk::Format::eB8G8R8A8Unorm;
}
bool Taken(const Target& real) {
	return FormatTaken(real.format) && LargeEnough(SizeOf(real.extent));
}

} // namespace

struct Generator::Impl {
	Impl(GraphicContext& graphics, const Setup& how)
	    : g(graphics), setup(how), shared_health(std::make_shared<Health>(how.front.off)), health(*shared_health),
	      queues(how.settings.own_queue ? Queues::Any : Queues::Graphics), scaler(graphics, queues, health, how.passed),
	      works(*how.errands, how.passed,
	            [&graphics, settings = how.settings, shared = shared_health](const Works::Wanted& wanted) {
		            auto made = std::make_unique<Works>(graphics, settings, shared);
		            return made->Make(wanted) ? std::move(made) : nullptr;
	            }),
	      working(graphics, how.settings.working_height, how.settings.working_exact, health, queues, scaler), imported(graphics, setup.front.guides, health, queues),
	      held(how.front.guides.release), hud(graphics, *how.errands, how.passed), dump(graphics, how.settings.dump, how.started, queues) {}
	~Impl();

	// Frames of the size the generator works at.
	bool Begin(vk::CommandBuffer command, const Target& real);
	bool Record(vk::CommandBuffer command, const Target& real, const Target& output);
	bool Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const Guides& f, bool pair_reset);
	bool Generate(vk::CommandBuffer command, const Target& real, const Target& output, float phase);

	bool Ready(const Target& real, const Guides& f, bool dynamic);
	void LookAtHud(vk::CommandBuffer command, const Target& real, const Guides& f, bool follows);
	bool HudIsPut(const Target& real, const Target& output, FidelityFx::Frame* frame);
	void PutHud(vk::CommandBuffer command, const Target& output, float phase);
	bool HasWorks(const Target& real, vk::Extent2D largest, bool dynamic);
	void FreeAll(); // waits for the GPU
	void TellNotTaken(const Target& real);
	void TellFrame() const;

	Encoding Colors() const { return {works.Now()->For().pq, linear}; }

	GraphicContext& g;
	const Setup     setup;
	const std::shared_ptr<Health> shared_health;
	Health&         health;
	const Queues    queues;
	Scaler          scaler;
	MadeAside<Works> works;
	WorkingSize     working;
	ImportedGuides  imported;
	HeldGuides      held;
	Hud::Step       hud; // its elements
	FrameDump       dump;

	bool pq_wanted = false; // SetHdr: for the next frame
	bool linear    = false; // of the last frame; no resource depends on it

	DepthConvention depth_convention;

	Guides   guides {};            // of the last frame
	uint64_t last_boundary = 0;    // of the last guides taken
	uint64_t last_tick     = 0;    // of the last submission
	uint64_t frame_id      = 0;    // FidelityFX's number: the next frame's in fixed 2x, the last pair's in the dynamic mode
	bool     reset         = true; // the next frame (dynamic: the next pair) does not follow the last one
	bool     prime         = true; // dynamic: nothing to generate from yet, the next Generate only fills the history

	UnusableGuides            unusable_guides;
	bool                      freed = false; // after a failure
	std::optional<vk::Format> told_format; // the last frame TellNotTaken spoke of
	vk::Extent2D              told_size {};
};

Generator::Impl::~Impl() {
	FreeAll();
}

void Generator::Impl::FreeAll() {
	if (works.Now() != nullptr || imported.Buffer() || working.Made() || scaler.Made()) WaitIdle(g, queues);
	works.Free();
	hud.Free();
	working.Free();
	scaler.Free();
	imported.Free();
	held.ReleaseAll();
	dump.Free();
}

// The contexts and images for frames like `real`, sized once for the largest guides any frame can have. A change has them made anew and starts the history over.
// False: they are being made, or could not be (Health). Until they are there the game's frames are shown alone.
bool Generator::Impl::HasWorks(const Target& real, vk::Extent2D largest, bool dynamic) {
	if (linear != real.linear) {
		linear = real.linear;
		reset  = true;
		prime  = true;
	}
	const uint32_t depth = depth_convention.Settled(setup.front.guides.depth_flags(), works.Now() != nullptr);
	switch (works.For({real.extent, largest, real.format, pq_wanted, depth, setup.front.guides.has_hudless(), dynamic}, last_tick)) {
		case MadeAside<Works>::Is::There: return true;
		case MadeAside<Works>::Is::New: break;
		case MadeAside<Works>::Is::Coming:
		case MadeAside<Works>::Is::Failed: return false;
	}
	setup.front.running(); // (after an earlier failure)
	reset = true;
	return true;
}

// Everything there for this frame and its guides, and those usable.
bool Generator::Impl::Ready(const Target& real, const Guides& f, bool dynamic) {
	const vk::Extent2D largest {std::max(f.capacity_w, f.depth.width), std::max(f.capacity_h, f.depth.height)};
	if (!GuidesUsable(f)) {
		unusable_guides.Another(setup.front.unusable);
		return false;
	}
	unusable_guides.Over();
	if (!imported.Ready() || !HasWorks(real, largest, dynamic)) return false;
	return true;
}

// In the log once for each format and size: such frames are shown without generated ones.
void Generator::Impl::TellNotTaken(const Target& real) {
	setup.front.unusable(Unfit::Format);
	if (real.format == told_format && real.extent == told_size) return;
	told_format = real.format;
	told_size   = real.extent;
	Report("frames not taken: format %s, %ux%u\n", vk::to_string(real.format).c_str(), real.extent.width, real.extent.height);
}

// What moves in the HUD, for the pictures between the frame before, if this one follows it, and this. `real`: TRANSFER_SRC_OPTIMAL.
void Generator::Impl::LookAtHud(vk::CommandBuffer command, const Target& real, const Guides& f, bool follows) {
	if (hud.Wanted() && !setup.front.guides.has_hudless()) hud.Cannot("nothing to do: this title's profile names no picture without HUD");
	if (hud.Wanted() && real.format == vk::Format::eB8G8R8A8Unorm) hud.Cannot("nothing to do: frames in this picture format come without a picture without HUD");
	const OwnedImage* without_hud = works.Now()->inputs.WithoutHud();
	if (!hud.Wanted() || without_hud == nullptr) return hud.Skip();
	const Encoding    colors = Colors();
	const Hud::Limits limits {.weigh = colors.pq ? Hud::Limits::Weigh::Fsr3Pq : colors.linear ? Hud::Limits::Weigh::Fsr3Linear : Hud::Limits::Weigh::Fsr3Srgb,
	                          .lo    = 0.0015f, // (ffx_frameinterpolation_inpainting.h)
	                          .peak  = MaxLuminance(colors)};
	Barrier(command, imported.Buffer(), kAnyWrite, kShaderRead);
	Barrier(command, real.image, vk::ImageLayout::eTransferSrcOptimal, vk::ImageLayout::eShaderReadOnlyOptimal, kCopyRead, kShaderRead);
	hud.Look(command,
	         {.size        = SizeOf(real.extent),
	          .format      = real.format,
	          .real        = {real.image, vk::ImageLayout::eShaderReadOnlyOptimal},
	          .without_hud = {without_hud->Get(), vk::ImageLayout::eShaderReadOnlyOptimal},
	          .guides      = imported.Buffer(),
	          .motion      = {f.motion.offset, f.motion.pitch, SizeOf(f.motion), {f.mv_scale[0], f.mv_scale[1]}},
	          .limits      = limits},
	         follows);
	Barrier(command, real.image, vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eTransferSrcOptimal, kShaderRead, kCopyRead);
}

// Whether PutHud puts it on this picture. FSR 3 then gets the frame without HUD alone and makes the same picture, but for its own last part, which would put the
// HUD on unmoved.
bool Generator::Impl::HudIsPut(const Target& real, const Target& output, FidelityFx::Frame* frame) {
	const OwnedImage* without_hud = works.Now()->inputs.WithoutHud();
	if (without_hud == nullptr || !hud.Takes({real.image, vk::ImageLayout::eShaderReadOnlyOptimal}, {without_hud->Get(), vk::ImageLayout::eShaderReadOnlyOptimal}, output.image)) return false;
	frame->real        = frame->without_hud;
	frame->without_hud = {};
	return true;
}
void Generator::Impl::PutHud(vk::CommandBuffer command, const Target& output, float phase) {
	Barrier(command, output.image, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral, kShaderWrite, kShaderReadWrite);
	hud.Put(command, phase);
}

bool Generator::Impl::Begin(vk::CommandBuffer command, const Target& real) {
	if (!Taken(real)) {
		TellNotTaken(real);
		hud.Skip();
		return false;
	}
	Guides f {};
	if (!setup.front.guides.take(last_boundary, &f, real.guides)) {
		reset = true; // a flip without this frame's guides: the history no longer follows the frames
		hud.Skip();
		return false;
	}
	if (f.seq != last_boundary + 1 || f.reset) reset = true;
	last_boundary = f.seq;
	guides        = f;
	if (!Ready(real, f, false)) {
		setup.front.guides.release(f.set);
		reset = true;
		hud.Skip();
		return false;
	}
	held.Recorded(f.set);
	auto& inputs = works.Now()->inputs;
	auto& check  = works.Now()->check;
	inputs.Copy(command, imported.Buffer(), real, f, !setup.settings.flow_from_frame, scaler);
	check.Record(command, inputs.Source(real), f, inputs.Motion(), inputs.FlowCopy(), scaler);
	inputs.ReleaseWithoutHud(command, kShaderRead);
	LookAtHud(command, real, f, !reset);
	return true;
}

bool Generator::Impl::Record(vk::CommandBuffer command, const Target& real, const Target& output) {
	if (works.Now() == nullptr) return false;
	auto& ffx = works.Now()->ffx;
	const auto& inputs = works.Now()->inputs;
	FidelityFx::Frame frame;
	frame.real = ReadResource(real, L"KytyFgColor");
	if (inputs.WithoutHud() != nullptr) frame.without_hud = ReadResource(*inputs.WithoutHud(), L"KytyFgHudless", true);
	frame.output = WriteResource(output, L"KytyFgOutput");
	frame.id     = frame_id;
	frame.reset  = reset;
	const FfxResource flow_color = !setup.settings.flow_from_frame  ? ReadResource(inputs.FlowCopy(), L"KytyFgFlowColor", true)
	                               : inputs.WithoutHud() != nullptr ? frame.without_hud
	                                                                : frame.real;
	const bool put_hud = HudIsPut(real, output, &frame);
	if (!ffx.Prepare(command, guides, ReadResource(inputs.Depth(), L"KytyFgDepth", true), ReadResource(inputs.Motion(), L"KytyFgMotion", true), frame_id) ||
	    !ffx.Flow(command, flow_color, Colors(), reset) || !ffx.Interpolate(command, guides, frame, Colors())) {
		return false;
	}
	if (put_hud) PutHud(command, output, 0.5f);
	TellFrame();
	frame_id++;
	const bool shown = !reset;
	if (shown) health.MadeFrame();
	reset = false;
	return shown;
}

// The first four of the process, then one every 1800.
void Generator::Impl::TellFrame() const {
	if ((*setup.frames_told)++ >= 4 && frame_id % 1800 != 0) return;
	const auto& f = guides;
	Report("frame %llu (boundary %llu): render %ux%u, guides %ux%u (1/%u), near %.6g far %.6g fov %.6g, %.3g ms, mv scale %.6g,%.6g%s\n",
	       static_cast<unsigned long long>(frame_id), static_cast<unsigned long long>(f.seq), f.render_w, f.render_h, f.depth.width, f.depth.height,
	       f.factor, f.near_plane, f.far_plane, f.fov_y, f.frame_ms, f.mv_scale[0], f.mv_scale[1], reset ? " (history reset)" : "");
}

bool Generator::Impl::Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const Guides& f, bool pair_reset) {
	if (!Taken(real)) TellNotTaken(real);
	if (!Taken(real) || !Ready(real, f, true)) {
		setup.front.guides.release(f.set);
		prime = true;
		hud.Skip();
		return false;
	}
	held.Recorded(f.set);
	guides       = f;
	auto& ffx    = works.Now()->ffx;
	auto& inputs = works.Now()->inputs;
	auto& check  = works.Now()->check;
	inputs.NextFrame();
	inputs.Copy(command, imported.Buffer(), real, f, true, scaler);
	check.Record(command, inputs.Source(real), f, inputs.Motion(), inputs.FlowCopy(), scaler);
	inputs.ReleaseWithoutHud(command, kAnyRead);
	const bool follows = prev != nullptr && !pair_reset && !reset;
	LookAtHud(command, real, f, follows);
	if (follows) {
		const OwnedImage* without_hud = inputs.PreviousWithoutHud();
		if (!ffx.StorePrevious(command, without_hud != nullptr ? ReadResource(*without_hud, L"KytyFgPreviousHudless", false)
		                                                       : ReadResource(*prev, L"KytyFgPrevious"))) {
			return false;
		}
	}
	frame_id++;
	if (!ffx.Prepare(command, f, ReadResource(inputs.Depth(), L"KytyFgDepth", false), ReadResource(inputs.Motion(), L"KytyFgMotion", false), frame_id) ||
	    !ffx.Flow(command, ReadResource(inputs.FlowCopy(), L"KytyFgFlowColor", false), Colors(), !follows)) {
		return false;
	}
	if (!follows) prime = true;
	reset = false;
	return true;
}

bool Generator::Impl::Generate(vk::CommandBuffer command, const Target& real, const Target& output, float phase) {
	if (works.Now() == nullptr) return false;
	auto& ffx = works.Now()->ffx;
	const auto& inputs = works.Now()->inputs;
	FidelityFx::Frame frame;
	frame.real = ReadResource(real, L"KytyFgColor");
	if (inputs.WithoutHud() != nullptr) frame.without_hud = ReadResource(*inputs.WithoutHud(), L"KytyFgHudless", false);
	frame.output        = WriteResource(output, L"KytyFgOutput");
	frame.id            = frame_id;
	frame.reset         = prime;
	frame.phase         = std::clamp(phase, 0.01f, 0.99f);
	frame.keep_previous = true;
	const bool put_hud  = HudIsPut(real, output, &frame);
	if (!ffx.Interpolate(command, guides, frame, Colors())) return false;
	if (put_hud) PutHud(command, output, frame.phase);
	const bool shown = !prime;
	if (shown) health.MadeFrame();
	prime = false;
	return shown;
}

// ---- What the presenter calls: the above, at the working size for the frames that are scaled, and nothing after a failure.

Generator::Generator(GraphicContext& graphics, const Setup& setup): m_impl(std::make_unique<Impl>(graphics, setup)) {}
Generator::~Generator() = default;

void Generator::SetHdr(bool pq) {
	m_impl->pq_wanted = pq;
}

void Generator::SetHudMoves(Hud::Wish wish) {
	m_impl->hud.Want(m_impl->health.Failed() ? Hud::Wish::Off : wish);
}

bool Generator::Begin(vk::CommandBuffer command, const Target& real) {
	auto& i = *m_impl;
	if (i.health.Failed()) return false;
	if (!i.working.Takes(real)) return i.Begin(command, real);
	Target small {};
	return i.working.ShrinkCurrent(command, real, &small) && i.Begin(command, small);
}

bool Generator::Record(vk::CommandBuffer command, const Target& real, const Target& output) {
	auto& i = *m_impl;
	if (i.health.Failed()) return false;
	if (!i.working.Takes(real)) return i.Record(command, real, output);
	Target small {}, generated {};
	if (!i.working.Open(command, real, output, &small, &generated) || !i.Record(command, small, generated)) return false;
	i.working.Close(command, output);
	return !i.health.Failed(); // (else nothing was scaled into it)
}

bool Generator::TakeGuides(Guides* out, uint64_t boundary) {
	auto&  i = *m_impl;
	Guides f {};
	if (i.health.Failed() || !i.setup.front.guides.take(i.last_boundary, &f, boundary)) return false;
	i.last_boundary = f.seq;
	*out            = f;
	return true;
}

bool Generator::Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const Guides& guides, bool reset) {
	auto&      i      = *m_impl;
	const auto refuse = [&] {
		i.setup.front.guides.release(guides.set);
		return false;
	};
	if (i.health.Failed()) return refuse();
	if (!i.working.Takes(real)) return i.Advance(command, prev, real, guides, reset);
	Target small {}, small_prev {};
	if (!i.working.ShrinkCurrent(command, real, &small) || (prev != nullptr && !i.working.ShrinkPrevious(command, *prev, &small_prev))) return refuse();
	return i.Advance(command, prev != nullptr ? &small_prev : nullptr, small, guides, reset);
}

bool Generator::Generate(vk::CommandBuffer command, const Target& real, const Target& output, float phase) {
	auto& i = *m_impl;
	if (i.health.Failed()) return false;
	if (!i.working.Takes(real)) return i.Generate(command, real, output, phase);
	Target small {}, generated {};
	if (!i.working.Open(command, real, output, &small, &generated) || !i.Generate(command, small, generated, phase)) return false;
	i.working.Close(command, output);
	return !i.health.Failed(); // (else nothing was scaled into it)
}

void Generator::Submitted(uint64_t tick) {
	auto& i = *m_impl;
	i.held.Submitted(tick);
	i.hud.Submitted(tick);
	i.scaler.Submitted(tick);
	i.last_tick = tick;
	// After a failure nothing is generated any more, and the presenter keeps the generator until the stage has given up on it (2 s). What it
	// held goes now: not earlier, for the submission may use it.
	if (i.health.Failed() && !std::exchange(i.freed, true)) i.FreeAll();
}
void Generator::Retire(const std::function<bool(uint64_t)>& done) {
	m_impl->held.Retire(done);
}
void Generator::Reset() {
	m_impl->reset = true;
}

bool Generator::DumpRecord(vk::CommandBuffer command, const Target& real, const Target& output) {
	auto& i = *m_impl;
	if (i.health.Failed() || i.works.Now() == nullptr || !FormatTaken(real.format)) return false;
	const auto& inputs = i.works.Now()->inputs;
	return i.dump.Record(command, {real, output, inputs.Depth(), inputs.Motion(), inputs.WithoutHudOfSize(real.extent)}, i.guides, i.frame_id);
}
void Generator::DumpWrite() {
	m_impl->dump.Write();
}

} // namespace Picture::FrameGen::Fsr3
