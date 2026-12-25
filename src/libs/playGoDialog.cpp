#include "common/liveFlags.h"
#include "common/logging/log.h"
#include "libs/dialog.h"
#include "libs/dialogState.h"
#include "libs/errno.h"
#include "libs/libs.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

// The console's dialog for parts of a game that are not installed yet (scePlayGoDialog). Kyty installs nothing and counts what is in the
// game's folder as installed (libPlayGo.cpp), so there is nothing to show or to wait for: a dialog is over and accepted as soon as it opens.
// Layouts and order of calls as four titles use them (their code, 2026-12-25). The error codes are the ones the other dialogs share, not
// seen from a console here.
namespace Libs::Dialog::PlayGoDialog {

LIB_NAME("PlayGoDialog", "PlayGoDialog");

namespace {

constexpr int ERROR_NOT_INITIALIZED     = static_cast<int>(0x80b80003u);
constexpr int ERROR_ALREADY_INITIALIZED = static_cast<int>(0x80b80004u);
constexpr int ERROR_NOT_FINISHED        = static_cast<int>(0x80b80005u);
constexpr int ERROR_ARG_NULL            = static_cast<int>(0x80b8000du);

struct Param {
	uint8_t     base_param[48];
	int32_t     size;
	uint32_t    pad0;
	int32_t     user_id;
	int32_t     mode;   // 1: chunks, 3: languages
	const void* blocks[3];
	uint8_t     reserved[16];
};

struct Result {
	int32_t mode;
	int32_t result; // 0: accepted
	uint8_t reserved[32];
};

static_assert(sizeof(Param) == 0x68 && offsetof(Param, mode) == 0x3c && sizeof(Result) == 0x28);

std::mutex g_mutex;
int        g_status = State::NONE;
int        g_mode   = 0;

} // namespace

int KYTY_SYSV_ABI PlayGoDialogInitialize() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	if (g_status != State::NONE) {
		return ERROR_ALREADY_INITIALIZED;
	}
	g_status = State::INITIALIZED;
	return OK;
}

int KYTY_SYSV_ABI PlayGoDialogTerminate() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	if (g_status == State::NONE) {
		return ERROR_NOT_INITIALIZED;
	}
	g_status = State::NONE;
	return OK;
}

int KYTY_SYSV_ABI PlayGoDialogOpen(const void* param) {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	if (g_status == State::NONE) {
		return ERROR_NOT_INITIALIZED;
	}
	if (param == nullptr) {
		return ERROR_ARG_NULL;
	}
	g_mode   = State::ReadTitleBlock<Param>(param).mode;
	g_status = State::FINISHED;
	const std::string line = "[playgo] the title opens the dialog for parts that are not installed (mode " + std::to_string(g_mode) + "): accepted, nothing is installed";
	Common::Live::StatOnce(line.c_str(), line.c_str());
	return OK;
}

int KYTY_SYSV_ABI PlayGoDialogClose() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	return g_status == State::NONE ? ERROR_NOT_INITIALIZED : OK;
}

// Also without Initialize: a title that polls it all the time is told that there is no dialog.
int KYTY_SYSV_ABI PlayGoDialogUpdateStatus() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	return g_status;
}

int KYTY_SYSV_ABI PlayGoDialogGetStatus() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	return g_status;
}

int KYTY_SYSV_ABI PlayGoDialogGetResult(void* result) {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	if (g_status == State::NONE) {
		return ERROR_NOT_INITIALIZED;
	}
	if (result == nullptr) {
		return ERROR_ARG_NULL;
	}
	if (g_status != State::FINISHED) {
		return ERROR_NOT_FINISHED;
	}
	*static_cast<Result*>(result) = {.mode = g_mode};
	return OK;
}

} // namespace Libs::Dialog::PlayGoDialog
