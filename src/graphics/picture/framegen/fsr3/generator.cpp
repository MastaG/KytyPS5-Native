#include "graphics/picture/framegen/fsr3/generator.h"

#include "graphics/picture/framegen/fsr3/fidelityFx.h"
#include "graphics/picture/framegen/fsr3/frameDump.h"
#include "graphics/picture/framegen/fsr3/frameInputs.h"
#include "graphics/picture/framegen/fsr3/generatorRules.h"
#include "graphics/picture/framegen/fsr3/heldGuides.h"
#include "graphics/picture/framegen/fsr3/importedGuides.h"
#include "graphics/picture/framegen/fsr3/motionCheck.h"
#include "graphics/picture/framegen/fsr3/workingSize.h"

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

constexpr int kManyFrames = 120; // some seconds: guides that cannot be used are usual at a loading screen

} // namespace

struct Generator::Impl {
	Impl(GraphicContext& graphics, const Setup& how)
	    : g(graphics), setup(how), health(how.front.off), ffx(graphics, health, Fallbacks(how.settings)), inputs(graphics, setup.settings),
	      check(graphics, how.settings.check_from_flow_copy), working(graphics, how.settings.working_height, health), imported(graphics, setup.front, health),
	      held(how.front.release), dump(graphics, how.settings.dump, how.started) {}
	~Impl();

	// Frames of the size the generator works at.
	bool Begin(vk::CommandBuffer command, const Target& real);
	bool Record(vk::CommandBuffer command, const Target& real, const Target& output);
	bool Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const Guides& f, bool pair_reset);
	bool Generate(vk::CommandBuffer command, const Target& real, const Target& output, float phase);

	bool Ready(const Target& real, const Guides& f, bool flow_copy);
	bool MakeResources(const Target& real, vk::Extent2D largest);
	void FreeResources();
	void FreeAll(); // waits for the GPU
	void TellNotTaken(const Target& real);
	void TellUnusable(int worth_telling, const char* why);
	void TellFrame() const;

	Encoding Colors() const { return {pq, linear}; }

	GraphicContext& g;
	const Setup     setup;
	Health          health;
	FidelityFx      ffx;
	FrameInputs     inputs;
	MotionCheck     check;
	WorkingSize     working;
	ImportedGuides  imported;
	HeldGuides      held;
	FrameDump       dump;

	// What the resources are made for.
	vk::Extent2D size {}, largest_guides {};
	uint32_t     depth_flags = 0;
	vk::Format   format    = vk::Format::eUndefined;
	bool         pq        = false;
	bool         pq_wanted = false; // SetHdr: for the next frame
	bool         linear    = false; // of the last frame; no resource depends on it

	DepthConvention depth_convention;

	Guides   guides {};            // of the last frame
	uint64_t last_boundary = 0;    // of the last guides taken
	uint64_t frame_id      = 0;    // FidelityFX's number: the next frame's in fixed 2x, the last pair's in the dynamic mode
	bool     reset         = true; // the next frame (dynamic: the next pair) does not follow the last one
	bool     prime         = true; // dynamic: nothing to generate from yet, the next Generate only fills the history

	Interruption              interruption;
	bool                      freed = false; // after a failure
	std::optional<vk::Format> told_format; // the last frame TellNotTaken spoke of
	vk::Extent2D              told_size {};
};

Generator::Impl::~Impl() {
	FreeAll();
}

void Generator::Impl::FreeAll() {
	if (ffx.Made() || inputs.Made() || imported.Buffer() || working.Made()) WaitIdle(g);
	FreeResources();
	working.Free();
	imported.Free();
	held.ReleaseAll();
	dump.Free();
}

void Generator::Impl::FreeResources() {
	ffx.Free();
	check.Free();
	inputs.Free();
}

