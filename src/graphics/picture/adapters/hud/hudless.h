// The picture of a frame without its HUD: the commands of the ways `scene`, `replay`, `display` and `upscaled` (ways.h), and the copy at the end of
// `hdr`. The caller has asked WaysFor, knows that frame generation wants the picture, and puts the barriers round the commands.
//
// RECORD, on the graphics ring. Each function adds commands to `out` and says true, or adds nothing: the frame has its picture already, no frame
// has guides yet, or an image is not of the expected kind (said in the log a few times).
#pragma once
#include <cstdint>

#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/adapters/hud/passFinder.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/gpu/emit.h"

namespace Picture::Adapters::Hud {

class Hudless {
public:
	Hudless(const Gpu::ControlPage& page, FrameGen::RoleImages& images);

	// Whether a pixel shader draws the scene into the display, with the output the game has now: its HDR pass only counts in HDR.
	bool IsComposite(const TitleProfile& title, uint64_t shader, bool hdr);
	// Whether the HUD comes after that pass, so that the display is without it once the pass has run. Not in HDR where the game blends the HUD
	// into the scene before.
	bool ComesBeforeHud(const TitleProfile& title, uint64_t shader);
	// Any thread: whether the game has drawn with one that counts for that output.
	[[nodiscard]] bool CompositeSeen(bool hdr) const { return composites_.Seen(Pass::Composite) || (hdr && composites_.Seen(Pass::HdrComposite)); }

	// `ud`, `have`: the pixel shader's user data registers, as in guestRead.h.

	// scene: before a draw of `shader`, if that is the title's pass.
	bool CopyScene(const TitleProfile& title, uint64_t shader, const uint32_t* ud, uint32_t have, bool mirrored, Gpu::Words& out); // `mirrored`: that pass mirrors it

	// replay: the registers for a draw of the title's pass into `target` with an empty HUD. The caller adds the draw, puts back the eight
	// registers from the profile's hud_register on, and adds CopyDisplay: that draw has filled the display.
	bool EmptyHud(const TitleProfile& title, const DisplayTarget& target, const uint32_t* ud, uint32_t have, Gpu::Words& out);

	// replay, display and hdr: after a draw of the title's pass into `target`.
	bool CopyDisplay(const TitleProfile& title, const DisplayTarget& target, Gpu::Words& out);

	// upscaled: `picture` is the upscaler's, of frame `frame`. `encoded`: its colours are what the display shows, not linear light.
	bool CopyUpscaled(const TitleProfile& title, const Gpu::Texture& picture, uint64_t frame, bool encoded, Gpu::Words& out);

private:
	struct Look { // what it takes for the copied pixels to be the display's
		bool mirrored  = false; // the title's pass mirrors the scene, so the copy does
		bool encoded   = false; // they are as the display shows them; else the copy applies sRGB
		bool eight_bit = false; // R8G8B8A8, not A2B10G10R10
	};
	[[nodiscard]] bool Wants(uint64_t frame) const { return frame != 0 && !images_.pictures.Has(frame); }
	bool               Takes(const TitleProfile& title, const DisplayTarget& target);
	bool               Copy(const Gpu::Texture& from, uint64_t frame, Look look, Gpu::Words& out);

	const Gpu::ControlPage& page_;
	FrameGen::RoleImages&   images_;
	PassFinder              composites_;
	FirstFew copied_ {2}, scene_refused_ {3}, inputs_ {3}, waits_ {3}, replay_refused_ {3}, display_refused_ {3}, display_copied_ {2};
};

} // namespace Picture::Adapters::Hud
