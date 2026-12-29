// The ways to a frame's picture without its HUD, and which of them a title has.
//
// Between two frames the generators move everything with the motion vectors, and those know nothing of a HUD: it would be torn along with the
// scene behind it. So they also get the real frame without its HUD, and take from the real one whatever differs. That needs the real frame but
// for the HUD, pixel for pixel: its size, orientation, encoding, even its dither. No game keeps such a picture. It is made in the middle of the
// frame, by commands added where the game lays its HUD over the scene, and what can be added there depends on how the game does that:
//
//   scene      The game: one last pass blends scene and HUD into the display, and only applies sRGB (taa.hudless "srgb_a2b10g10r10").
//              Added: before that pass the scene is copied, with the same sRGB.
//   replay     The game: the same, but the pass also maps tones and dithers ("replay_a2b10g10r10").
//              Added: the pass is drawn once with an empty HUD and the display copied; the game's own draw then covers it.
//   display    The game: the scene goes into the display, and the HUD over it afterwards ("rgba8_composite").
//              Added: the display is copied between the two, whoever has made the scene.
//   upscaled   The game: `scene` or `replay`, but Kyty's upscaler works before the last pass, which then draws the upscaler's picture.
//              Added: that picture is copied, from before the pass. So it is the display's but for what the pass does to it: where it is smaller
//              than the display, the pass's filter is missing. (A game with `display` had this way too: its pass scales with a Catmull-Rom filter
//              and the copy was stretched bilinearly, which took the scene's edges for HUD.)
//   hdr        The game: in HDR the HUD goes into the scene's image, and the last pass encodes that for the display ("rgba8_composite" with
//              "hdr_ui_blend_shader_hashes").
//              Added: the scene's image is copied before the HUD; the HUD's pass is drawn onto the copy with an empty HUD, for its dither;
//              the last pass is drawn once from the copy and the display copied; the game's own draw then covers it (hdrHud.h).
//
// Several can hold at once: the first that has made a frame's picture is the frame's (FrameGen::HudPictures::Has). In HDR `display` stands beside
// `hdr` for a game that shows its SDR pass all the same; after the HDR pass the HUD is in the display, and there is nothing to copy
// (Hudless::ComesBeforeHud). `hdr` has to see the last pass once and to get its memory, so the first two frames have no picture. The HUD of a
// frame without one moves with the scene, as it does in a title that has none of these ways.
#pragma once
#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Adapters::Hud {
using Facts::TitleProfile;

struct Ways {
	bool        scene = false, replay = false, display = false, upscaled = false, hdr = false;
	friend bool operator==(const Ways&, const Ways&) = default;
};

struct Moment {
	bool upscaler_draws = false; // the game's last pass draws the picture of Kyty's upscaler
	bool hdr            = false; // the game's HDR passes are in use
	bool display_copies = true;  // the switch for the ways that belong to "rgba8_composite" alone
};

// Whether there is such a picture at all.
inline bool HasWay(const TitleProfile& title) {
	return title.framegen.without_hud.has_value();
}
inline Ways WaysFor(const TitleProfile& title, const Moment& now) {
	if (!HasWay(title)) return {};
	using Way            = Facts::WithoutHud::Way;
	const auto& facts    = *title.framegen.without_hud;
	const bool copies    = facts.way == Way::Display && now.display_copies;
	const bool hud_first = !facts.hdr_hud_passes.empty() && !facts.hdr_composites.empty();
	return {
	    .scene    = facts.way == Way::Scene,
	    .replay   = facts.way == Way::Replay,
	    .display  = copies,
	    .upscaled = now.upscaler_draws && !now.hdr && !copies, // (in HDR that picture is not encoded for a display yet)
	    .hdr      = copies && now.hdr && hud_first,
	};
}

} // namespace Picture::Adapters::Hud
