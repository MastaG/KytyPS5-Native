// Kyty's own FSR 3.1 upscaler, one connection long. README.md has the parts.
#pragma once
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/fsr31/settings.h"

namespace Picture::Upscale::Fsr31 {

// Serves one connection: makes its device when the layout arrives and its FSR 3.1 context at the first frame, which is Kyty's trial. Returns when Kyty has closed its
// end or a frame has failed, with all of it released; only from a GPU that hangs nothing comes back, which the log says. One line there per event.
void Serve(OwnedFd socket, const Settings& settings);

} // namespace Picture::Upscale::Fsr31