// The contexts and images for frames like `real`, sized once for the largest guides any frame can have. A change starts the history over.
bool Generator::Impl::MakeResources(const Target& real, vk::Extent2D largest) {
	if (linear != real.linear) {
		linear = real.linear;
		reset  = true;
		prime  = true;
	}
	const uint32_t depth = depth_convention.Settled(setup.front.depth_flags(), ffx.Made());
	if (ffx.Made() && size == real.extent && format == real.format && pq == pq_wanted && depth_flags == depth && largest.width <= largest_guides.width &&
	    largest.height <= largest_guides.height) {
		return true;
	}
	if (ffx.Made() || inputs.Made()) WaitIdle(g);
	FreeResources();
	if (!inputs.Make(real.format, real.extent, largest)) {
		health.Fail("image allocation failed");
		return false;
	}
	if (!ffx.Make({real.extent, largest, inputs.FlowExtent(), real.format, pq_wanted, depth})) return false;
	if (setup.front.has_hudless()) inputs.MakeWithoutHud(real.format, real.extent);
	if (setup.settings.motion_check && !check.Make(real.format, inputs.Motion(), inputs.Depth())) {
		Report("motion-vector check unavailable (its resources could not be created)\n");
		check.Free();
	}
	setup.front.running(); // (after a picture format it did not take, or an earlier failure)
	interruption.Running();
	size           = real.extent;
	format         = real.format;
	pq             = pq_wanted;
	depth_flags    = depth;
	largest_guides = largest;
	reset          = true;
	Report("FSR 3.1 frame interpolation %ux%u, depth and motion up to %ux%u, optical flow %ux%u, %s depth%s (FidelityFX SDK 1.1.4)\n", size.width,
	       size.height, largest.width, largest.height, inputs.FlowExtent().width, inputs.FlowExtent().height, (depth & 1u) != 0 ? "inverted" : "usual",
	       (depth & 2u) != 0 ? " to an infinite far plane" : "");
	return true;
}

// Everything there for this frame and its guides, and those usable.
bool Generator::Impl::Ready(const Target& real, const Guides& f, bool flow_copy) {
	const vk::Extent2D largest {std::max(f.capacity_w, f.depth.width), std::max(f.capacity_h, f.depth.height)};
	if (!GuidesUsable(f)) {
		TellUnusable(kManyFrames, "this game's depth and motion can't be used");
		return false;
	}
	if (!imported.Ready() || !MakeResources(real, largest)) return false;
	if (flow_copy && !inputs.MakeFlowCopy(real.format)) {
		health.Fail("image allocation failed");
		return false;
	}
	if (interruption.Usable() == Interruption::Tell::Running) setup.front.running();
	return true;
}

void Generator::Impl::TellUnusable(int worth_telling, const char* why) {
	if (interruption.Unusable(worth_telling) == Interruption::Tell::Off) setup.front.off(why);
}

// In the log once for each format and size: such frames are shown without generated ones.
void Generator::Impl::TellNotTaken(const Target& real) {
	TellUnusable(1, "it can't use this game's picture format");
	if (real.format == told_format && real.extent == told_size) return;
	told_format = real.format;
	told_size   = real.extent;
	Report("frames not taken: format %s, %ux%u\n", vk::to_string(real.format).c_str(), real.extent.width, real.extent.height);
}

bool Generator::Impl::Begin(vk::CommandBuffer command, const Target& real) {
	if (!Taken(real)) {
		TellNotTaken(real);
		return false;
	}
	Guides f {};
	if (!setup.front.take(last_boundary, &f, real.guides)) {
		reset = true; // a flip without this frame's guides: the history no longer follows the frames
		return false;
	}
	if (f.seq != last_boundary + 1 || f.reset) reset = true;
	last_boundary = f.seq;
	guides        = f;
	if (!Ready(real, f, false)) {
		setup.front.release(f.set);
		reset = true;
		return false;
	}
	held.Recorded(f.set);
	const bool flow_copy = !setup.settings.flow_from_frame;
	if (setup.settings.working_height != 0 && f.output_h > real.extent.height) {
		inputs.NextFrame();
		inputs.Copy(command, imported.Buffer(), real, f, flow_copy);
		inputs.ReleaseWithoutHud(command, kAnyRead);
		return true;
	}
	inputs.Copy(command, imported.Buffer(), real, f, flow_copy);
	check.Record(command, inputs.Source(real), f, inputs.Motion(), inputs.FlowCopy());
	inputs.ReleaseWithoutHud(command, kShaderRead);
	return true;
}

