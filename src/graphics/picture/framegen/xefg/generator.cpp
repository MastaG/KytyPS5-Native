#include "graphics/picture/framegen/xefg/generator.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/framegen/hud/step.h"
#include "graphics/picture/framegen/mako/guides.h"
#include "graphics/picture/framegen/mako/history.h"
#include "graphics/picture/framegen/mako/historyImages.h"
#include "graphics/picture/framegen/xefg/engine.h"
#include "graphics/picture/framegen/xefg/planeImage.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace Picture::FrameGen::Xefg {
namespace {

using Libs::Graphics::CommandScheduler;
using Libs::Graphics::GraphicContext;
using Libs::Graphics::SubmitInfo;
using Mako::FrameRef;
using Mako::Pass;
using Mako::PassBarrier;
using Mako::Passes;

constexpr auto kHdr10 = vk::Format::eA2B10G10R10UnormPack32;

struct Extent {
	int32_t w, h;
};

bool Usable(const GuideFrame& f) {
	const bool planes  = f.depth.width >= 8 && f.depth.height >= 8 && f.depth.width == f.motion.width && f.depth.height == f.motion.height;
	const bool numbers = std::isfinite(f.jitter[0]) && std::isfinite(f.jitter[1]) && std::isfinite(f.mv_scale[0]) && std::isfinite(f.mv_scale[1]);
	return planes && numbers && std::isfinite(f.fov_y) && f.fov_y > 0.0f && std::isfinite(f.near_plane) && f.near_plane > 0.0f;
}

FrameNumbers NumbersOf(const GuideFrame& f) {
	return {{f.jitter[0], f.jitter[1]}, {f.mv_scale[0], f.mv_scale[1]}, f.fov_y, f.near_plane, f.far_plane};
}

class Xefg final: public Mako::Generator {
public:
	Xefg(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& source, TellUnusable unusable, Settings settings);
	~Xefg() override { FreeAll(); }

	[[nodiscard]] bool Failed() const override {
		return failed_ || shared_->state.load(std::memory_order_acquire) == Making::Failed || (engine_ && engine_->state.load(std::memory_order_acquire) == Making::Failed);
	}
	[[nodiscard]] bool Ready() const override { return !Failed() && shared_->state.load(std::memory_order_acquire) == Making::Made; }
	void               Reset() override { history_.Forget(); }
	[[nodiscard]] vk::Extent2D PictureSize(vk::Extent2D real) override {
		asked_ = ShownSize({real.width, real.height}, {graphics_.screen_width, graphics_.screen_height});
		return {asked_.w, asked_.h};
	}
	[[nodiscard]] bool RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) override;
	[[nodiscard]] bool Schedule() override;
	void               RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) override;
	void               Submitted(uint64_t tick) override;
	void               SetHudMoves(Hud::Wish wish) override;
	[[nodiscard]] bool NeedsGraphicsQueue() const override { return !settings_.own_queue; }

	[[nodiscard]] bool CanDynamic() const override { return false; }
	[[nodiscard]] bool TakeGuides(GuideFrame* /*out*/, uint64_t /*boundary*/) override { return false; }
	[[nodiscard]] bool RecordInputDynamic(vk::CommandBuffer /*command*/, const FrameRef& /*real*/, const GuideFrame* guides) override {
		if (guides != nullptr) guides_.Drop(*guides);
		return false;
	}
	void RecordOutputAt(vk::CommandBuffer /*command*/, const FrameRef& /*output*/, float /*t*/) override {}

