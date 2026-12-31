#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSOURCE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSOURCE_H_

#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/presenter.h"
#include "libs/farPad.h"

#include <memory>
#include <string>

namespace Libs::Vr {

class HeadsetOverlay;

// Where headsets come from. The sources stand side by side and know nothing of each other:
//   an app of KytyLink's (link/headset.cpp), a runtime of OpenXR's on this machine (openxrHeadset.cpp), the headset app before KytyLink (headsetAppLink.cpp).
// One that has a headset says so with HeadsetCame, writes what the headset says into Shared() for as long as it is there, and is handed the title's pictures.
// What stands above (headset.h, vrInput.h) learns that there is a headset and what it can do, and not from where. A source is never freed: the title's threads
// may still be in one of these calls when it ends, and each of them has to do nothing then.
class HeadsetSource {
public:
	virtual ~HeadsetSource() = default;

	// GPU thread, while the headset is this one's: the title's next picture, in transfer-source layout. Both eyes side by side, or (`flat`) one picture for both,
	// which hangs in front of the head; null: black.
	virtual void Picture(Graphics::CommandBuffer& command, Graphics::Presenter::Frame* frame, bool flat, const DrawnFor& drawn) = 0;
	// The title has left the headset: there is nothing to show until the next picture.
	virtual void NoPictures() {}
	// The controllers shake otherwise (ControllersShake). Any thread; may not wait.
	virtual void Shaken() {}
	// The player wants to look straight ahead from where the head is now, and has said so in the title. True: the headset's center goes there, and HeadsetShared::recentred
	// goes up when it has. Any thread; may not wait.
	virtual bool Recentre() { return false; }
	// Present thread: where Kyty's overlay goes for this headset. Null: nowhere.
	virtual std::shared_ptr<HeadsetOverlay> Overlay() { return nullptr; }
	// Window thread: FarPad::MayLeave of its controllers.
	[[nodiscard]] virtual bool MayLeave() { return true; }
	// FarPad's, of its controllers.
	[[nodiscard]] virtual Controller::FarPad::Choice Chosen() { return {}; }
	virtual void                                     NoPlace() {}
};

struct HeadsetFacts {
	std::string  name; // for the menu
	vk::Extent2D eye;  // the size of an eye's picture that it asks for; zero: whatever the title has
	bool         says_worn   = false; // it says whether it is worn (HeadsetShared::worn, state_ms), and is taken off when it says nothing for a second. Else it is worn
	bool         vibrates    = false; // its controllers can be made to shake
	bool         spreads_out = false; // it takes a title's foveated eyes as they were drawn, and their tables
};

// The source has a headset. A title knows one: the first that came has the place. False: another one has it, and nothing of this one's counts; it may ask again
// and again, and has the place when that is gone. Any thread.
bool HeadsetCame(HeadsetSource& source, const HeadsetFacts& facts);
// It has gone, or the source ends. For the title it was unplugged.
void HeadsetGone(HeadsetSource& source);
// It has the place, and the headset is on the player's head, whatever the title knows of it.
[[nodiscard]] bool HeadsetWorn(const HeadsetSource& source);
// How its controllers are to shake now.
[[nodiscard]] HeadsetShake::Hands ControllersShake(const HeadsetSource& source);
// HeadsetSource::MayLeave of the one that has the place.
[[nodiscard]] bool HeadsetMayLeave();
[[nodiscard]] Controller::FarPad::Choice HeadsetChosen();
void                                     HeadsetNoPlace();

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSOURCE_H_
