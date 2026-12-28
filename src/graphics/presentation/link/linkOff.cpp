// For a build without KytyLink's library (CMakeLists.txt, KYTY_KYTYLINK).
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/linkedDevices.h"

namespace Libs::Link {

bool On() { return false; }
void Start(Graphics::GraphicContext&) {}
void Stop() {}
bool StopWithin(int, bool) { return true; }
Vr::LinkStatus Status() { return {}; }
void Screen(Graphics::CommandBuffer&, Graphics::CommandScheduler&, Graphics::Presenter::Frame&, const Graphics::Presenter::Layer&) {}
bool TakesScreen() { return false; }
bool AsksForScreen() { return false; }
void Eyes(Graphics::CommandBuffer&, Graphics::Presenter::Frame*, bool) {}
void NoEyes() {}
void Shaken() {}
std::vector<LinkedDevice> LinkedDevices() { return {}; }
bool Unpair(const std::string&) { return false; }
std::shared_ptr<Vr::HeadsetOverlay> Overlay() { return nullptr; }

} // namespace Libs::Link
