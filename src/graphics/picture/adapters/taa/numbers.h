// The numbers of one run of a TAA, read where the title's profile or its calibration says.
#pragma once
#include <cstdint>
#include <optional>

#include "graphics/picture/adapters/calibration/findings.h"
#include "graphics/picture/adapters/taa/jitter.h"
#include "graphics/picture/adapters/taa/run.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/upscale/convention.h"

namespace Picture::Adapters::Taa {
using Facts = NativeUpscaler::Profiles::TitleProfile;

// The size the TAA says it works at: with dynamic resolution a part of `image`. The image's own size when it says none, or none that fits.
Size ReadSize(const Facts&, const UserData&, const Gpu::Path&, Size image);

// What the TAA multiplies its result with; 1 when the profile names nothing or it cannot be read.
float ReadOutputScale(const Facts&, const UserData&);
float ReadOutputScale(const Calibration::Findings&, const UserData&);

// The jitter as the constants hold it. By the profile, 0 when it cannot be read; by a calibration, nothing.
Jitter                ReadJitter(const Facts&, const UserData&);
std::optional<Jitter> ReadJitter(const Calibration::Findings&, const UserData&);

// ... and in render pixels. `measured_at`: the render size at which a jitter measured in the picture had its scale; the constant is in clip
// space, so the scale grows with the size.
Jitter InPixels(const Facts&, Jitter, Size render);
Jitter InPixels(const Calibration::Findings&, Jitter, Size render, Size measured_at);

// The camera from the projection matrix whose third row the jitter sits in, when the calibration has found it in such a place.
bool                                 JitterIsInMatrix(const Calibration::Findings&);
std::optional<Upscale::CameraPlanes> ReadCamera(const Calibration::Findings&, const UserData&, Size render);
inline constexpr uint32_t            kMatrixAt = 16; // the matrix's first dword in that block

} // namespace Picture::Adapters::Taa
