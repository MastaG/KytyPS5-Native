// HelixSR's frame generation (picture/framegen/helix, a program of its own) as the presenter drives it. Its pictures come later (Driver::PicturesCome).
#include "common/childLauncher.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/helixSwitches.h"
#include "graphics/picture/framegen/helix/generator.h"
#include "graphics/presentation/window/frameGenDriver.h"
#include "graphics/presentation/window/frameGenGuides.h"
#include "graphics/presentation/window/frameGenRefs.h"

#include <algorithm>
#include <utility>

namespace Libs::Graphics::FrameGen {
namespace {

namespace Helix = Picture::FrameGen::Helix;

// What became of the size asked for is said as long as it runs.
void TellSize(bool full, uint32_t made, uint32_t frame) {
	if (!full || made >= frame) return;
	using namespace Picture::Control;
	if (made == 0) return ReportFallback("helix_size", {.asked = "", .runs = {"", "Full size not confirmed"}, .why = {Because::SizeUnknown}});
	ReportFallback("helix_size", {.asked = "Full size", .runs = {"half", "Half size"}, .why = {Because::SizeNotMade}});
}
Helix::Settings ReadSettings() {
	auto settings    = Picture::Control::ReadHelixSettings(Common::ChildLauncher::Environment());
	settings.made_at = TellSize;
	Picture::Control::ClearFallback("helix_size");
	if (Picture::Control::HelixFullSize() && !settings.full) {
		Picture::Control::ReportFallback("helix_size", {.asked = "Full size", .runs = {"half", "Half size"}, .why = {Picture::Control::Because::FramegenFiles}});
	}
	return settings;
}
struct SizeNotice { // it ends after the generator, which can still report until then
	~SizeNotice() { Picture::Control::ClearFallback("helix_size"); }
};

class HelixDriver final: SizeNotice, public Driver {
public:
	explicit HelixDriver(const DriverParts& parts)
	    : m_parts(parts), m_generator(Helix::MakeGenerator(parts.graphics, parts.scheduler, parts.errands, kGuides, NativeUpscaler::FgWorks, NativeUpscaler::FgUnusable, ReadSettings())) {}
	~HelixDriver() override { // (its frame can still wait for the display)
		m_ends = false;
		(void)Bring(true);
	}

	[[nodiscard]] bool Failed() const override { return m_generator->Failed(); }
	[[nodiscard]] Picture::FrameGen::Ended HowEnded() const override { return m_generator->HowEnded(); }
	[[nodiscard]] bool Ready() const override { return m_generator->Ready(); }
	[[nodiscard]] bool NeedsGraphicsQueue() const override { return false; } // (copies and compute passes)
	[[nodiscard]] bool WantsEveryPair() const override { return true; }      // (a history begins with a frame alone: no picture for the whole next pair)
	[[nodiscard]] bool PicturesCome() const override { return true; }
	void               Reset() override { m_generator->Reset(); }
	Between            Generate(Frame& real) override;

	bool TakeGuides(Picture::FrameGen::GuideFrame* out, uint64_t boundary) override { return m_generator->TakeGuides(out, boundary); }
	bool Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) override;
	bool GenerateAt(vk::CommandBuffer /*command*/, Frame& /*b*/, Frame& /*generated*/, float /*phase*/) override { return false; } // (Ask)
	void AddTo(SubmitInfo* submit) override { *submit = std::exchange(m_submit, {}); }
	void Submitted(uint64_t tick) override { m_generator->Submitted(tick); }

