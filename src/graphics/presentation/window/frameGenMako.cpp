// MAKO FG by Eugenio Segala (picture/framegen/mako: its own program, or Kyty's runtime for its model) as the presenter drives it.
#include "common/childLauncher.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/helixSwitches.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/framegen/helix/generator.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/window/frameGenDriver.h"
#include "graphics/presentation/window/frameGenGuides.h"

#include <algorithm>
#include <utility>

namespace Libs::Graphics::FrameGen {
namespace {

namespace Mako     = Picture::FrameGen::Mako;
namespace Switches = Picture::Control::Mako;

std::unique_ptr<Mako::Generator> NewGenerator(const DriverParts& parts) {
	if (Switches::LocalSelected()) return Mako::MakeRuntime(parts.graphics, parts.scheduler, parts.errands, kGuides, NativeUpscaler::FgUnusable, Switches::ReadRuntimeSettings());
	auto settings    = Switches::ReadProgramSettings();
	settings.host    = MakoModel::HostPath();
	settings.package = MakoModel::HostPackage();
	return Mako::MakeProgram(parts.graphics, parts.scheduler, parts.errands, std::move(settings));
}

Mako::FrameRef Real(const Presenter::Frame& f) {
	return {f.view, ExtentOf(f), f.IsHdr(), f.IsLinear(), f.image.format, f.fg_boundary, nullptr, f.mark.area};
}
Mako::FrameRef Output(const Presenter::Frame& f) {
	return {f.view, ExtentOf(f), f.IsHdr(), f.IsLinear(), f.image.format, 0, f.image.image};
}

class MakoDriver: public Driver {
public:
	MakoDriver(const DriverParts& parts, std::unique_ptr<Mako::Generator> generator): parts_(parts), generator_(std::move(generator)) {}

	[[nodiscard]] bool Failed() const override { return generator_->Failed(); } // (it logs the cause itself)
	[[nodiscard]] bool Ready() const override { return generator_->Ready(); }
	[[nodiscard]] bool CanDynamic() const override { return generator_->CanDynamic(); }
	[[nodiscard]] bool NeedsGraphicsQueue() const override { return generator_->NeedsGraphicsQueue(); }
	void               Reset() override { generator_->Reset(); }
	Between            Generate(Frame& real) override;

