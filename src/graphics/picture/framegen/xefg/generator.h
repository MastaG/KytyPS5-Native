#pragma once
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/picture/framegen/xefg/settings.h"

#include <memory>

namespace Picture::FrameGen::Xefg {

[[nodiscard]] std::unique_ptr<Mako::Generator> Make(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands,
                                                    const GuideSource& guides, TellUnusable unusable, Settings settings);

} // namespace Picture::FrameGen::Xefg
