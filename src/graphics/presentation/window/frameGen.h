// Which frame generation the player chose, whether it may run now, and the generator that does. FSR 3's is picture/framegen/fsr3, MAKO FG's
// picture/framegen/mako.
#pragma once
#include "graphics/picture/framegen/fsr3/generator.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/mako/generator.h"

#include <cstdint>
#include <memory>

namespace Libs::Graphics {
class CommandScheduler;
}

namespace Libs::Graphics::FrameGen {

using Picture::FrameGen::Choice;
using Picture::FrameGen::Maker;

// The in-game setting is on (NativeUpscaler::FrameGen; KYTY_FRAMEGEN). Any thread.
[[nodiscard]] bool Enabled();
// ... and it is not paused for lack of memory, looked at every 250 ms. Present thread only, as all below.
[[nodiscard]] bool Active();
// What is to run now, with that look. Once a flip, so that all of the flip goes by one answer.
[[nodiscard]] Choice Chosen();
// What the setting names, running or not: whose generator (off: FSR 3's), and whether at the dynamic cadence.
[[nodiscard]] Maker MakerSet();
[[nodiscard]] bool  DynamicSet();

// The running generator. There is one at a time: they hold hundreds of MiB, and memory is scarce here.
class Generators final {
public:
	Generators(GraphicContext& graphics, CommandScheduler& scheduler): m_graphics(graphics), m_scheduler(scheduler) {}

	// Null: not the one that runs.
	[[nodiscard]] Picture::FrameGen::Fsr3::Generator* Fsr3() const { return m_fsr3.get(); }
	[[nodiscard]] Picture::FrameGen::Mako::Generator* Mako() const { return m_mako.get(); }

	// Frees any other than `maker`'s (None: all).
	void KeepOnly(Maker maker);
	// Before a frame goes to the chosen one (not None): makes it if there is none, or anew after a change of MAKO FG's variant. False: it could not start or
	// was lost, and the player is told; it is tried again when the setting or the variant changes.
	bool Ready(const Choice& choice);
	// The cadence changes: FSR 3 starts with a new generator, MAKO FG with a new history.
	void CadenceChanges();
	// The dynamic cadence can have pictures from `maker`'s.
	[[nodiscard]] bool WorksDynamic(Maker maker) const;
	// Every flip and vblank: guides whose copies the GPU has finished go back.
	void Retire();

private:
	void MakeMako();
	void TellMakoFailed();

	GraphicContext&                                     m_graphics;
	CommandScheduler&                                   m_scheduler;
	std::unique_ptr<Picture::FrameGen::Fsr3::Generator> m_fsr3;
	std::unique_ptr<Picture::FrameGen::Mako::Generator> m_mako;
	uint32_t                                            m_mako_variant = 0;     // MakoVariant::Epoch() it was made at
	bool                                                m_mako_told    = false; // its failure is reported, once a generator
};

} // namespace Libs::Graphics::FrameGen
