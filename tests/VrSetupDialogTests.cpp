// The dialog that sets the headset up (sceVrSetupDialog): over as soon as it opens, done with a headset and cancelled without one.
#include "graphics/presentation/vrInput.h"
#include "libs/dialog.h"
#include "libs/saveDataInfo.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace Loader::Timer {
double GetTimeMs() {
	return 0.0;
}
} // namespace Loader::Timer
namespace Libs::SaveData {
bool DescribeSave(int32_t, std::string_view, std::string_view, SaveInfo*) {
	return false;
}
} // namespace Libs::SaveData
namespace Libs::Vr {
namespace {
HeadsetState g_state = HeadsetState::Absent;
} // namespace
HeadsetState OpenXrHeadsetState() {
	return g_state;
}
} // namespace Libs::Vr

namespace {
using namespace Libs::Dialog::VrSetupDialog;
using Libs::Vr::HeadsetState;
constexpr int NOT_INITIALIZED = static_cast<int>(0x8a7c0001u), ALREADY = static_cast<int>(0x8a7c0002u), PARAM_INVALID = static_cast<int>(0x8a7c0003u),
              INVALID_STATE = static_cast<int>(0x8a7c0005u);

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "VrSetupDialogTests: %s\n", text);
		std::abort();
	}
}

// PPSA01556 before it goes into VR, call by call; false: it stays on the TV. It polls without an end: a dialog that never ends hangs it.
bool TitleGoesIntoVr() {
	if (VrSetupDialogInitialize() != 0) {
		return false;
	}
	std::array<uint64_t, 7> param {0x38};
	if (VrSetupDialogOpen(param.data()) != 0) {
		VrSetupDialogTerminate();
		return false;
	}
	for (int polls = 0; VrSetupDialogUpdateStatus() != 3; polls++) {
		Check(polls < 10, "the title polls for good");
	}
	std::array<int32_t, 8> result;
	result.fill(-1);
	const int error = VrSetupDialogGetResult(result.data());
	Check(result[1] == -1, "more than the result's first word was written");
	VrSetupDialogTerminate();
	return (error | result[0]) == 0;
}
} // namespace

int main() {
	std::array<uint64_t, 7> param {0x38};
	int32_t                 result = -1;
	Check(VrSetupDialogUpdateStatus() == 0 && VrSetupDialogGetStatus() == 0, "polled before it is initialized: none");
	Check(VrSetupDialogOpen(param.data()) == NOT_INITIALIZED && VrSetupDialogGetResult(&result) == NOT_INITIALIZED && VrSetupDialogClose() == NOT_INITIALIZED &&
	          VrSetupDialogTerminate() == NOT_INITIALIZED && VrSetupDialogUpdateStatus() == 0 && result == -1,
	      "not initialized");
	for (const auto state: {HeadsetState::Absent, HeadsetState::NotWorn, HeadsetState::Worn, HeadsetState::Absent}) {
		Libs::Vr::g_state = state;
		const int want    = state == HeadsetState::Absent ? 1 : 0;
		Check(VrSetupDialogInitialize() == 0 && VrSetupDialogInitialize() == ALREADY && VrSetupDialogUpdateStatus() == 1 && VrSetupDialogGetStatus() == 1, "initialized");
		result = -1;
		Check(VrSetupDialogGetResult(&result) == INVALID_STATE && result == -1, "a result before the dialog was opened");
		param[0] = 0x30;
		Check(VrSetupDialogOpen(nullptr) == PARAM_INVALID && VrSetupDialogOpen(param.data()) == PARAM_INVALID && VrSetupDialogUpdateStatus() == 1, "a parameter that is none was taken");
		param[0] = 0x38;
		Check(VrSetupDialogOpen(param.data()) == 0 && VrSetupDialogUpdateStatus() == 3 && VrSetupDialogGetStatus() == 3, "the dialog does not end by itself");
		Check(VrSetupDialogGetResult(nullptr) == PARAM_INVALID && VrSetupDialogGetResult(&result) == 0 && result == want, "the wrong result");
		// The answer is that of the headset when it was opened; opened again, that of now.
		Libs::Vr::g_state = state == HeadsetState::Absent ? HeadsetState::Worn : HeadsetState::Absent;
		Check(VrSetupDialogGetResult(&result) == 0 && result == want && VrSetupDialogOpen(param.data()) == 0 && VrSetupDialogGetResult(&result) == 0 && result == 1 - want, "opened again");
		Check(VrSetupDialogClose() == 0 && VrSetupDialogGetResult(&result) == 0 && VrSetupDialogTerminate() == 0 && VrSetupDialogUpdateStatus() == 0, "ended");
		Libs::Vr::g_state = state;
		Check(TitleGoesIntoVr() == (state != HeadsetState::Absent), "the title does not do what the headset says");
	}
	std::puts("VrSetupDialogTests: passed");
}
