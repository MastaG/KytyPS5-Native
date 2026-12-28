#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DEVICES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DEVICES_H_

#include "graphics/presentation/link/linkedDevices.h"
#include "session/hostPairing.h"

#include <span>
#include <string>
#include <vector>

namespace Libs::Link {

// The library's list as the menu shows it. `by_secret`: the name of a device that is there without being paired; empty: there is none.
[[nodiscard]] std::vector<LinkedDevice> ListOf(std::span<const KytyLink::PairedDevice> devices, const std::string& by_secret, uint64_t now_s);

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DEVICES_H_
