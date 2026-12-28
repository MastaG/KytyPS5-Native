#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SECRET_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SECRET_H_

#include "transport/keys.h"

#include <string>

namespace Libs::Link {

// The secret that lets an app in, until there is pairing: `folder`/secret, which the other device needs a copy of. The folder and the file are made when they are
// not there, with rights for the user alone; one that others can read is refused. False: `why` says it, for a log and the menu.
bool ReadOrMakeSecret(const std::string& folder, KytyLink::SessionSecret& secret, std::string& why);

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SECRET_H_
