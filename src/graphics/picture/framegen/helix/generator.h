// HelixSR's frame generation (its nvngx_dlssg.dll, from the release that HLX FSR 4 and HLX DLSS come from) as a generator with MAKO FG's interface: 2x only, for
// titles whose profile gives depth and motion. The library makes its picture at half the frame's width and height and enlarges it.
#pragma once
#include "graphics/picture/framegen/helix/settings.h"
#include "graphics/picture/framegen/mako/generator.h"

namespace Picture::FrameGen::Helix {

[[nodiscard]] std::unique_ptr<Mako::Generator> MakeGenerator(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands,
                                                             const GuideSource& guides, void (*works)(), Settings settings);

} // namespace Picture::FrameGen::Helix
