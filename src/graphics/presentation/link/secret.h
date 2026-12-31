#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SECRET_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SECRET_H_

#include "graphics/presentation/link/settings.h"
#include "transport/keys.h"

#include <string>

namespace Libs::Link {

// The other way in, for tests: a secret that both ends have a copy of. In the file that KYTY_KYTYLINK_SECRET names, else in `folder`/secret when somebody has put one
// there; Kyty makes none. True without a secret: there is none, and only paired devices get in. False: there is one, or there should be, and it is of no use; `why` says
// it, for a log.
bool ReadSecret(const Settings& settings, KytyLink::SessionSecret& secret, std::string& why);

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SECRET_H_
