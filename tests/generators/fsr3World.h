// The presenter and the game as the FSR 3 generator sees them, for its tests: frames with their guides, at both cadences, over the fake device.
#pragma once
#include "generators/fakeVulkan.h"
#include "graphics/picture/framegen/fsr3/generator.h"

#include <atomic>
#include <memory>
#include <string>

namespace GeneratorTests {

namespace Fsr3 = Picture::FrameGen::Fsr3;

// What the game hands over with each frame, and what the generator says to the player. One world at a time.
struct Fsr3World {
	explicit Fsr3World(Fsr3::Settings settings = {}, long fail_at = 0, bool has_half = false); // `has_half`: FakeVulkan::HasHalf
	~Fsr3World(); // the generator goes; every guide set has to be back

	// ---- The game's next frame
	vk::Extent2D size {3840, 2160}, guides {1280, 720}, hudless {3840, 2160};
	vk::Format   format        = vk::Format::eA2B10G10R10UnormPack32;
	float        fov_y = 1.0f, mv_scale = 1.0f;
	bool         has_guides    = true;
	uint64_t     guide_buffer  = 1; // its generation: another number is another buffer
	bool         hud_free      = true;
	uint32_t     depth_flags   = 3;
	bool         title_hudless = true;
	uint32_t     output_h      = 2160;
	bool         hud_moves     = false; // the player's switch: HUD elements go with the scene
	bool         hud_skip      = false; // the other: the work only where there is HUD

	bool Fixed();                         // one real frame at fixed 2x, as FixedFrameGen::FlipFsr3 drives it. True: a generated one to show
	bool Dynamic(float phase = 0.5f);     // one at the dynamic cadence, with one picture between it and the one before
	void Pause();                         // the next frame does not follow

	// ---- What came of it
	bool                     off = false; // the player's status
	Picture::FrameGen::Trouble why {};
	int                      told_off = 0, told_running = 0, told_unusable = 0; // (the last: frames)
	int                      dumps    = 0;

	void Remake(); // the presenter makes a new generator
	void Leave() { m_generator.reset(); } // it is given up

	// ---- The stage's thread
	bool                  aside = false;  // its errands wait for Turn; else they are done as they are added
	std::atomic<uint64_t> passed {~0ull}; // the GPU is through the submissions up to this one, for an errand that asks
	void                  Turn() { m_errands.Turn(); }
	bool                  Settled() const { return m_errands.Empty(); }
	uint64_t              Submitted() const { return m_tick; }
	Fsr3::Generator& Get() { return *m_generator; }

private:
	void Finish(bool dumping);

	Libs::Graphics::GraphicContext   m_graphics;
	Fsr3::Setup                      m_setup;
	Picture::FrameGen::Errands       m_errands {[this] { if (!aside) m_errands.Turn(); }};
	unsigned                         m_frames_told = 0;
	std::unique_ptr<Fsr3::Generator> m_generator;
	uint64_t                         m_tick = 0;
	vk::Image                        m_before = nullptr; // the last real frame at the dynamic cadence
	bool                             m_paused = true;
};

} // namespace GeneratorTests
