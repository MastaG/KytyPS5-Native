// What is known of the running executable: its profile, what this start wrote into it, the calibration of a TAA that nobody has studied, and the
// check of the first frames that the input is what the profile says.
#pragma once

#include <cstdint>
#include <string>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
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
Pssr::Mode PssrMode();
bool PssrSession(); // (the game's PSSR packets are its way to the upscaler)
const Picture::Facts::ExactInputs* ExactInputsHere(); // (null: nothing is known, or the switch is off)
void KeepCheckResult();
void InputNotReadable(); // (an event of the live check)
bool RuntimeVerified();
void NoteFailure(bool mismatch, std::string why);
void NoteInvocation(const Snapshot& s);

} // namespace NativeUpscaler