private:
	bool Fail(const std::string& why);
	void FreeAll();
	void WaitForGpu() {
		if (last_tick_ != 0) scheduler_.Wait(last_tick_);
	}
	bool Takes(const FrameRef& real);
	bool EnsureFrames(const FrameRef& real);
	bool EnsurePlanes(Size guides);
	void EnsureEngine(const ModelShape& shape, const FrameNumbers& numbers);
	void Shrink(vk::CommandBuffer command, const Passes::Sets& sets, vk::ImageView from, vk::ImageLayout layout, uint32_t into);
	void TakeReal(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& real, uint32_t into);
	bool TakePlanes(vk::CommandBuffer command, const GuideFrame& f);
	bool TakeHudless(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& real, const GuideFrame& f);
	void KeepMarked(vk::CommandBuffer command, const vk::Rect2D& marked);
	void LookAtHud(vk::CommandBuffer command, const GuideFrame& f);
	void PutHudBack(vk::CommandBuffer command, const FrameRef& output);

	bool           HudlessSource() const { return settings_.hud.on && guides_.TitleHasHudless(); }
	bool           Hdr() const { return format_ == kHdr10; }
	Extent         Shown() const { return {static_cast<int32_t>(shown_.w), static_cast<int32_t>(shown_.h)}; }
	Passes::Groups Groups() const { return Passes::Tiles8(shown_.w, shown_.h); }

	GraphicContext&               graphics_;
	CommandScheduler&             scheduler_;
	Errands&                      errands_;
	const GuideSource             source_;
	const TellUnusable            unusable_;
	const Settings                settings_;
	bool                          failed_ = false, freed_ = false;
	const std::shared_ptr<Shared> shared_;
	Passes&                       passes_;
	std::shared_ptr<Engine>       engine_;
	Mako::Guides                  guides_;
	Hud::Step                     hud_;
	Mako::History                 history_;
	Mako::HistoryImages           images_;
	PlaneImage                    full_;
	std::array<PlaneImage, 2>     depth_, motion_;
	std::array<FrameNumbers, 2>   numbers_ {};
	Size                          frame_ {}, shown_ {}, asked_ {};
	vk::Format                    format_ = vk::Format::eUndefined, told_format_ = vk::Format::eUndefined;
	UnusableGuides                unusable_guides_;
	std::vector<Work>             work_;
	uint64_t                      last_tick_ = 0, engine_tick_ = 0, generated_ = 0, cuts_ = 0;
	bool                          recorded_ = false;
};

Xefg::Xefg(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& source, TellUnusable unusable, Settings settings)
    : graphics_(graphics), scheduler_(scheduler), errands_(errands), source_(source), unusable_(unusable), settings_(std::move(settings)),
      shared_(std::make_shared<Shared>(graphics, scheduler)), passes_(shared_->passes), guides_(graphics, scheduler, source),
      hud_(graphics, errands, [&scheduler](uint64_t tick) { return scheduler.IsFree(tick); }), images_(graphics, settings_.own_queue) {
	errands.Add([shared = shared_, folder = settings_.folder] {
		if (shared.use_count() > 1) shared->Make(folder);
		return true;
	});
}

bool Xefg::Fail(const std::string& why) {
	if (!failed_) std::fprintf(stderr, "[XeFG] %s; frame generation stays off\n", why.c_str());
	failed_ = true;
	return false;
}

void Xefg::FreeAll() {
	if (std::exchange(freed_, true)) return;
	WaitForGpu();
	guides_.GiveBackAll();
	engine_.reset();
	images_.Destroy();
	full_.Destroy(graphics_);
	for (auto* planes: {&depth_, &motion_}) {
		for (auto& p: *planes) p.Destroy(graphics_);
	}
	hud_.Free();
	guides_.DestroyBuffer();
}

void Xefg::Submitted(uint64_t tick) {
	last_tick_ = std::max(last_tick_, tick);
	passes_.Submitted(tick);
	guides_.Submitted(tick);
	hud_.Submitted(tick);
	if (std::exchange(recorded_, false)) {
		engine_->graph.Submitted(tick);
		engine_tick_ = tick;
	}
	if (Failed()) FreeAll();
}

void Xefg::SetHudMoves(Hud::Wish wish) {
	hud_.Want(Failed() ? Hud::Wish::Off : wish);
	if (hud_.Wanted() && !HudlessSource()) hud_.Cannot("nothing to do: there is no picture without HUD");
}

bool Xefg::Takes(const FrameRef& real) {
	if (real.format == vk::Format::eR8G8B8A8Unorm || real.format == kHdr10) return true;
	if (std::exchange(told_format_, real.format) != real.format) {
		std::fprintf(stderr, "[XeFG] frames in Vulkan format %d are shown alone\n", static_cast<int>(real.format));
	}
	Reset();
	unusable_(Unfit::Format);
	return false;
}