	bool               Ask(Frame& generated, float phase) override;
	bool               Bring(bool wait) override;
	void               Forget(Frame& generated) override;
	[[nodiscard]] bool IsMade(uint64_t number) override;
	void               EndPair() override;

private:
	const DriverParts                       m_parts;
	const std::unique_ptr<Helix::Generator> m_generator;
	SubmitInfo                              m_submit;             // the dynamic cadence: for the submission with the pair
	bool                                    m_asked   = false;    // a picture is being made
	Frame*                                  m_picture = nullptr;  // ... for this frame; null: nobody wants it any more
	uint64_t                                m_number = 0, m_copied = 0; // the last picture's, and the submission that put it in
	bool                                    m_ends = false;       // the pair ends once that picture is there
	static inline uint64_t                  s_numbers = 0;        // of all generators: a frame's is never another one's
};

// The first of a history needs only to be told apart: the history begins with the second, which has depth and motion.
bool HelixDriver::Give(vk::CommandBuffer command, Frame& /*a*/, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) {
	m_generator->SetHudMoves(NativeUpscaler::FgHudMoves());
	if (!follows) m_generator->Reset();
	b.EnsureView(m_parts.graphics);
	b.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	return m_generator->Give(command, Real(b), guides, &m_submit) && !m_generator->Failed();
}

Driver::Between HelixDriver::Generate(Frame& real) {
	if (Bring(false) || !m_generator->There(false)) { // (a frame that is left out ends the history)
		m_generator->Reset();
		return {.behind = true};
	}
	Picture::FrameGen::GuideFrame guides {};
	if (!CanBeInput(real) || real.fg_boundary == Picture::FrameGen::kNoGuides || !m_generator->TakeGuides(&guides, real.fg_boundary)) {
		m_generator->Reset();
		return {};
	}
	auto&          scheduler = m_parts.scheduler;
	const bool     given     = Give(scheduler.BeginCommand(false).Handle(), real, real, guides, true);
	SubmitInfo     submit;
	AddTo(&submit);
	real.WhenMade(scheduler);
	const uint64_t read = scheduler.Submit(submit);
	m_generator->Submitted(read);
	real.present_tick = std::max(real.present_tick, read); // (the program works on copies)
	if (!given) return {};
	Frame& generated = NewGenerated(m_parts.graphics, m_parts.frames, real);
	if (Ask(generated, 0.5f)) return {.picture = &generated, .given = true};
	m_parts.frames.Release(&generated);
	EndPair();
	return {.given = true}; // (the first frame of a history only fills it)
}

bool HelixDriver::Ask(Frame& generated, float phase) {
	if (Bring(false)) return false; // (the program is behind: a vblank without a picture of its own, and nobody waits)
	generated.EnsureView(m_parts.graphics);
	if (!CanBeOutput(generated) || !m_generator->Ask(phase)) return false;
	m_asked          = true;
	m_picture        = &generated;
	m_copied         = 0;
	generated.coming = m_number = ++s_numbers;
	return true;
}

bool HelixDriver::Bring(bool wait) {
	if (!m_asked) return false;
	if (!m_generator->There(wait)) return true;
	m_asked = false;
	if (Frame* const f = std::exchange(m_picture, nullptr); f != nullptr && !m_generator->Failed()) { // (a program that ends says that it is through, too)
		auto&                   scheduler = m_parts.scheduler;
		const vk::CommandBuffer command   = scheduler.BeginCommand(false).Handle();
		f->Transit(command, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
		SubmitInfo submit;
		m_generator->Copy(command, Output(*f), &submit);
		f->image.state = {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite, vk::ImageLayout::eGeneral};
		f->WhenMade(scheduler); // (thrown away unshown as a real one, its copy can still be under way)
		f->present_tick = m_copied = scheduler.Submit(submit);
		f->coming                  = 0;
		m_generator->Submitted(m_copied);
	} else {
		m_generator->Drop();
	}
	if (std::exchange(m_ends, false)) m_generator->EndPair();
	return false;
}

void HelixDriver::Forget(Frame& generated) {
	if (m_picture == &generated) m_picture = nullptr;
	generated.coming = 0;
}

bool HelixDriver::IsMade(uint64_t number) {
	return number != m_number || (!m_asked && (m_copied == 0 || m_parts.scheduler.IsFree(m_copied)));
}

void HelixDriver::EndPair() {
	if (m_asked) {
		m_ends = true;
	} else {
		m_generator->EndPair();
	}
}

} // namespace

std::unique_ptr<Driver> MakeHelixDriver(const DriverParts& parts) {
	return std::make_unique<HelixDriver>(parts);
}

} // namespace Libs::Graphics::FrameGen
