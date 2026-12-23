// Frame generation as the presenter sees it: which one is selected and whether it may run now. FSR 3's is picture/framegen/fsr3, MAKO FG's
// makoFrameGen.h.
#pragma once

#include "graphics/picture/framegen/fsr3/generator.h"

namespace Libs::Graphics::FrameGen {

// The in-game setting is on (NativeUpscaler::FrameGen; KYTY_FRAMEGEN=fsr3). Any thread.
[[nodiscard]] bool Enabled();
// The dynamic mode is selected (frames only for the vblanks the title misses). Any thread.
[[nodiscard]] bool Dynamic();
// MAKO FG is selected (makoFrameGen.h) instead of FSR 3. Any thread.
[[nodiscard]] bool Mako();
// The setting is on and frame generation is not paused for lack of memory (checked every 250 ms).
// Presenter thread only.
[[nodiscard]] bool Active();

using Picture::FrameGen::Fsr3::Generator;
using Picture::FrameGen::Fsr3::Target;
// FSR 3's generator, with this process's switches (KYTY_FRAMEGEN_*) and the running game's guides. One at a time; presenter thread.
[[nodiscard]] std::unique_ptr<Generator> NewGenerator(GraphicContext& graphics);

} // namespace Libs::Graphics::FrameGen
