#ifndef EMULATOR_SRC_LIBS_AUDIOPROPAGATION_H_
#define EMULATOR_SRC_LIBS_AUDIOPROPAGATION_H_

#include <cstddef>
#include <cstdint>

// libSceAudioPropagation renders a game's propagation paths (source -> reflection points -> listener) into an
// ambisonic bus. The game finds the paths itself (Saros traces them on the GPU) and hands each one over per audio
// block; the library delays, attenuates and encodes them by direction of arrival.
//
// Layouts read from Saros' (PPSA07631) call sites, fn 0x32954d0 of the user's eboot; fields not understood are named
// unknown_*. Positions are listener-relative: the listener is the path's last point, at the origin. The game hands
// its own vector (a, b, c) over as (b, c, a) in the position attribute and in the reflection points; the first path
// point carries (a, b, c) unchanged, so it is not used here (the source's position attribute is).
//
// What is not known yet, and assumed here (to settle with tools/ap-probe on the box): 48 kHz; meters; the output is
// planar and contiguous from RenderInfo::output; the library adds into the bus (Saros' own direct-path encoder writes
// into the same bus just before); materials are not decoded, so every reflection has the same loss.
//
// On for every game that uses the library, as on the PS5, where it is part of the system software; there is no menu
// row or level. KYTY_AUDIO_PROPAGATION=0 (environment or the live file) turns it off, for diagnosis only.
// KYTY_AUDIO_PROPAGATION_REFLECT (percent, 60) is the gain per reflection, KYTY_AUDIO_PROPAGATION_LOG=1 writes the first layouts seen and a line every ~10 s to
// live.log.

namespace Libs::Audio::Propagation {

constexpr uint32_t kDescPath   = 0x010107d3;
constexpr uint32_t kDescPoint  = 0x010107d2;
constexpr uint32_t kDescRender = 0x010107d6;

struct Descriptor {
	uint32_t id;
	uint32_t pad;
	uint64_t size;
};

struct PathPoint {
	Descriptor desc;     // kDescPoint, 0x30
	uint64_t   material; // 0 on the source and listener points; a per-path value on reflection points (not decoded)
	float      gain;     // 1.0 in Saros
	float      position[3];
	uint32_t   unknown_28; // 0 in Saros
	uint32_t   pad;
};

struct Path {
	Descriptor desc; // kDescPath, 0xE0
	PathPoint  points[4];
	uint32_t   num_points; // 0 (path off), 3 (one reflection) or 4 (two) in Saros
	uint32_t   unknown_d4; // 1 when Saros turns the path off
	uint32_t   unknown_d8;
	uint32_t   pad;
};

constexpr uint32_t kAttrPosition    = 0; // float[4]
constexpr uint32_t kAttrOrientation = 2; // quaternion, not used here
constexpr uint32_t kAttrCone        = 3; // {1, 0, 1, 360} in Saros, not used here
constexpr uint32_t kAttrInput       = 4; // InputSamples

struct Attribute {
	uint32_t    id;
	uint32_t    pad;
	const void* data;
	uint64_t    size;
	uint32_t    unknown_18;
	uint32_t    pad2;
};

struct InputSamples {
	const float* samples; // mono
	uint32_t     bytes;
	uint32_t     unknown_0c;
	uint32_t     unknown_10;
	uint32_t     pad;
};

struct RenderInfo {
	Descriptor desc; // kDescRender, 0x30
	uint64_t   source;
	float*     output;       // channel c at output + c * frames
	uint64_t   output_bytes; // channels * frames * 4
	uint32_t   format;       // 1, 2, 6 or 7 from the bus's layout in Saros; not interpreted
	uint32_t   unknown_2c;
};

static_assert(sizeof(PathPoint) == 0x30 && offsetof(PathPoint, material) == 0x10 && offsetof(PathPoint, gain) == 0x18 &&
              offsetof(PathPoint, position) == 0x1c);
static_assert(sizeof(Path) == 0xE0 && offsetof(Path, num_points) == 0xD0);
static_assert(sizeof(Attribute) == 0x20 && offsetof(Attribute, data) == 0x08 && offsetof(Attribute, size) == 0x10);
static_assert(sizeof(InputSamples) == 0x18 && offsetof(InputSamples, bytes) == 0x08);
static_assert(sizeof(RenderInfo) == 0x30 && offsetof(RenderInfo, source) == 0x10 && offsetof(RenderInfo, output) == 0x18 &&
              offsetof(RenderInfo, output_bytes) == 0x20 && offsetof(RenderInfo, format) == 0x28);

bool Enabled();

// The handle SourceGetAudioPath gives out for path `index` of `source`; SourceSetAudioPath takes it back.
uint64_t PathHandle(uint64_t source, uint32_t index);

void SourceDestroy(uint64_t source);
void SourceSetAttributes(uint64_t source, const Attribute* attributes, uint32_t num);
void SourceSetAudioPath(uint64_t path_handle, const Path* path, float gain);
void SourceRender(const RenderInfo* infos, uint32_t num);

// First-order encoding as Saros' own direct-path encoder does it (0x3297284..0x3297540): channel order W, then
// -cos(az)cos(el), sin(el), sin(az)cos(el), all scaled by 1/sqrt(2); az = atan2(y, x); el = z/|d| * pi/2 (linear,
// not asin), clamped.
void EncodeFirstOrder(const float direction[3], float out[4]);

// Tests: forget every source; pick the AVX2 loop (when built with it) or the plain one, and whether sources whose input
// has been zero for longer than any delay are skipped (both on in the emulator).
void ResetForTests();
void SetFastPathsForTests(bool simd, bool skip_quiet);
bool HasSimdForTests();

} // namespace Libs::Audio::Propagation

#endif /* EMULATOR_SRC_LIBS_AUDIOPROPAGATION_H_ */
