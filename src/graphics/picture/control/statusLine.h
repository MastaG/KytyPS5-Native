// The two lines above the Home menu's Graphics rows: what runs, and what Kyty adds to the game's memory.
#pragma once
#include "graphics/picture/control/imageOptions.h"

#include <string>

namespace Picture::Control {

// The height that the game renders at, of what runs (`s`). 0: not known, and nothing is said of it.
int RenderHeight(const TitleCaps& caps, const ImageSettings& s);

// "1350p (75 %) → HLX FSR 4.1.2 Lite → 4K · FG off · cap 60 fps". `s` and `plan` are the running ones; plan.fallbacks replaces the
// upscaler and the frame generation where another one runs.
std::string StatusLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp);
// Its first part alone, for the performance overlay: "1440p (67 %) → HLX FSR 4.1.2 Lite → 2160p".
std::string PictureLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s);
// The same for the menu, whose rows below it have the rest: one line of it, whatever is chosen (kHeaderChars). "... → 2160p · FG 2x".
std::string HeaderLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s);
constexpr int kHeaderChars = 78; // what fits beside the menu's margins in its small type
// An upscaler's name with the title's own said by what it is, "TAA (game)", where that is known; every other one as it is.
std::string UpscalerNamed(std::string name, const TitleCaps& caps);
// What the game's own upscaler had and wrote last, in lines; 0: not known.
struct OwnMade {
	int render = 0, output = 0;
};
// Whether it leaves the size as it is, and a later pass of the game stretches the picture to the `screen`'s lines. `by_profile`: the word for it until it has run.
bool OwnStretches(const OwnMade& own, bool by_profile, int screen);
// The height that is written now, for the running plan's output_h: what an upscaler of Kyty's has made last, else what there is to go by before that.
struct OutputFacts {
	bool screen_1080   = false; // the game was told of a 1080p screen at its start
	bool stands_in     = false; // the game's own upscaler or plain scaling runs in place of Kyty's
	int  made          = 0;     // the last picture of Kyty's upscaler; 0: none yet
	bool engine_writes = false; // the engine takes the height of "Upscale to" itself
	bool unused        = false; // "Upscale to" changes nothing in this start
	OwnMade own {};
};
int OutputNow(const Plan& run, const ImageSettings& s, const OutputFacts& facts);
// "Memory ███████░░░ Kyty 1106 MB · 310 MB left → 120 MB left": now, and with the staged choice (`staged`, may be null). What each part takes
// is in its row's text.
// "" when nobody knows what there is.
std::string MemoryLine(const Plan& now, const Plan* staged);

} // namespace Picture::Control
