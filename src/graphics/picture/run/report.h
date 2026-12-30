// A row of the menu that does not run as asked, into Control's store (control/fallbackStore.h); nothing: it does.
#pragma once

#include <optional>

#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/upscalerStatus.h"

namespace Picture::Run {

inline void Report(const char* row, const std::optional<Control::Shortfall>& s) {
	if (s) {
		Control::ReportFallback(row, s->asked, s->running, s->why, s->waits, s->keeps);
	} else {
		Control::ClearFallback(row);
	}
}

} // namespace Picture::Run
