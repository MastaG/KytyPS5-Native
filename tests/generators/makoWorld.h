// The presenter and the game as MAKO FG's two generators, and LSFG with their interface, see them, for their tests: frames with their guides, over the fake device. The model
// files are stand-ins in the real files' formats, with nothing of MAKO FG in them; so is the program (standInProgram.h).
#pragma once
#include "generators/fakeVulkan.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/lsfg/generator.h"
#include "graphics/picture/framegen/mako/generator.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace GeneratorTests {

namespace Mako = Picture::FrameGen::Mako;
namespace Lsfg = Picture::FrameGen::Lsfg;

// The game's guide sets and the presenter's submissions, as a generator meets them: who has which set, and what the GPU has done.
struct Books {
	uint64_t      frame = 100; // the newest that has guides
	std::set<int> held;        // sets taken and not given back. One given back twice, or handed out while it is held, ends the test
	uint64_t      buffer = 1;  // which guide buffer there is; 0: none

	std::atomic<uint64_t> tick {0}, done {0}; // the last submission, and the last one known to be done
	uint64_t              behind = 2;         // so many submissions the GPU is behind at most ...
	bool                  goes_on = true;     // ... and it has done all of them by the next look of the stage's thread
	std::vector<uint64_t> waits;              // submissions that somebody waited for
};
Books&                            TheBooks();
Libs::Graphics::CommandScheduler& Scheduler();
Picture::FrameGen::GuideSource    Guides(); // of the world's game

// One world at a time.
struct MakoWorld {
	explicit MakoWorld(Mako::RuntimeSettings settings = {}, bool title_hudless = false, long fail_at = 0);
	struct OwnProgram {
		bool patient = false; // as with KYTY_MAKO_FG_PATIENCE=0
	};
	explicit MakoWorld(OwnProgram, long fail_at = 0); // MAKO FG's own program in place of Kyty's runtime
	MakoWorld(const Lsfg::Settings& settings, const Lsfg::Api* api, bool title_hudless = false, long fail_at = 0); // LSFG
	~MakoWorld(); // the generator goes, and its program; every guide set has to be back

	// ---- The game's next frame
	vk::Extent2D size {3840, 2160}, guides {1280, 720};
	vk::Format   format     = vk::Format::eA2B10G10R10UnormPack32;
	bool         has_guides = true, hud_free = true; // it comes with depth and motion; with its picture without HUD
	bool         has_way    = false;                 // the title has such pictures (as the runtime was made for)
	vk::Extent2D hudless {0, 0};                     // that picture's size; 0: the frame's own
	bool         hud_moves  = false;                 // the player's switch: HUD elements go with the scene
	bool         hud_skip   = false;                 // the other: the work only where there is HUD

	std::vector<Picture::FrameGen::Unfit> unusable; // what it told of frames that it can make nothing from

	bool Fixed();                     // one real frame at 2x. True: a generated one to show
	bool Dynamic(float phase = 0.5f); // one at the dynamic cadence, with one picture between it and the one before
	void Pause();
	void Leave();         // the presenter lets go of the generator
	void Turns(int n);    // so many looks of the stage's thread, a millisecond apart
	bool Settled() const { return m_errands.Empty(); }
	bool HasLeft() { return m_errands.HasLeft(); } // a program that has not gone
	void Drop() { // Leave, and all that follows
		Leave();
		Settle();
	}
	void Settle(); // the stage's thread does what the generator left for it. Before each frame, if not `at_once`
	bool at_once = false;

	std::function<void()> after_input; // called once the copy of the next real frame is submitted

	Mako::Generator&                Get() { return *m_generator; }
	Libs::Graphics::GraphicContext& Graphics() { return m_graphics; }
	static std::string Folder(); // of the model files, and for dumps

private:
	void           Begin(long fail_at);
	bool           Flip();
	Mako::FrameRef Frame(bool generated = false);
	void           Submit(const Libs::Graphics::SubmitInfo& submit);

	Libs::Graphics::GraphicContext   m_graphics;
	Picture::FrameGen::Errands       m_errands {[] {}};
	bool                             m_program = false; // it has a context, which the first real frame of a size opens: not Kyty's runtime
	std::unique_ptr<Mako::Generator> m_generator;
};

} // namespace GeneratorTests
