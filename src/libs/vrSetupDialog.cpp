#include "common/liveFlags.h"
#include "common/logging/log.h"
#include "graphics/presentation/vrInput.h"
#include "libs/dialog.h"
#include "libs/dialogState.h"
#include "libs/errno.h"
#include "libs/libs.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

// The console's dialog that sets the headset up before a title goes into VR (sceVrSetupDialog). Kyty's headset is set up by its app, so
// there is nothing to show or to wait for: a dialog is over as soon as it opens, done with a headset and cancelled without one.
// Order of calls and layouts as PPSA01556 uses them: it initializes, opens with a cleared parameter that says its size, polls until the
// status is "finished" without an end, and goes into VR only when the call for the result and the result's first word are both 0. Which
// refusal has which number no title seen so far asks; they are those AnyPS5 has (github.com/boykopovar/AnyPS5).
namespace Libs::Dialog::VrSetupDialog {

LIB_NAME("VrSetupDialog", "VrSetupDialog");

namespace {

constexpr int ERROR_NOT_INITIALIZED     = static_cast<int>(0x8a7c0001u);
constexpr int ERROR_ALREADY_INITIALIZED = static_cast<int>(0x8a7c0002u);
constexpr int ERROR_PARAM_INVALID       = static_cast<int>(0x8a7c0003u);
constexpr int ERROR_INVALID_STATE       = static_cast<int>(0x8a7c0005u);

constexpr int32_t RESULT_OK            = 0;
constexpr int32_t RESULT_USER_CANCELED = 1; // (as the other dialogs have it; to PPSA01556 anything but 0 is a no)

struct Param {
	uint64_t size;
	uint8_t  reserved[48];
};
static_assert(sizeof(Param) == 0x38);

std::mutex g_mutex;
int        g_status = State::NONE;
int32_t    g_result = RESULT_OK;

} // namespace

int KYTY_SYSV_ABI VrSetupDialogInitialize() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	if (g_status != State::NONE) {
		return ERROR_ALREADY_INITIALIZED;
	}
	g_status = State::INITIALIZED;
	return OK;
}

int KYTY_SYSV_ABI VrSetupDialogTerminate() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	if (g_status == State::NONE) {
		return ERROR_NOT_INITIALIZED;
	}
	g_status = State::NONE;
	return OK;
}

int KYTY_SYSV_ABI VrSetupDialogOpen(const void* param) {
	PRINT_NAME();
	if (param == nullptr || State::ReadTitleBlock<Param>(param).size != sizeof(Param)) {
		return ERROR_PARAM_INVALID;
	}
	const auto headset = Vr::OpenXrHeadsetState();
	std::scoped_lock lock(g_mutex);
	if (g_status == State::NONE) {
		return ERROR_NOT_INITIALIZED;
	}
	g_result = headset != Vr::HeadsetState::Absent ? RESULT_OK : RESULT_USER_CANCELED;
	g_status = State::FINISHED;
	const std::string line = std::string("[vr] the title opens the dialog that sets the headset up: ") +
	                         (headset == Vr::HeadsetState::Worn ? "done, the headset is worn" : headset == Vr::HeadsetState::NotWorn ? "done, the headset is not worn" : "cancelled, there is no headset");
	Common::Live::StatOnce(line.c_str(), line.c_str());
	return OK;
}

int KYTY_SYSV_ABI VrSetupDialogClose() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	return g_status == State::NONE ? ERROR_NOT_INITIALIZED : OK;
}

int KYTY_SYSV_ABI VrSetupDialogUpdateStatus() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	return g_status;
}

int KYTY_SYSV_ABI VrSetupDialogGetStatus() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	return g_status;
}

// One word is written: PPSA01556 reads no other, and gives memory it has not cleared.
int KYTY_SYSV_ABI VrSetupDialogGetResult(void* result) {
	PRINT_NAME();
	if (result == nullptr) {
		return ERROR_PARAM_INVALID;
	}
	std::scoped_lock lock(g_mutex);
	if (g_status == State::NONE) {
		return ERROR_NOT_INITIALIZED;
	}
	if (g_status != State::FINISHED) {
		return ERROR_INVALID_STATE;
	}
	*static_cast<int32_t*>(result) = g_result;
	return OK;
}

} // namespace Libs::Dialog::VrSetupDialog