bool Xefg::EnsureFrames(const FrameRef& real) {
	const Size frame {real.extent.width, real.extent.height};
	const Size shown = asked_;
	if (images_.Has(0) && frame == frame_ && shown == shown_ && real.format == format_) return true;
	WaitForGpu();
	images_.Destroy();
	full_.Destroy(graphics_);
	frame_  = frame;
	shown_  = shown;
	format_ = real.format;
	history_.Restart();
	if (const char* what = images_.Create({shown.w, shown.h}, format_, HudlessSource())) return Fail(what);
	if (HudlessSource() && shown != frame && !full_.Create(graphics_, format_, frame, vk::ImageUsageFlagBits::eStorage, settings_.own_queue)) return Fail("image without HUD");
	std::fprintf(stderr, "[XeFG] the game's frames are %ux%u, generated at %ux%u as the screen shows them\n", frame.w, frame.h, shown.w, shown.h);
	return true;
}

bool Xefg::EnsurePlanes(Size guides) {
	if (depth_[0].Is(guides)) return true;
	WaitForGpu();
	history_.Forget();
	bool ok = true;
	for (int i = 0; i < 2; i++) {
		depth_[i].Destroy(graphics_);
		motion_[i].Destroy(graphics_);
		ok = ok && depth_[i].Create(graphics_, vk::Format::eR32Sfloat, guides, vk::ImageUsageFlagBits::eTransferDst, settings_.own_queue) &&
		     motion_[i].Create(graphics_, vk::Format::eR16G16Sfloat, guides, vk::ImageUsageFlagBits::eTransferDst, settings_.own_queue);
	}
	return ok || Fail("images for depth and motion");
}

void Xefg::EnsureEngine(const ModelShape& shape, const FrameNumbers& numbers) {
	if (engine_ && engine_->shape == shape) return;
	auto old = std::exchange(engine_, std::make_shared<Engine>(graphics_, scheduler_, shape, settings_.own_queue));
	errands_.Add([old = std::move(old), tick = engine_tick_, scheduler = &scheduler_, made = engine_, shared = shared_, numbers]() mutable {
		if (old && tick != 0 && !scheduler->IsFree(tick)) return false;
		old.reset();
		if (made.use_count() > 1) made->Make(shared->library, numbers);
		return true;
	});
}

void Xefg::Shrink(vk::CommandBuffer command, const Passes::Sets& sets, vk::ImageView from, vk::ImageLayout layout, uint32_t into) {
	passes_.Record(command, sets, Pass::Scale, {passes_.Filtered(from, layout), Passes::Storage(images_.View(into))}, Shown(), Groups());
}

void Xefg::TakeReal(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& real, uint32_t into) {
	if (shown_ != frame_) return Shrink(command, sets, real.view, vk::ImageLayout::eShaderReadOnlyOptimal, into);
	const struct {
		Extent  size;
		int32_t mode;
	} constants {Shown(), 0};
	passes_.Record(command, sets, Pass::Copy, {passes_.Sampled(real.view, vk::ImageLayout::eShaderReadOnlyOptimal), Passes::Storage(images_.View(into))}, constants, Groups());
}

bool Xefg::TakePlanes(vk::CommandBuffer command, const GuideFrame& f) {
	if (!Usable(f)) {
		unusable_guides_.Another(unusable_);
		return false;
	}
	unusable_guides_.Over();
	std::string why;
	if (!guides_.Refresh(last_tick_, &why)) return why.empty() ? false : Fail(why);
	const Size guides {f.motion.width, f.motion.height};
	if (!EnsurePlanes(guides)) return false;
	const uint32_t i = history_.Older();
	depth_[i].Prepare(command);
	motion_[i].Prepare(command);
	vk::MemoryBarrier written {};
	written.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
	written.dstAccessMask = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eTransferWrite;
	command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer, {}, written, {}, {});
	const auto copy = [&](const GuidePlane& plane, const PlaneImage& to) {
		vk::BufferImageCopy whole {};
		whole.bufferOffset     = plane.offset;
		whole.bufferRowLength  = plane.pitch;
		whole.imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		whole.imageExtent      = vk::Extent3D {plane.width, plane.height, 1};
		command.copyBufferToImage(guides_.Buffer(), to.Image(), vk::ImageLayout::eGeneral, whole);
	};
	copy(f.depth, depth_[i]);
	copy(f.motion, motion_[i]);
	numbers_[i]          = NumbersOf(f);
	const uint32_t depth = source_.depth_flags();
	EnsureEngine({.frame          = shown_,
	              .guides         = guides,
	              .hdr            = Hdr(),
	              .depth_inverted = (depth & 1u) != 0,
	              .depth_infinite = (depth & 2u) != 0,
	              .vendor         = graphics_.physical_device_properties.vendorID,
	              .device         = graphics_.physical_device_properties.deviceID},
	             numbers_[i]);
	return true;
}

