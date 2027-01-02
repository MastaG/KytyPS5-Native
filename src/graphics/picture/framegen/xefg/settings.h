#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/mako/settings.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace Picture::FrameGen::Xefg {

struct Settings {
	std::string       folder;
	Mako::HudSettings hud;
	bool              hud_moves = false;
	bool              own_queue = false;
	Size              screen {};
};

constexpr Size ShownSize(Size frame, Size screen) {
	if (screen.w == 0 || screen.h == 0 || frame.w == 0 || frame.h == 0) return frame;
	const uint64_t fw = frame.w, fh = frame.h;
	Size           shown = screen;
	if (fw * shown.h > fh * shown.w) {
		shown.h = std::max<uint32_t>(1, static_cast<uint32_t>(fh * shown.w / fw));
	} else {
		shown.w = std::max<uint32_t>(1, static_cast<uint32_t>(fw * shown.h / fh));
	}
	return shown.w >= frame.w || shown.h >= frame.h || shown.w < 64 || shown.h < 64 ? frame : shown;
}

} // namespace Picture::FrameGen::Xefg
