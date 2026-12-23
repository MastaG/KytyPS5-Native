// The presenter and the game as MAKO FG's two generators see them, for their tests: frames with their guides, over the fake device. The model
// files are stand-ins in the real files' formats, with nothing of MAKO FG in them; so is the program (standInProgram.h).
#pragma once
#include "generators/fakeVulkan.h"
#include "graphics/picture/framegen/mako/generator.h"

#include <functional>
#include <memory>
#include <string>

namespace GeneratorTests {

namespace Mako = Picture::FrameGen::Mako;

// One world at a time.
struct MakoWorld {
	explicit MakoWorld(Mako::RuntimeSettings settings = {}, bool title_hudless = false, long fail_at = 0);
	struct OwnProgram {};
	explicit MakoWorld(OwnProgram, long fail_at = 0); // MAKO FG's own program in place of Kyty's runtime
	~MakoWorld(); // the generator goes, and its program; every guide set has to be back

	// ---- The game's next frame
	vk::Extent2D size {3840, 2160}, guides {1280, 720};
	vk::Format   format     = vk::Format::eA2B10G10R10UnormPack32;
	bool         has_guides = true, hud_free = true; // it comes with depth and motion; with its picture without HUD
	bool         has_way    = false;                 // the title has such pictures (as the runtime was made for)

	bool Fixed();                     // one real frame at 2x. True: a generated one to show
	bool Dynamic(float phase = 0.5f); // one at the dynamic cadence, with one picture between it and the one before
	void Pause();

	std::function<void()> after_input; // called once the copy of the next real frame is submitted

	Mako::Generator& Get() { return *m_generator; }
	static std::string Folder(); // of the model files, and for dumps

private:
	void           Begin(long fail_at);
	Mako::FrameRef Frame();
	void           Submit(const Libs::Graphics::SubmitInfo& submit);

	Libs::Graphics::GraphicContext   m_graphics;
	std::unique_ptr<Mako::Generator> m_generator;
};

} // namespace GeneratorTests