	bool TakeGuides(Picture::FrameGen::GuideFrame* out, uint64_t boundary) override { return generator_->TakeGuides(out, boundary); }
	bool Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) override;
	bool GenerateAt(vk::CommandBuffer command, Frame& b, Frame& generated, float phase) override;
	[[nodiscard]] bool InTwo() const override { return generator_->InTwo(); }
	[[nodiscard]] bool WantsEveryPair() const override { return generator_->WantsEveryPair(); }
	void               AddTo(SubmitInfo* submit) override { generator_->AddTo(submit); }
	void               AwaitPicture(uint64_t tick) override { generator_->AwaitPicture(tick); }
	void               Submitted(uint64_t tick) override { generator_->Submitted(tick); }

private:
	const DriverParts                      parts_;
	const std::unique_ptr<Mako::Generator> generator_;
};

// Two submissions: the real frame into the generator's history (MAKO FG's program is told by a semaphore), then, once it was asked for the
// picture between that frame and the one before, its output into a frame of the pool (waiting for the program on the GPU).
Driver::Between MakoDriver::Generate(Frame& real) {
	if (!CanBeInput(real)) {
		generator_->Reset();
		return {};
	}
	generator_->SetHudMoves(NativeUpscaler::FgHudMoves());
	Frame& generated = NewGenerated(parts_.graphics, parts_.frames, real);
	if (!CanBeOutput(generated)) {
		parts_.frames.Release(&generated);
		generator_->Reset();
		return {};
	}
	real.EnsureView(parts_.graphics);
	generated.EnsureView(parts_.graphics);
	auto&                   scheduler = parts_.scheduler;
	const bool              draws     = generator_->NeedsGraphicsQueue();
	const vk::CommandBuffer input     = scheduler.BeginCommand(draws).Handle();
	real.Transit(input, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	SubmitInfo     in_submit;
	const bool     recorded = generator_->RecordInput(input, Real(real), &in_submit);
	real.WhenMade(scheduler);
	const uint64_t read = scheduler.Submit(in_submit);
	generator_->Submitted(read);
	real.present_tick = std::max(real.present_tick, read); // (the program and the output work on copies)
	if (!recorded || !generator_->Schedule()) {
		parts_.frames.Release(&generated);
		return {.given = recorded && !generator_->Failed()}; // (the first frame of a history only fills it)
	}
	const vk::CommandBuffer output = scheduler.BeginCommand(draws).Handle();
	generated.Transit(output, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	SubmitInfo out_submit;
	generator_->RecordOutput(output, Output(generated), &out_submit);
	generated.image.state  = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	generated.WhenMade(scheduler); // (thrown away unshown as a real one, its copy can still be under way)
	generated.present_tick = scheduler.Submit(out_submit);
	generator_->Submitted(generated.present_tick);
	return {.picture = &generated, .given = true};
}

// Each real frame goes into MAKO FG's history once, in order: the first one too when the pair does not follow the last.
bool MakoDriver::Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) {
	const auto prepare = [&](Frame& f) {
		f.EnsureView(parts_.graphics);
		f.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	};
	generator_->SetHudMoves(NativeUpscaler::FgHudMoves());
	bool ok = true;
	if (!follows) {
		generator_->Reset();
		prepare(a);
		ok = generator_->RecordInputDynamic(command, Real(a), nullptr);
	}
	prepare(b);
	if (ok) {
		ok = generator_->RecordInputDynamic(command, Real(b), &guides); // (which are its own from here)
	} else {
		kGuides.release(guides.set);
	}
	return ok && generator_->Schedule();
}

bool MakoDriver::GenerateAt(vk::CommandBuffer command, Frame& /*b: it reads its own copies of the pair*/, Frame& generated, float phase) {
	generated.EnsureView(parts_.graphics);
	if (!CanBeOutput(generated)) return false;
	return generator_->RecordOutputAt(command, Output(generated), phase);
}

// HelixSR's frame generation has MAKO FG's two submissions: only what makes the picture is another. What became of the size asked for is said as long as it runs.
void TellHelixSize(bool full, uint32_t made, uint32_t frame) {
	if (!full || made >= frame) return;
	const char* const runs = made == 0 ? "a size that is not known" : "Half size";
	Picture::Control::ReportFallback("helix_size", "Full size", runs, made == 0 ? "size unknown" : "not supported");
}
Picture::FrameGen::Helix::Settings HelixSettings() {
	auto settings    = Picture::Control::ReadHelixSettings(Common::ChildLauncher::Environment());
	settings.made_at = TellHelixSize;
	Picture::Control::ClearFallback("helix_size");
	if (Picture::Control::HelixFullSize() && !settings.full) Picture::Control::ReportFallback("helix_size", "Full size", "Half size", "files missing");
	return settings;
}
struct SizeNotice { // it ends after the generator, which can still report until then
	~SizeNotice() { Picture::Control::ClearFallback("helix_size"); }
};
class HelixDriver final: SizeNotice, public MakoDriver {
public:
	explicit HelixDriver(const DriverParts& parts)
	    : MakoDriver(parts, Picture::FrameGen::Helix::MakeGenerator(parts.graphics, parts.scheduler, parts.errands, kGuides, NativeUpscaler::FgWorks, HelixSettings())) {}
};

} // namespace

std::unique_ptr<Driver> MakeMakoDriver(const DriverParts& parts) {
	return std::make_unique<MakoDriver>(parts, NewGenerator(parts));
}
std::unique_ptr<Driver> MakeHelixDriver(const DriverParts& parts) {
	return std::make_unique<HelixDriver>(parts);
}

} // namespace Libs::Graphics::FrameGen
