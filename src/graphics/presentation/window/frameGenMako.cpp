// MAKO FG by Eugenio Segala (picture/framegen/mako: its own program, or Kyty's runtime for its model) as the presenter drives it.
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/window/frameGenDriver.h"
#include "graphics/presentation/window/frameGenGuides.h"
#include "graphics/presentation/window/frameGenMako.h"
#include "graphics/presentation/window/frameGenRefs.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace Libs::Graphics::FrameGen {
namespace {

namespace Mako     = Picture::FrameGen::Mako;
namespace Switches = Picture::Control::Mako;

std::unique_ptr<Mako::Generator> NewGenerator(const DriverParts& parts) {
	if (Switches::LocalSelected()) {
		auto settings = Switches::ReadRuntimeSettings();
		if (settings.own_queue) {
			settings.own_queue = parts.scheduler.OwnQueue();
			std::fprintf(stderr, "[frame generation] MAKO FG goes to %s\n", settings.own_queue ? "Kyty's own queue" : "the graphics queue: Kyty has none of its own");
			if (settings.own_queue && settings.latency_log && !parts.graphics.pass_times_enabled) {
				settings.latency_log = false;
				std::fprintf(stderr, "[frame generation] KYTY_MAKO_FG_LATENCY: Kyty's own queue has no time stamps, MAKO FG's parts are not timed\n");
			}
		}
		return Mako::MakeRuntime(parts.graphics, parts.scheduler, parts.errands, kGuides, NativeUpscaler::FgUnusable, std::move(settings));
	}
	auto settings    = Switches::ReadProgramSettings();
	settings.host    = MakoModel::HostPath();
	settings.package = MakoModel::HostPackage();
	return Mako::MakeProgram(parts.graphics, parts.scheduler, parts.errands, std::move(settings));
}

class MakoDriver final: public Driver {
public:
	MakoDriver(const DriverParts& parts, std::unique_ptr<Mako::Generator> generator): Driver(parts.scheduler), parts_(parts), generator_(std::move(generator)) {}

	[[nodiscard]] bool Failed() const override { return generator_->Failed(); } // (it logs the cause itself)
	[[nodiscard]] Picture::FrameGen::Ended HowEnded() const override { return generator_->HowEnded(); }
	[[nodiscard]] bool Ready() const override { return generator_->Ready(); }
	[[nodiscard]] bool CanDynamic() const override { return generator_->CanDynamic(); }
	[[nodiscard]] bool NeedsGraphicsQueue() const override { return generator_->NeedsGraphicsQueue(); }
	void               Reset() override { generator_->Reset(); }
	Between            Generate(Frame& real) override;

	bool TakeGuides(Picture::FrameGen::GuideFrame* out, uint64_t boundary) override { return generator_->TakeGuides(out, boundary); }
	bool Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) override;
	bool GenerateAt(vk::CommandBuffer command, Frame& b, Frame& generated, float phase) override;
	[[nodiscard]] CommandScheduler::Behind Behind() const override { // (the program's images go from queue to queue with the pictures for the display)
		return NeedsGraphicsQueue() ? CommandScheduler::Behind::Named : CommandScheduler::Behind::All;
	}

protected:
	void Sent(uint64_t tick) override { generator_->Submitted(tick); }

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
	Frame& generated = NewGenerated(parts_.graphics, parts_.frames, real, generator_->PictureSize(ExtentOf(real)));
	if (!CanBeOutput(generated)) {
		parts_.frames.Release(&generated);
		generator_->Reset();
		return {};
	}
	real.EnsureView(parts_.graphics);
	generated.EnsureView(parts_.graphics);
	auto&                   scheduler = parts_.scheduler;
	const vk::CommandBuffer input     = scheduler.BeginCommand(NeedsGraphicsQueue(), Behind()).Handle();
	Use(real); // (the program works on a copy, and so does the output, but for OutputReadsReal)
	real.Transit(input, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	SubmitInfo     in_submit;
	const bool     recorded = generator_->RecordInput(input, Real(real), &in_submit);
	real.WhenMade(scheduler);
	const uint64_t read = scheduler.Submit(in_submit);
	Submitted(read);
	if (!recorded || !generator_->Schedule()) {
		parts_.frames.Release(&generated);
		return {.given = recorded && !generator_->Failed()}; // (the first frame of a history only fills it)
	}
	const vk::CommandBuffer output = scheduler.BeginCommand(NeedsGraphicsQueue(), Behind()).Handle();
	Use(generated);
	generated.Transit(output, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	SubmitInfo out_submit;
	generator_->RecordOutput(output, Output(generated), &out_submit);
	generated.image.state  = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	if (generator_->OutputReadsReal()) Use(real);
	generated.WhenMade(scheduler); // (thrown away unshown as a real one, its copy can still be under way)
	Submitted(scheduler.Submit(out_submit));
	return {.picture = &generated, .given = true};
}

// Each real frame goes into MAKO FG's history once, in order: the first one too when the pair does not follow the last.
bool MakoDriver::Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) {
	const auto prepare = [&](Frame& f) {
		f.EnsureView(parts_.graphics);
		Use(f);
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
	generator_->RecordOutputAt(command, Output(generated), phase);
	return true;
}

} // namespace

std::unique_ptr<Driver> MakeMakoDriver(const DriverParts& parts) {
	return DriverOf(parts, NewGenerator(parts));
}
std::unique_ptr<Driver> DriverOf(const DriverParts& parts, std::unique_ptr<Mako::Generator> generator) {
	return std::make_unique<MakoDriver>(parts, std::move(generator));
}

} // namespace Libs::Graphics::FrameGen
