// What is set for MAKO FG, as values: who makes a generator fills them (control/makoSwitches.h names the switch of each).
#pragma once
#include <string>
#include <vector>

namespace Picture::FrameGen::Mako {

// MAKO FG's own program.
struct ProgramSettings {
	std::string host;                  // the path of mako-fg-host; empty: there is none
	bool        host_named    = false; // it was named by the user, not downloaded
	std::string package;               // its model directory; empty: the program's own
	int         motion_period = 2;     // motion is searched for every n-th pair (1 to 4)
	int         flow_percent  = 0;     // the size of its motion analysis, 25 to 100 % of the frame; 0: as MAKO (Protocol::FlowScale)
	bool        latency_log   = false; // print how long each frame took (latencyLog.h)
	bool        patient       = true;  // not with KYTY_MAKO_FG_PATIENCE=0: one that was only late may come back, one that refused a size for another size, and what the machine stood still for does not count (Generator::HowEnded)
};

// The HUD, for a title with a picture without it.
struct HudSettings {
	bool  on     = true;
	bool  scaled = true; // not with KYTY_MAKO_FG_HUDLESS_SCALE=0: a picture without HUD that is smaller than the frame, of its shape, is scaled
	// Given by the user: the per-channel difference (encoded values) between the two pictures from which a pixel is HUD, and is all HUD.
	bool  custom = false;
	float lo = 0.02f, hi = 0.10f;

	// The paste (makoHudPaste.comp): a pixel is HUD where the real frame differs from its HUD-less frame by more than 1.5 steps of
	// the format (fully from 3). The HUD-less frame is that frame before the UI, so anything larger is UI, a faint or see-through
	// element included. (With 0.02 to 0.10 an element under 2 % of the range was left out, one under 10 % mixed with the scene.)
	float PasteLo(bool ten_bit) const { return custom ? lo : 1.5f / (ten_bit ? 1023.0f : 255.0f); }
	float PasteHi(bool ten_bit) const { return custom ? hi : 3.0f / (ten_bit ? 1023.0f : 255.0f); }
};

// Raw dumps for measuring the picture (dump.h).
struct DumpSettings {
	std::string         dir;             // empty: off
	std::vector<double> at {90.0};       // seconds after the generator was made, rising
	std::string         trigger;         // a file whose appearance starts a dump, in place of `at`
	int                 frames  = 3;     // generations a dump
	bool                holdout = false; // measure against a real frame kept out of the history
};

// Kyty's runtime for MAKO FG's model.
struct RuntimeSettings {
	std::string  model_dir;                  // holds transport.spv and weights.bin; empty: no directory could be named
	bool         optical_flow       = true;  // the motion is measured between the frames; false: the title's motion vectors
	bool         optical_flow_asked = false; // chosen by the player, not only the default: a build without it says so
	HudSettings  hud;
	bool         hud_moves = false; // HUD elements go with the scene, for the memory it takes (Generator::SetHudMoves turns it on)
	DumpSettings dump;
	bool         latency_log = false; // print how long each part takes on the GPU (passTimes.h)
	// Its commands go to the presenter's own queue, a compute queue, and to the graphics queue where the presenter does: all it makes belongs to both, and a pass scales
	// what a blit scales else. (On by default, KYTY_MAKO_FG_OWN_QUEUE; who makes the generator knows whether there is such a queue.)
	bool         own_queue = false;
};

} // namespace Picture::FrameGen::Mako
