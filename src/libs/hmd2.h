#ifndef EMULATOR_SRC_LIBS_HMD2_H_
#define EMULATOR_SRC_LIBS_HMD2_H_

#include <atomic>
#include <cstdint>

namespace Libs::Vr {
struct HeadReading;
} // namespace Libs::Vr

namespace Libs::Hmd2 {

inline constexpr uint32_t PANEL_WIDTH  = 4000;
inline constexpr uint32_t PANEL_HEIGHT = 2040;
inline constexpr uint64_t OUTPUT_MODE_89_91HZ  = 0x2000c;
inline constexpr uint64_t OUTPUT_MODE_119_88HZ = 0x2000f;
inline constexpr int32_t ERROR_REPROJECTION_NOT_INITIALIZED = -1972240373; // 0x8a72000b

// Virtual ER15 field of view per eye: 55/42.5/51.2/51.2 degrees. "Out" is the temporal side and
// "in" the nasal side. These tangents describe that geometry, not bit-exact firmware output.
inline constexpr float FOV_TAN_OUT    = 1.4281480312f;
inline constexpr float FOV_TAN_IN     = 0.9163311720f;
inline constexpr float FOV_TAN_TOP    = 1.2437491417f;
inline constexpr float FOV_TAN_BOTTOM = 1.2437491417f;

// Each eye sits half the lens separation to the side of the head.
inline constexpr uint8_t LENS_SEPARATION_MM = 63;
inline constexpr float   EYE_OFFSET_M       = LENS_SEPARATION_MM / 2000.0f;

inline constexpr uint32_t REPROJECTION_TIMING_US = 3000; // until the title says another

struct ReprojectionState {
	std::atomic<uint64_t> output_mode {0};
	std::atomic<uint32_t> timing_us {REPROJECTION_TIMING_US};
};

[[nodiscard]] ReprojectionState* GetReprojectionState();
// Between sceHmd2ReprojectionEnableVrMode and DisableVrMode: only then does the headset's port take the TV's place.
[[nodiscard]] bool InVrMode();

struct SceFVector3 {
	float x;
	float y;
	float z;
};

struct ReprojectionPicture; // libs/hmd2Picture.h

// The headset video-out port registers SceHmd2ReprojectionBuffer objects: the picture of their first layer, shown by a
// flip the title gives no picture of its own, and the textures of the others.
[[nodiscard]] bool GetRegisteredPicture(const void* reprojection_buffer, ReprojectionPicture& out);
// At the flip, when the picture is drawn: the picture the title gave for it with sceHmd2ReprojectionSetParamWithBuffer, once, else the one its
// buffer was registered with, for the head and field of view of sceHmd2ReprojectionSetParam and with the layers over it that that names. Its
// `count` is 0 when it cannot be shown.
[[nodiscard]] ReprojectionPicture TakeFlipPicture(int32_t index, int64_t flip_arg, const ReprojectionPicture& registered);
// The head the tracker told a title for the picture of `flip_arg` (sceVrTracker2GetResult). `to_come`: asked for a time still to come; one
// for a time that has passed does not take the place of that, unless that is so old that it was for another picture.
void KeepHead(int64_t flip_arg, const Vr::HeadReading& head, bool to_come);
// KYTY_VR_TRACE=1: one line for each call that belongs to a picture, the first 400 of a run after the first 3D one.
void TraceFrame(const char* what, int64_t flip_arg, uint64_t value = 0);
// The headset port was closed: the pictures of flips that never came are dropped.
void DropFlipPictures();

} // namespace Libs::Hmd2

#endif // EMULATOR_SRC_LIBS_HMD2_H_
