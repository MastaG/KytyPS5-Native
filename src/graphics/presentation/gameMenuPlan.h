#pragma once

namespace Libs::Graphics {

// Start before VideoOut; close admission and join before graphics, guest mappings or statics go away.
void StartGameMenuPlan() noexcept;
void StopGameMenuPlan() noexcept;

} // namespace Libs::Graphics
