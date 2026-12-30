#pragma once

#include "graphics/presentation/overlayRules.h"

#include <optional>

namespace Libs::Graphics {

// The temperatures at which the governor of this board's GPU clock (cyan-skillfish-governor, on the system's D-Bus) takes clock away and gives it back. Nothing: it does
// not run, or cannot be asked. Waits up to half a second for each of three answers.
[[nodiscard]] std::optional<OverlayRules::Heat::Limits> AskGovernor();

} // namespace Libs::Graphics
