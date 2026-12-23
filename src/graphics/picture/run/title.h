// What is known of the running executable: its profile, what this start wrote into it, the calibration of a TAA that nobody has studied, and the
// check of the first frames that the input is what the profile says.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/startPlan.h"

namespace NativeUpscaler {

namespace Calibration = Picture::Adapters::Calibration;

const TitleProfile& Prof();
const Titles::StartPlan& Plan();
bool GuestProcMemWhenBusy();
Titles::WrittenSize& Written();
bool StartupSized();
Titles::Sizing Sizing();
bool CompositeHdr();
Picture::Facts::LastPassShader LastPassScene();
Calibration::Calibrator& TheCalibration();
void ReadCalibration();
bool Calibrating(); // (the title's TAA is still being measured: nothing is upscaled or made between)
bool CalibratedExposure();
bool CalibratedHlxFlags(uint32_t* flags); // (false: nothing has been measured)
void CheckTitle();
void FrameGenWhenSlow(FrameGenMode fg, const std::atomic<int>& frames); // (KYTY_FRAMEGEN=auto. It waits: for a thread of its own)
void InputProven(); // (an event of the live check, as the next)
void InputNotReadable();
bool RuntimeVerified();
bool UpscalerAhead(); // (its start is ahead or under way: frame generation waits)
bool InputUnusable(); // (no frame of this game's, or of this scene's, can be read)
void NoteFailure(bool mismatch, std::string why);
void NoteInvocation(const Snapshot& s);

} // namespace NativeUpscaler