bool Xefg::TakeHudless(vk::CommandBuffer command, const Passes::Sets& sets, const FrameRef& real, const GuideFrame& f) {
	if (!images_.Has(2) || !f.hudless_ok || f.hudless.width == 0 || f.hudless.width > frame_.w || f.hudless.height > frame_.h) return false;
	const uint32_t into  = history_.Older();
	const bool     small = shown_ != frame_;
	TakeReal(command, sets, real, 2);
	PassBarrier(command);
	const struct {
		Extent   size, hudless;
		uint32_t offset, pitch, packed10;
	} constants {{static_cast<int32_t>(frame_.w), static_cast<int32_t>(frame_.h)}, {static_cast<int32_t>(f.hudless.width), static_cast<int32_t>(f.hudless.height)},
	             static_cast<uint32_t>(f.hudless.offset / 4), f.hudless.pitch, Hdr() ? 1u : 0u};
	if (small) full_.Prepare(command);
	passes_.Record(command, sets, Pass::Hudless,
	               {Passes::Whole(guides_.Buffer()), Passes::Storage(small ? full_.View() : images_.View(into)), passes_.Sampled(real.view, vk::ImageLayout::eShaderReadOnlyOptimal)},
	               constants, Passes::Tiles8(frame_.w, frame_.h));
	PassBarrier(command);
	if (small) {
		Shrink(command, passes_.Next(), full_.View(), vk::ImageLayout::eGeneral, into);
		PassBarrier(command);
	}
	KeepMarked(command, real.marked);
	return true;
}

void Xefg::KeepMarked(vk::CommandBuffer command, const vk::Rect2D& marked) {
	if (marked.extent.width == 0 || marked.extent.height == 0) return;
	const auto span = [](int32_t at, uint32_t length, uint32_t whole, uint32_t shown) {
		const uint64_t from = static_cast<uint64_t>(std::max(at, 0)), to = std::min<uint64_t>(from + length, whole);
		return std::pair {static_cast<int32_t>(from * shown / whole), static_cast<int32_t>((to * shown + whole - 1) / whole)};
	};
	const auto [x0, x1] = span(marked.offset.x, marked.extent.width, frame_.w, shown_.w);
	const auto [y0, y1] = span(marked.offset.y, marked.extent.height, frame_.h, shown_.h);
	if (x1 <= x0 || y1 <= y0) return;
	vk::ImageCopy part {};
	part.srcSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	part.dstSubresource = part.srcSubresource;
	part.srcOffset      = vk::Offset3D {x0, y0, 0};
	part.dstOffset      = part.srcOffset;
	part.extent         = vk::Extent3D {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0), 1};
	command.copyImage(images_.Image(2), vk::ImageLayout::eGeneral, images_.Image(history_.Older()), vk::ImageLayout::eGeneral, part);
	PassBarrier(command);
}

void Xefg::LookAtHud(vk::CommandBuffer command, const GuideFrame& f) {
	if (!hud_.Wanted()) return hud_.Skip();
	const Hud::Limits limits {.weigh = Hud::Limits::Weigh::Mako, .lo = settings_.hud.PasteLo(Hdr()), .hi = settings_.hud.PasteHi(Hdr())};
	const Hud::Motion motion {f.motion.offset, f.motion.pitch, {f.motion.width, f.motion.height}, {f.mv_scale[0], f.mv_scale[1]}};
	hud_.Look(command,
	          {.size        = shown_,
	           .format      = format_,
	           .real        = {images_.Image(2), vk::ImageLayout::eGeneral},
	           .without_hud = {images_.Image(history_.Older()), vk::ImageLayout::eGeneral},
	           .guides      = guides_.Buffer(),
	           .motion      = motion,
	           .limits      = limits},
	          history_.HasFrame());
}

