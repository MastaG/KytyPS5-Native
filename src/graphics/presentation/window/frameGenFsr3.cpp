// FSR 3 frame generation (picture/framegen/fsr3) as the presenter drives it.
#include "graphics/presentation/window/frameGenDriver.h"

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/fsr3Settings.h"
#include "graphics/picture/framegen/fsr3/generator.h"
#include "graphics/presentation/window/frameGenGuides.h"
#include "graphics/presentation/window/presentGpuTimes.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>

namespace Libs::Graphics::FrameGen {
namespace {

namespace Fsr3 = Picture::FrameGen::Fsr3;

const std::chrono::steady_clock::time_point g_started = std::chrono::steady_clock::now(); // set as the emulator is loaded

// What outlives a generator: they come and go with the player's choice, the mode and the free memory.
struct Kept {
	const Fsr3::Settings settings    = Picture::Control::ReadFsr3Settings(); // KYTY_FRAMEGEN_*
	unsigned             frames_told = 0; // Setup::frames_told
	uint64_t             flips       = 0; // at 2x, for the log
};
Kept& TheKept() {
	static Kept kept;
	return kept;
}
// Whether the generator's commands go to the presenter's own queue: asked for, and there is one.
bool OnOwnQueue(const DriverParts& parts) {
	return TheKept().settings.own_queue && parts.scheduler.OwnQueue();
}
Fsr3::Setup NewSetup(const DriverParts& parts) {
	const Fsr3::Front front {.guides = kGuides, .running = NativeUpscaler::FgWorks, .off = NativeUpscaler::FgBroke, .unusable = NativeUpscaler::FgUnusable};
	auto settings      = TheKept().settings;
	settings.own_queue = OnOwnQueue(parts);
	return {settings, front, g_started, &TheKept().frames_told, &parts.errands, [&scheduler = parts.scheduler](uint64_t tick) { return scheduler.IsFree(tick); }};
}

Fsr3::Target Real(const Presenter::Frame& f) {
	return {f.image.image, f.image.format, ExtentOf(f), f.image.usage, f.fg_boundary, f.IsLinear(), f.mark.area};
}
Fsr3::Target Output(const Presenter::Frame& f) {
	return {f.image.image, f.image.format, ExtentOf(f), f.image.usage};
}

class Fsr3Driver final: public Driver {
public:
	explicit Fsr3Driver(const DriverParts& parts): Driver(parts.scheduler), parts_(parts), own_queue_(OnOwnQueue(parts)), generator_(parts.graphics, NewSetup(parts)) {
		if (TheKept().settings.own_queue) std::fprintf(stderr, "[frame generation] FSR 3 goes to %s\n", own_queue_ ? "Kyty's own queue" : "the graphics queue: Kyty has none of its own");
	}

	[[nodiscard]] bool NeedsGraphicsQueue() const override { return !own_queue_; }
	void Reset() override { generator_.Reset(); }
	void Retire() override {
		generator_.Retire([this](uint64_t tick) { return parts_.scheduler.IsFree(tick); });
	}
	Between Generate(Frame& real) override;

