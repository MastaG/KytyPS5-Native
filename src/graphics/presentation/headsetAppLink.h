#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETAPPLINK_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETAPPLINK_H_

#include "graphics/presentation/linkStatus.h"

namespace Libs::Graphics {
struct GraphicContext;
} // namespace Libs::Graphics

// The headset app before KytyLink (headsetLink.h, tools/headset-app), as a source of headsets (headsetSource.h). It goes when KytyLink's app has a headset's
// face: this file, headsetLinkHost.*, headsetLink.h, linkStatus.h's LinkPort, and the lines in headset.cpp that name it.
namespace Libs::Vr::AppLink {

[[nodiscard]] bool Asked(); // KYTY_VR_LINK, and KytyLink is off
void               SayLeftOut(); // in the log, when both are asked for
void               Start(Graphics::GraphicContext& graphics);
void               Stop();
[[nodiscard]] LinkStatus Status(); // for the menu

} // namespace Libs::Vr::AppLink

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETAPPLINK_H_
