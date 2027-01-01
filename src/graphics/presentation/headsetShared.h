#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHARED_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHARED_H_

#include "graphics/presentation/headsetPresses.h"
#include "graphics/presentation/headsetShake.h"
#include "graphics/presentation/vrInput.h"
#include "graphics/presentation/vrMotion.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace Libs::Vr {

// What a headset says and what the title's pictures for it are drawn for, wherever it comes from: the source that has it writes this (headsetSource.h), and
// vrInput.h reads it.
struct HeadsetShared {
	std::atomic_bool running {false}; // there is one

	std::mutex        input_mutex; // for all until the blank line
	VrControllerInput input[2];
	std::string       hands_kind; // which controllers they are, as OpenXR calls them; empty: not known
	VrPose            head;
	HeadReading       last_read;
	VrGaze            gaze;
	VrOptics          optics;
	VrPose            origin_in_stage;
	uint64_t          state    = 0; // its number for `head`
	uint64_t          state_ms = 0; // when its last word came (HeadsetNowMs)
	bool              worn     = false; // as it says (HeadsetFacts::says_worn)
	HandsComeBack     come_back;        // new when it goes
	HeadsetClock      clock;
	HeadsetMotion     motion; // of head and input. Each source steps it
	HeadsetShake      shake;
	uint32_t          recentred = 0; // so often did the player ask for it
	uint32_t          heard     = 0; // which press or move is the last in `input`, by any number of the source's; 0: it does not count them
	uint32_t          read      = 0; // and in what the title has read,
	uint64_t          read_us   = 0; // then (steady_clock)

	// GPU thread: the reading and the field of view the next picture was drawn for (PictureHead).
	std::optional<HeadReading>                picture_head;
	std::optional<FieldOfView>                picture_drawn;
	std::shared_ptr<const Hmd2::SpreadTables> picture_tables;
};
[[nodiscard]] HeadsetShared& Shared();
[[nodiscard]] uint64_t       HeadsetNowMs();

// What a picture was drawn for.
struct DrawnFor {
	HeadReading                               reading;
	std::shared_ptr<const Hmd2::SpreadTables> tables; // of eyes that are squeezed (HeadsetFacts::spreads_out)
};

// Writes the headset's lenses down when they changed, for a title that asks for them before a headset is there. One thread at a time.
void KeepLenses();

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHARED_H_
