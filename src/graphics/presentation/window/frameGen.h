// The generator of the presenter's frame generation, under the grants of its stage (picture/framegen/stage.h). FSR 3's is picture/framegen/fsr3,
// MAKO FG's picture/framegen/mako.
#pragma once
#include "graphics/picture/framegen/fsr3/generator.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/mako/generator.h"

#include <memory>

namespace Libs::Graphics {
class CommandScheduler;
class FramePool;
} // namespace Libs::Graphics

namespace Libs::Graphics::FrameGen {

using Picture::FrameGen::Grant;
using Picture::FrameGen::Maker;

// The running generator. There is one at a time: they hold hundreds of MiB, and memory is scarce here. Present thread only.
class Generators final {
public:
	Generators(GraphicContext& graphics, CommandScheduler& scheduler, FramePool& frames)
	    : m_graphics(graphics), m_scheduler(scheduler), m_frames(frames) {}
	~Generators(); // the device goes after this: waits until the stage's thread has nothing of a generator left

	// Null: not the one that runs.
	[[nodiscard]] Picture::FrameGen::Fsr3::Generator* Fsr3() const { return m_fsr3.get(); }
	[[nodiscard]] Picture::FrameGen::Mako::Generator* Mako() const { return m_mako.get(); }

	// Before the grant is read: tells the stage of a generator that has ended by itself. That ends its grant, and KeepOnly frees it, what it still
	// has on the GPU too: of MAKO FG's program the threads that wait for it or watch it know between two flips, and they cannot.
	void TellLost() const;
	// Frees the one that was made under another grant, and tells the stage once nothing of it is left.
	void KeepOnly(const Grant& grant);
	// Before a frame goes to `grant`'s generator, after KeepOnly: makes it if there is none. False: the grant is over, or the generator is not
	// there yet, or it has failed.
	bool Ready(const Grant& grant);
	// The dynamic cadence can have pictures from the one there is.
	[[nodiscard]] bool WorksDynamic() const;
	// Every flip and vblank: guides whose copies the GPU has finished go back.
	void Retire();

private:
	void MakeMako(bool dynamic);

	GraphicContext&                                     m_graphics;
	CommandScheduler&                                   m_scheduler;
	FramePool&                                          m_frames;
	std::unique_ptr<Picture::FrameGen::Fsr3::Generator> m_fsr3;
	std::unique_ptr<Picture::FrameGen::Mako::Generator> m_mako;
	Grant                                               m_grant; // it was made under; maker None: there is none
	Picture::FrameGen::Errands*                         m_errands = nullptr; // the last grant's: one that has gone may still be ending there
};

} // namespace Libs::Graphics::FrameGen
