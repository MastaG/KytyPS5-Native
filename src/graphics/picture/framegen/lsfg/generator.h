// LSFG 3, the frame generation of Lossless Scaling, as a generator: a frame halfway between every two of the game's, from their pictures alone. So it needs no
// profile of the title. Where that names a picture without the HUD, it takes that, and the HUD stays still. To the presenter it is what MAKO FG's own program
// is, two sources, an output and a timeline that are shared with another device, so it has the same interface (mako/generator.h).
#pragma once
#include "graphics/picture/framegen/lsfg/backend.h"
#include "graphics/picture/framegen/lsfg/settings.h"
#include "graphics/picture/framegen/mako/generator.h"

#include <memory>

namespace Picture::FrameGen::Lsfg {

// The library is loaded and the model read as an errand, and so is what goes by the frames' size, with the first of them. `unusable`: told of every frame that
// it can make nothing from. `api`: in place of the library (a test).
[[nodiscard]] std::unique_ptr<Mako::Generator> Make(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands,
                                                    const GuideSource& guides, TellUnusable unusable, Settings settings, const Api* api = nullptr);

} // namespace Picture::FrameGen::Lsfg