bool Xefg::RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* /*submit*/) {
	guides_.NextFrame(last_tick_);
	if (!Ready() || !Takes(real) || !EnsureFrames(real)) {
		hud_.Skip();
		return false;
	}
	guides_.GiveBackDone();
	images_.Prepare(command);
	PassBarrier(command);
	const auto&          sets = passes_.Next();
	Mako::History::Frame frame;
	frame.image2 = images_.Has(2);
	GuideFrame f {};
	if (guides_.Take(real.guides, &f)) {
		frame.motion = TakePlanes(command, f);
		if (frame.motion) frame.without_hud = TakeHudless(command, sets, real, f);
		guides_.Read(f, false);
	}
	if (failed_) return false;
	if (!frame.without_hud) TakeReal(command, sets, real, history_.Older());
	PassBarrier(command);
	if (f.reset) history_.Forget();
	if (frame.without_hud) {
		LookAtHud(command, f);
	} else {
		hud_.Skip();
	}
	history_.Add(frame);
	if (!frame.motion) history_.Forget();
	return true;
}

bool Xefg::Schedule() {
	work_.clear();
	if (Failed() || !history_.Interpolates() || !engine_ || engine_->state.load(std::memory_order_acquire) != Making::Made) return false;
	Recorded    now;
	std::string why;
	if (!engine_->model->Run(numbers_[history_.Older()], numbers_[history_.Newer()], &now, &why)) return Fail(why);
	if (now.work.empty()) {
		cuts_++;
		return false;
	}
	work_ = std::move(now.work);
	if (++generated_ == 1 || generated_ % 3600 == 0) {
		std::fprintf(stderr, "[XeFG] %llu frames generated at %ux%u, %llu left out at a cut\n", static_cast<unsigned long long>(generated_), shown_.w, shown_.h,
		             static_cast<unsigned long long>(cuts_));
	}
	return true;
}

void Xefg::RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* /*submit*/) {
	const uint32_t old = history_.Older(), now = history_.Newer();
	Graph::Views   views {};
	const auto     set = [&](External which, vk::ImageView view) { views[static_cast<size_t>(which)] = view; };
	set(External::OldColor, images_.View(old));
	set(External::OldDepth, depth_[old].View());
	set(External::OldMotion, motion_[old].View());
	set(External::NewColor, images_.View(now));
	set(External::NewDepth, depth_[now].View());
	set(External::NewMotion, motion_[now].View());
	set(External::Output, output.view);
	std::string why;
	recorded_ = true;
	if (!engine_->graph.Record(command, views, work_, &why)) {
		(void)Fail(why);
		return;
	}
	if (history_.PutHudBack()) PutHudBack(command, output);
}

void Xefg::PutHudBack(vk::CommandBuffer command, const FrameRef& output) {
	const uint32_t   without = history_.HudlessOf2();
	const Hud::Image real {images_.Image(2), vk::ImageLayout::eGeneral}, without_hud {images_.Image(without), vk::ImageLayout::eGeneral};
	if (hud_.Takes(real, without_hud, output.image)) return hud_.Put(command, 0.5f);
	const struct {
		Extent size;
		float  lo, hi;
	} constants {Shown(), settings_.hud.PasteLo(Hdr()), settings_.hud.PasteHi(Hdr())};
	passes_.Record(command, passes_.Next(), Pass::Paste, {Passes::Storage(output.view), passes_.Sampled(images_.View(2)), passes_.Sampled(images_.View(without))}, constants,
	               Groups(), Hdr());
}

} // namespace

std::unique_ptr<Mako::Generator> Make(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, TellUnusable unusable,
                                      Settings settings) {
	return std::make_unique<Xefg>(graphics, scheduler, errands, guides, unusable, std::move(settings));
}

} // namespace Picture::FrameGen::Xefg
