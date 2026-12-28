#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHARED_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHARED_H_

#include "graphics/presentation/headsetPresses.h"
#include "graphics/presentation/headsetShake.h"
#include "graphics/presentation/vrInput.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace Libs::Vr {

// What a headset says and what the title's pictures for it are drawn for, whichever way the headset is there: through a runtime on this machine
// (openxrHeadset.cpp) or as an app's (link/headset.cpp). vrInput.h reads it.
struct HeadsetShared {
	std::atomic_bool running {false}; // there is one

	std::mutex        input_mutex; // for all until the blank line
	VrControllerInput input[2];
	VrPose            head;
	HeadReading       last_read;
	VrGaze            gaze;
	VrOptics          optics;
	VrPose            origin_in_stage;
	uint64_t          state    = 0; // an app's number for `head`
	uint64_t          state_ms = 0; // when an app's last word came (HeadsetNowMs)
	bool              worn     = false; // as an app says
	HandsComeBack     come_back;        // new when the app goes
	HeadsetClock      clock;
	HeadsetShake      shake;
	uint32_t          recentred = 0; // so often did the player ask for it

	// GPU thread: the reading and the field of view the next picture was drawn for (OpenXrPictureHead).
	std::optional<HeadReading>                picture_head;
	std::optional<FieldOfView>                picture_drawn;
	std::shared_ptr<const Hmd2::SpreadTables> picture_tables;
};
[[nodiscard]] HeadsetShared& Shared();
[[nodiscard]] uint64_t       HeadsetNowMs();
// It is on the player's head, as far as its app says, whatever the title knows of it.
[[nodiscard]] bool HeadsetWorn();

// GPU thread: what the picture that is queued now was drawn for. The next one has to say its own.
struct DrawnFor {
	HeadReading                               reading;
	std::shared_ptr<const Hmd2::SpreadTables> tables;
};
[[nodiscard]] DrawnFor TakeDrawnFor();

// The headset's controllers in Kyty's menu and dialogs: at each word of an app, and while none comes, so that nothing stays pressed.
void FeedHeadsetMenu();
// How the headset's controllers shake now.
[[nodiscard]] HeadsetShake::Hands ControllersShake();
// Writes the headset's lenses down when they changed, for a title that asks for them before a headset is there. The app's thread alone.
void KeepLenses();

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHARED_H_
