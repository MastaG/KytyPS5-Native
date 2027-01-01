// One game's run through graphics/picture/: the objects of run/, each made with references to those before it, in this order. There is one for the process,
// made while it starts, by native_gpu/nativeUpscaler.cpp, which answers the emulator with it.
//
// It is never destroyed: threads of its own go on until the process has gone (the session's start, the frame worker, frame generation's stage, buffers that
// are made late). Upscaler::AskStop is the only orderly stop.
//
// Three objects tell one that is made after them: what they are given for it is not called before all are there, because no thread runs until then.
#pragma once

#include "graphics/picture/run/changes.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/flipPairing.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/hudPicture.h"
#include "graphics/picture/run/menuRoom.h"
#include "graphics/picture/run/notices.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/toneRoute.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

struct GameRun {
	explicit GameRun(const Emulator& emulator);
	~GameRun() = delete;

	Title       title;
	Choices     choices;
	OwnPage     page;
	ToneRoute   tone;
	Guides      guides;
	HudPicture  hud;
	Upscaler    upscaler;
	Frames      frames;
	FlipPairing flips;
	Changes     changes;
	Notices     notices;
	MenuRoom    menu_room;
};

} // namespace Picture::Run
