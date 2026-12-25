// A vblank of the title's at a fixed refresh rate, as the pictures of frame generation see it (Presenter::FixedRefresh).
#pragma once

namespace Libs::VideoOut {

struct FixedVblank {
	double refreshes = 1; // of the display until the next one; no whole number only with a `refresh`
	double lead      = 0; // seconds that this one comes before one of the display's; 0: not known
	double shortest  = 0; // Vrr::Timing::min_frame
	double refresh   = 0; // seconds between the display's vblanks where they are not the title's, nor whole parts of them (60 on 90 or 144 Hz); else 0
};

} // namespace Libs::VideoOut
