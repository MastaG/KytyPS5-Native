// HelixSR's frame generation (its nvngx_dlssg.dll, from the release that HLX FSR 4 and HLX DLSS come from) as a generator with MAKO FG's interface: 2x only, for
// titles whose profile gives depth and motion. A trial: KYTY_FRAMEGEN_HELIXSR=1 puts it in the place of FSR 3's 2x (control/helixSwitches.h).
#pragma once
#include "graphics/picture/framegen/helix/settings.h"
#include "graphics/picture/framegen/mako/generator.h"

namespace Picture::FrameGen::Helix {

[[nodiscard]] std::unique_ptr<Mako::Generator> MakeGenerator(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands,
                                                             const GuideSource& guides, void (*works)(), Settings settings);

} // namespace Picture::FrameGen::Helix
