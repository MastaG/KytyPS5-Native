// The plan as JSON: the file through which the Decky plugin's game page shows the same rows, reasons and status as the Home menu.
#pragma once
#include "graphics/picture/control/imageOptions.h"

#include <string>

namespace Picture::Control {

// `written`: the time to put in it. `status`: the status line to write, else StatusLine of the arguments.
std::string PlanJson(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp, long long written,
                     const std::string* status = nullptr);

} // namespace Picture::Control