bool Generator::Impl::Record(vk::CommandBuffer command, const Target& real, const Target& output) {
	if (!ffx.Made()) return false;
	FidelityFx::Frame frame;
	frame.real = ReadResource(real, L"KytyFgColor");
	if (inputs.WithoutHud() != nullptr) frame.without_hud = ReadResource(*inputs.WithoutHud(), L"KytyFgHudless", true);
	frame.output = WriteResource(output, L"KytyFgOutput");
	frame.id     = frame_id;
	frame.reset  = reset;
	const FfxResource flow_color = !setup.settings.flow_from_frame  ? ReadResource(inputs.FlowCopy(), L"KytyFgFlowColor", true)
	                               : inputs.WithoutHud() != nullptr ? frame.without_hud
	                                                                : frame.real;
	if (!ffx.Prepare(command, guides, ReadResource(inputs.Depth(), L"KytyFgDepth", true), ReadResource(inputs.Motion(), L"KytyFgMotion", true), frame_id) ||
	    !ffx.Flow(command, flow_color, Colors(), reset) || !ffx.Interpolate(command, guides, frame, Colors())) {
		return false;
	}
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
		setup.front.release(f.set);
		prime = true;
		return false;
	}
	held.Recorded(f.set);
	guides = f;
	inputs.NextFrame();
	inputs.Copy(command, imported.Buffer(), real, f, true);
	inputs.ReleaseWithoutHud(command, kAnyRead);
	const bool follows = prev != nullptr && !pair_reset && !reset;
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
	if (!ffx.Made()) return false;
	FidelityFx::Frame frame;
	frame.real = ReadResource(real, L"KytyFgColor");
	if (inputs.WithoutHud() != nullptr) frame.without_hud = ReadResource(*inputs.WithoutHud(), L"KytyFgHudless", false);
	frame.output        = WriteResource(output, L"KytyFgOutput");
	frame.id            = frame_id;
	frame.reset         = prime;
	frame.phase         = std::clamp(phase, 0.01f, 0.99f);
	frame.keep_previous = true;
	if (!ffx.Interpolate(command, guides, frame, Colors())) return false;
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
	return true;
}

bool Generator::TakeGuides(Guides* out, uint64_t boundary) {
	auto&  i = *m_impl;
	Guides f {};
	if (i.health.Failed() || !i.setup.front.take(i.last_boundary, &f, boundary)) return false;
	i.last_boundary = f.seq;
	*out            = f;
	return true;
}

bool Generator::Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const Guides& guides, bool reset) {
	auto&      i      = *m_impl;
	const auto refuse = [&] {
		i.setup.front.release(guides.set);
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
	return true;
}

void Generator::Submitted(uint64_t tick) {
	auto& i = *m_impl;
	i.held.Submitted(tick);
	// After a failure nothing is generated any more, and the presenter keeps the generator until the player changes the setting. What it held
	// goes now: not earlier, for the submission may use it.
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
	if (i.health.Failed() || !i.ffx.Made() || !FormatTaken(real.format)) return false;
	return i.dump.Record(command, {real, output, i.inputs.Depth(), i.inputs.Motion(), i.inputs.WithoutHudOfSize(real.extent)}, i.guides, i.frame_id);
}
void Generator::DumpWrite() {
	m_impl->dump.Write();
}

} // namespace Picture::FrameGen::Fsr3
