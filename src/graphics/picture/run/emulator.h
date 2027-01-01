// What one game's run needs of the rest of Kyty: the only way out of graphics/picture/ from here (what the modules below need is given to each of them:
// gpu/guestRead.h, gpu/kfd.h). native_gpu/nativeUpscaler.cpp fills it, before anything of the run is made. Any thread may call any of them; none waits,
// but for LentMemory's two.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/hud/rules.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/ledger/missingGuides.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/inFrame.h"

namespace Picture::Run {

struct Emulator {
	// ---- The loader ----
	std::string (*title_id)() = nullptr; // empty before the game's own description of itself has been read
	bool (*pro_mode)()        = nullptr; // Kyty plays a PS5 Pro
	// The render sizes that were written into the game's table of modes at this start, and as levels. `last_pass`, `start_plan`: Titles::LevelsWritten's.
	// Once the game's code is in place.
	struct ModeSizes {
		Titles::WrittenLevels levels;
		int                   width = 0, height = 0, cinematic_width = 0, cinematic_height = 0; // 0: the game's own
		bool                  live = false; // they can change in play
	};
	std::optional<ModeSizes> (*mode_sizes)(bool last_pass, bool start_plan) = nullptr; // none: the loader has not got there yet
	// The render size that the loader sets while the game runs, with whichever upscaler (loader/liveRenderScale.h): the one asked for last. {0, 0}: it sets none, or
	// not known. Null: none.
	Size (*live_render_size)() = nullptr;
	// PSSR on a base console, where the game never asks for it by itself: opened by the loader, for executables that it knows (loader/pssrUnlock.h).
	bool (*pssr_open)()                           = nullptr; // it is: BaseSession::on by itself, for what asks at each pass
	Adapters::Pssr::BaseSession (*pssr_session)() = nullptr; // and all there is to know of it: for one packet, not for each pass
	Size (*pssr_largest_render)()                 = nullptr; // that the game's own dynamic resolution allows now; {0, 0}: not known, or it has none
	bool (*pssr_undecided)()                      = nullptr; // it was asked for, and the game's code is not in place yet
	std::optional<bool> (*display_mirrored)()     = nullptr; // whether the game mirrors its picture on the way to the display, by its own setting. Null or none: the profile says it
	bool (*pssr_not_in_headset)()                 = nullptr; // the game shows its picture in a VR headset now, for which it makes no PSSR
	struct PssrRefusal {
		std::string why; // in the player's words; empty: there is none
		double      seconds = 0; // since when
	};
	PssrRefusal (*pssr_refused)() = nullptr; // what Kyty's PSSR library has refused the game on that way, as long as that stands
	// An engine whose bounds of its dynamic resolution the loader holds (loader/renderDrsBounds.h).
	void (*want_upsampling)(bool on) = nullptr; // its own TAA writes at the output's size
	bool (*writes_own_target)()      = nullptr; // it takes the height of "Upscale to" itself
	// The round of the jitters of the game's TAA, in frames (loader/taaJitterOrder.h): the game's own, 0 where Kyty does not change it; and another. `why`: for the log.
	uint32_t (*own_jitter_round)()                               = nullptr;
	void (*set_jitter_round)(Facts::JitterSteps, const std::string& why) = nullptr;
	// Whether one of Kyty's upscalers makes the picture, or is about to; else it is the game's own. The pattern of what fades in it and
	// the order of its noise follow (loader/fadePattern.h, loader/noiseOrder.h).
	void (*picture_by_kyty)(bool on) = nullptr;

	// ---- The presenter ----
	bool (*holds_game)()                               = nullptr; // "Pause in menu": the game is told now that a menu covers it (presentation/menuPause.h)
	int (*sharpen_step)()                              = nullptr; // the Sharpening row: -1 the game's, 0 off, 1 to 10
	void (*set_sharpen_step)(int step, bool upscaler)  = nullptr; // `upscaler`: that sharpens, and the filter after the picture is off
	uint32_t (*mako_variant)()                         = nullptr; // counts the changes of the row that says which MAKO FG runs
	uint32_t (*helix_size)()                           = nullptr; // ... of the one with the size of HelixSR's pictures
	FrameGen::Hud::Wish (*hud_moves)()                 = nullptr; // generated pictures have HUD elements go with the scene (framegen/hud/step.h); can change in play

	// ---- The translator and the memory ----
	void (*wake_held)()                   = nullptr; // look at the gates again (Upscale::FrameWorker::Hooks, as the next)
	bool (*graphics_waits_for)(int fence) = nullptr;
	Memory::LentMemory::Ops lend;
	Upscale::InFrame* (*qssr)(std::string title) = nullptr; // Sony's upscaler beside this title, made by this call and never freed. It may wait and read files

	// ---- The frame ledger (KYTY_FRAME_LEDGER, native_gpu/frameLedgerHooks.h) ----
	void (*call_began)(uint64_t packet)                             = nullptr; // the game's own upscaling begins here
	void (*output_written)(const uint32_t (&output)[8])             = nullptr; // the output image (its T#) of a PSSR packet
	void (*picture_made)(const Adapters::CapturedFrame& frame)      = nullptr; // into the frame's output
	NoGuides (*guides_missing)(bool wanted)                         = nullptr; // for some time; `wanted`: something takes guides now
	bool (*stamps)()                                                = nullptr; // frames are numbered in the picture, with a program of the control page
	void (*stamp_with)(const Gpu::ControlPage* page)                = nullptr; // null: there is none
};

} // namespace Picture::Run