	bool TakeGuides(Picture::FrameGen::GuideFrame* out, uint64_t boundary) override { return generator_.TakeGuides(out, boundary); }
	bool Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) override;
	bool GenerateAt(vk::CommandBuffer command, Frame& b, Frame& generated, float phase) override;
	[[nodiscard]] CommandScheduler::Behind Behind() const override { // (made for the own queue, its images are used on both: over the graphics queue it goes too while pictures are drawn)
		return NeedsGraphicsQueue() ? CommandScheduler::Behind::Named : CommandScheduler::Behind::All;
	}

protected:
	void Sent(uint64_t tick) override;

private:
	const DriverParts parts_;
	const bool        own_queue_;
	Fsr3::Generator   generator_;
	bool              dumping_ = false; // the commands that are being recorded copy a dump
};

Driver::Between Fsr3Driver::Generate(Frame& real) {
	if (uint64_t& flips = TheKept().flips; ++flips <= 3 || flips % 600 == 0) {
		std::fprintf(stderr, "[frame generation] input %llu: format=%u hdr=%u blank=%u usage=0x%x guides=%lld\n",
		             static_cast<unsigned long long>(flips), static_cast<unsigned>(real.image.format), real.IsHdr() ? 1u : 0u,
		             real.blank ? 1u : 0u, static_cast<unsigned>(static_cast<VkImageUsageFlags>(real.image.usage)),
		             static_cast<long long>(real.fg_boundary)); // (-1: it has none)
	}
	if (!CanBeInput(real)) {
		generator_.Reset();
		return {};
	}
	generator_.SetHdr(real.IsHdr());
	generator_.SetHudMoves(NativeUpscaler::FgHudMoves());
	const vk::CommandBuffer command = parts_.scheduler.BeginCommand(NeedsGraphicsQueue(), Behind()).Handle();
	Use(real);
	// (KYTY_PRESENT_GPU_TIMES) Frame generation's own GPU time: its inputs (Begin) and its interpolation (Record), the
	// diagnostic dump's copies left out. A frame Begin refuses leaves its record incomplete: counted as skipped.
	auto&          times  = PresentGpuTimes::Get();
	const uint32_t record = PresentGpuTimes::On() ? times.Begin(parts_.graphics, command, 2) : PresentGpuTimes::kNone;
	real.Transit(command, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	const auto source    = Real(real);
	Frame*     generated = nullptr;
	bool       made      = false;
	if (generator_.Begin(command, source)) {
		times.Mark(command, record, 1);
		generated = &NewGenerated(parts_.graphics, parts_.frames, real);
		Use(*generated);
		real.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		generated->Transit(command, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
		const auto output = Output(*generated);
		made              = CanBeOutput(*generated) && generator_.Record(command, source, output);
		times.Mark(command, record, 2);
		dumping_               = made && generator_.DumpRecord(command, source, output);
		generated->image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	}
	// (Submitted even when nothing was generated: the recorded transitions are the frames' tracked state.)
	real.WhenMade(parts_.scheduler);
	if (generated != nullptr) generated->WhenMade(parts_.scheduler); // (thrown away unshown as a real one, its copy can still be under way)
	Submitted(parts_.scheduler.Submit());
	if (made) return {.picture = generated, .given = true};
	if (generated != nullptr) parts_.frames.Release(generated);
	return {.given = true};
}

bool Fsr3Driver::Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) {
	Use(a);
	Use(b);
	b.Transit(command, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	a.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	const auto previous = Real(a);
	generator_.SetHdr(b.IsHdr());
	generator_.SetHudMoves(NativeUpscaler::FgHudMoves());
	return generator_.Advance(command, follows ? &previous : nullptr, Real(b), guides, !follows);
}

bool Fsr3Driver::GenerateAt(vk::CommandBuffer command, Frame& b, Frame& generated, float phase) {
	Use(b);
	b.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	const auto real = Real(b), output = Output(generated);
	const bool made = CanBeOutput(generated) && generator_.Generate(command, real, output, phase);
	dumping_        = made && generator_.DumpRecord(command, real, output);
	return made;
}

void Fsr3Driver::Sent(uint64_t tick) {
	generator_.Submitted(tick);
	if (!std::exchange(dumping_, false)) return;
	parts_.scheduler.Wait(tick);
	generator_.DumpWrite();
}

} // namespace

std::unique_ptr<Driver> MakeFsr3Driver(const DriverParts& parts) {
	return std::make_unique<Fsr3Driver>(parts);
}

} // namespace Libs::Graphics::FrameGen

#else // picture/framegen/fsr3 is not in this build (CMakeLists.txt): frame generation needs the native GPU path's guides

namespace Libs::Graphics::FrameGen {
std::unique_ptr<Driver> MakeFsr3Driver(const DriverParts&) {
	return nullptr;
}
} // namespace Libs::Graphics::FrameGen

#endif
