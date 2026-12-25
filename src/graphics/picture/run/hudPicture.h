// Frame generation's picture without the HUD, made by commands added inside the game's frame: which way there is now (adapters/hud/ways.h explains them),
// and its steps.
//
// RECORD alone but for Miss, on the graphics ring, without a lock: adapters/hud/ has its own. While a step holds one of the guide buffer's Uses that buffer is not
// freed. The steps add commands to `out` and say true, or add nothing; the translator puts barriers round them and the title's registers back.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/lateBuffer.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"

namespace Picture::Run {

class HudPicture {
public:
	HudPicture(const Title& title, const Choices& choices, Guides& guides, const OwnPage& page);
	HudPicture(const HudPicture&)            = delete;
	HudPicture& operator=(const HudPicture&) = delete;

	// Any thread: why the generated frames come without the picture though the title has a way to it. When its passes turn out not to be known the log says once
	// which were met.
	[[nodiscard]] Control::HudMiss Miss();

	// Told at each TAA of a title that is upscaled at its last pass: whether that pass will draw the upscaler's picture, or the game's own scene.
	void LastPassShows(bool upscaled) { shows_upscaled_.store(upscaled, std::memory_order_relaxed); }

	[[nodiscard]] bool Wanted() const; // now, for any way
	bool               IsPass(uint64_t shader); // the title's pass that draws the scene into the display, of the output it has now

	// upscaled: `picture` is the upscaler's of frame `frame`, which the title's last pass draws. (The title's own orientation: the pass's explicit U
	// transform undoes the vertex shader's mirroring.)
	void CopyUpscaled(const Gpu::Texture& picture, uint64_t frame, bool encoded, Gpu::Words& out);
	// scene: before a draw into a display buffer. `ud`, `have`: the draw's user data registers, and a bit for each that is known.
	bool CopyScene(uint64_t shader, const uint32_t* ud, uint32_t have, Gpu::Words& out);
	// replay: before the pass is drawn once with an empty HUD. `first_register`: of the eight it sets.
	bool EmptyHud(uint64_t shader, const Adapters::Hud::DisplayTarget& target, const uint32_t* ud, uint32_t have, Gpu::Words& out, uint32_t* first_register);
	// display: whether the display is copied after this draw, and the copy (replay and hdr end with it too).
	bool CopiesDisplay(uint64_t shader);
	bool CopyDisplay(const Adapters::Hud::DisplayTarget& target, Gpu::Words& out);
	// hdr: whether it holds; before a draw that may be the HUD's; before the HUD is drawn again, empty, into the answer (0: not to be drawn); before the
	// last pass is drawn once without HUD.
	[[nodiscard]] bool HdrWanted() const { return Now(*this).ways.hdr; }
	bool               SaveScene(uint64_t shader, const Adapters::Hud::HdrHud::Target& target, Gpu::Words& out);
	uint64_t           EmptyHdrHud(const uint32_t* ud, uint32_t have, Gpu::Words& out);
	bool               ReplaceScene(const uint32_t* ud, uint32_t have, Gpu::Words& out);

private:
	// So many frames in a row without a picture, before the first with one: the game's last pass draws into the display in every frame, but a HUD can be off
	// for long, as in a film at the start.
	static constexpr uint32_t kNoLastPass = 240, kNoHudPass = 9000;

	[[nodiscard]] Adapters::Hud::Ways WaysNow() const;
	bool                              Made(bool added); // a picture's copy was added to the commands; `added` again
	void                              LogUnknown(uint32_t frames);
	// The ways there are now, none while frame generation does not want the picture. While it is there, so is the buffer the picture goes to.
	struct Now {
		explicit Now(const HudPicture& of);
		Gpu::LateBuffer::Use images;
		Adapters::Hud::Ways  ways;
	};

	const Title&           title_;
	const Choices&         choices_;
	const Guides&          guides_;
	Adapters::Hud::Hudless copies_;
	Adapters::Hud::HdrHud  hdr_;

	std::array<std::atomic<bool>, 2> made_ {};             // in SDR, in HDR: there has been one, so the passes are the profile's
	std::atomic<uint64_t>            display_shader_ {0};  // the pixel shader of the last draw into a display buffer
	std::array<std::atomic<bool>, 2> told_unknown_ {};     // the same two
	std::atomic<bool>                shows_upscaled_ {false};
};

} // namespace Picture::Run
