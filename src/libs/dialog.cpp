#include "libs/dialog.h"

#include "common/emulatorConfig.h"
#include "common/liveFlags.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "libs/errno.h"
#include "libs/libs.h"

#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#ifdef __linux__
#include <sys/uio.h>
#include <unistd.h>
#endif

// NOLINTNEXTLINE(modernize-concat-nested-namespaces)
namespace Libs::Dialog {

namespace {

constexpr int DIALOG_STATUS_RUNNING  = 2;
constexpr int DIALOG_STATUS_FINISHED = 3;

struct DialogState {
	int      status     = 0;
	uint64_t generation = 0;
};

std::mutex  g_dialog_mutex;
DialogState g_error;
DialogState g_signin;
DialogState g_notice; // HostNotice: running while one is shown

// The title's message box (MsgDialog). Under g_dialog_mutex.
struct MessageDialog {
	DialogState              state;
	int                      mode = 0;
	std::string              text;
	std::vector<std::string> buttons;
	int                      focus  = 0;
	int                      button = 1; // the answer, by position from 1
	int                      bar    = -1; // percent; -1: no bar
};
MessageDialog g_message;

// KYTY_MSG_DIALOG=1: the title's message boxes are shown and wait for the player. Otherwise they are answered with their first button at
// once, unseen, as they always were. Read once.
bool ShowMessages() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_MSG_DIALOG");
		return v != nullptr && std::atoi(v) != 0;
	}();
	return on;
}

bool MessageShown() {
	return ShowMessages() && g_message.state.status == 2;
}

// A text of the title's, at most `limit` bytes. A pointer that leads nowhere gives what could be read, never a fault: parts of these
// layouts are known from other titles only.
std::string ReadTitleText(const void* address, size_t limit = 0x2000) {
	std::string text;
	if (address == nullptr) {
		return text;
	}
#ifdef __linux__
	auto at = reinterpret_cast<uintptr_t>(address);
	char part[256];
	while (text.size() < limit) {
		const size_t want = std::min({sizeof(part), limit - text.size(), static_cast<size_t>(4096 - at % 4096)});
		iovec        to {part, want}, from {reinterpret_cast<void*>(at), want};
		if (process_vm_readv(getpid(), &to, 1, &from, 1, 0) != static_cast<ssize_t>(want)) {
			break;
		}
		const size_t length = strnlen(part, want);
		text.append(part, length);
		if (length < want) {
			break;
		}
		at += want;
	}
#else
	text.assign(static_cast<const char*>(address), strnlen(static_cast<const char*>(address), limit));
#endif
	return text;
}

// One line of live.log per different box of a run: what the title asked, whether or not it was shown.
void LogBox(const std::string& what, const std::string& text, const std::vector<std::string>& buttons, const char* fate) {
	std::string line = "[dialog] " + what;
	if (!text.empty()) {
		line += " \"";
		for (const char c: text.substr(0, 700)) {
			line += c == '\n' || c == '\r' ? '|' : c;
		}
		line += text.size() > 700 ? "...\"" : "\"";
	}
	for (size_t i = 0; i < buttons.size(); i++) {
		line += (i == 0 ? " [" : " / ") + buttons[i];
	}
	line += buttons.empty() ? ": " : "]: ";
	line += fate;
	Common::Live::StatOnce(("dialog-" + std::to_string(std::hash<std::string> {}(line))).c_str(), line.c_str());
}
std::deque<std::pair<std::string, std::string>> g_notices;
uint64_t    g_dialog_generation        = 0;
uint64_t    g_dialog_revision          = 0;
int32_t     g_error_code               = 0;
void (*g_dialog_visibility_callback)() = nullptr;

void SetDialogStatus(DialogState& dialog, int status, std::unique_lock<std::mutex>& lock) {
	const bool visibility_changed =
	    (dialog.status == DIALOG_STATUS_RUNNING) != (status == DIALOG_STATUS_RUNNING);
	dialog.status = status;
	if (visibility_changed) {
		g_dialog_revision++;
		if (status == DIALOG_STATUS_RUNNING) {
			dialog.generation = ++g_dialog_generation;
		}
	}
	const auto callback = visibility_changed ? g_dialog_visibility_callback : nullptr;
	lock.unlock();
	if (callback != nullptr) {
		callback();
	}
}

} // namespace

namespace SystemDialog {

bool GetHostSnapshot(HostSnapshot* snapshot) {
	std::scoped_lock lock(g_dialog_mutex);
	if (g_signin.status == DIALOG_STATUS_RUNNING) {
		*snapshot = {Kind::Signin, g_signin.generation, 0};
		return true;
	}
	if (g_error.status == DIALOG_STATUS_RUNNING) {
		*snapshot = {Kind::Error, g_error.generation, g_error_code};
		return true;
	}
	if (MessageShown()) {
		*snapshot = {Kind::Message,     g_message.state.generation, 0, {}, g_message.text, g_message.buttons,
		             g_message.focus, static_cast<float>(g_message.bar) / 100.0f};
		return true;
	}
	if (g_notice.status == DIALOG_STATUS_RUNNING && !g_notices.empty()) {
		*snapshot = {Kind::Notice, g_notice.generation, 0, g_notices.front().first, g_notices.front().second};
		return true;
	}
	return false;
}

VisualState GetVisualState() noexcept {
	std::scoped_lock lock(g_dialog_mutex);
	const bool       signin = g_signin.status == DIALOG_STATUS_RUNNING;
	return {g_error.status == DIALOG_STATUS_RUNNING || signin || MessageShown() || g_notice.status == DIALOG_STATUS_RUNNING, signin,
	        g_dialog_revision};
}

void HostNotice(std::string title, std::string text) {
	std::unique_lock lock(g_dialog_mutex);
	g_notices.emplace_back(std::move(title), std::move(text));
	if (g_notice.status != DIALOG_STATUS_RUNNING) {
		SetDialogStatus(g_notice, DIALOG_STATUS_RUNNING, lock);
	}
}

void SetVisibilityCallback(void (*callback)()) {
	std::scoped_lock lock(g_dialog_mutex);
	g_dialog_visibility_callback = callback;
}

bool HostClose(uint64_t generation) {
	std::unique_lock lock(g_dialog_mutex);
	if (g_signin.status != DIALOG_STATUS_RUNNING && g_error.status != DIALOG_STATUS_RUNNING &&
	    g_notice.status == DIALOG_STATUS_RUNNING && generation == g_notice.generation) {
		// The next queued notice gets a generation of its own.
		g_notices.pop_front();
		SetDialogStatus(g_notice, DIALOG_STATUS_FINISHED, lock);
		lock.lock();
		if (!g_notices.empty()) {
			SetDialogStatus(g_notice, DIALOG_STATUS_RUNNING, lock);
		}
		return true;
	}
	auto& dialog = g_signin.status == DIALOG_STATUS_RUNNING ? g_signin : g_error;
	if (dialog.status != DIALOG_STATUS_RUNNING || generation != dialog.generation) {
		return false;
	}
	SetDialogStatus(dialog, DIALOG_STATUS_FINISHED, lock);
	return true;
}

bool HostAnswer(uint64_t generation, int button) {
	std::unique_lock lock(g_dialog_mutex);
	const int        count = static_cast<int>(g_message.buttons.size());
	if (!MessageShown() || generation != g_message.state.generation || count == 0 || button < 0 || button > count) {
		return false;
	}
	// Circle is the last button: OK of one, No or Cancel of two. The titles also know a result "cancelled"; when a console gives that
	// instead is not known, and to a title both mean that the first button was not pressed.
	g_message.button = button == 0 ? count : button;
	Common::Live::Stat(("[dialog] answered: " + g_message.buttons[static_cast<size_t>(g_message.button - 1)]).c_str());
	SetDialogStatus(g_message.state, DIALOG_STATUS_FINISHED, lock);
	return true;
}

} // namespace SystemDialog

namespace CommonDialog {

LIB_NAME("CommonDialog", "CommonDialog");

int KYTY_SYSV_ABI CommonDialogInitialize() {
	PRINT_NAME();

	return OK;
}

bool KYTY_SYSV_ABI CommonDialogIsUsed() {
	PRINT_NAME();

	return false;
}

} // namespace CommonDialog

namespace LoginDialog {

LIB_NAME("LoginDialog", "LoginDialog");

constexpr int LOGIN_STATUS_NONE        = 0;
constexpr int LOGIN_STATUS_INITIALIZED = 1;
constexpr int LOGIN_STATUS_RUNNING     = 2;
constexpr int LOGIN_STATUS_FINISHED    = 3;
constexpr int LOGIN_RESULT_OK          = 0;
constexpr int LOGIN_MODE_ALL_USERS     = 0;
constexpr int LOGIN_MODE_NOT_LOGGED_IN = 1;
constexpr int LOGIN_USER_INVALID       = -1;

constexpr int LOGIN_ERROR_NOT_INITIALIZED     = static_cast<int>(0x81340001u);
constexpr int LOGIN_ERROR_ALREADY_INITIALIZED = static_cast<int>(0x81340002u);
constexpr int LOGIN_ERROR_PARAM_INVALID       = static_cast<int>(0x81340003u);
constexpr int LOGIN_ERROR_INVALID_STATE       = static_cast<int>(0x81340005u);

struct LoginDialogResult {
	int32_t result;
	int32_t selected_user;
	int32_t reserved[2];
};

struct LoginDialogParam {
	int32_t size;
	int32_t mode;
	int32_t exclude_users_from_login_list[4];
	int32_t exclude_users_from_logout_list[4];
	int32_t initial_focus;
	int32_t reserved[5];
};

static_assert(sizeof(LoginDialogResult) == 16);
static_assert(sizeof(LoginDialogParam) == 64);

static int g_login_status        = LOGIN_STATUS_NONE;
static int g_login_selected_user = LOGIN_USER_INVALID;

int KYTY_SYSV_ABI LoginDialogInitialize() {
	PRINT_NAME();

	if (g_login_status != LOGIN_STATUS_NONE) {
		return LOGIN_ERROR_ALREADY_INITIALIZED;
	}

	g_login_status        = LOGIN_STATUS_INITIALIZED;
	g_login_selected_user = Config::GetUserId();

	return OK;
}

int KYTY_SYSV_ABI LoginDialogTerminate() {
	PRINT_NAME();

	if (g_login_status == LOGIN_STATUS_NONE) {
		return LOGIN_ERROR_NOT_INITIALIZED;
	}

	g_login_status        = LOGIN_STATUS_NONE;
	g_login_selected_user = LOGIN_USER_INVALID;

	return OK;
}

int KYTY_SYSV_ABI LoginDialogOpen(const void* param) {
	PRINT_NAME();

	if (g_login_status != LOGIN_STATUS_INITIALIZED && g_login_status != LOGIN_STATUS_FINISHED) {
		return LOGIN_ERROR_INVALID_STATE;
	}
	if (param == nullptr) {
		return LOGIN_ERROR_PARAM_INVALID;
	}

	const auto* p = static_cast<const LoginDialogParam*>(param);
	if (p->size != sizeof(LoginDialogParam) ||
	    (p->mode != LOGIN_MODE_ALL_USERS && p->mode != LOGIN_MODE_NOT_LOGGED_IN)) {
		return LOGIN_ERROR_PARAM_INVALID;
	}

	g_login_selected_user =
	    p->initial_focus != LOGIN_USER_INVALID ? p->initial_focus : Config::GetUserId();

	LOGF("\t size          = %d\n"
	     "\t mode          = %d\n"
	     "\t initial_focus = %d\n"
	     "\t selected_user = %d\n",
	     p->size, p->mode, p->initial_focus, g_login_selected_user);

	g_login_status = LOGIN_STATUS_RUNNING;

	return OK;
}

int KYTY_SYSV_ABI LoginDialogClose() {
	PRINT_NAME();

	if (g_login_status == LOGIN_STATUS_NONE) {
		return LOGIN_ERROR_NOT_INITIALIZED;
	}

	g_login_status = LOGIN_STATUS_FINISHED;

	return OK;
}

int KYTY_SYSV_ABI LoginDialogUpdateStatus() {
	PRINT_NAME();

	if (g_login_status == LOGIN_STATUS_RUNNING) {
		g_login_status = LOGIN_STATUS_FINISHED;
	}

	return g_login_status;
}

int KYTY_SYSV_ABI LoginDialogGetStatus() {
	PRINT_NAME();

	return g_login_status;
}

int KYTY_SYSV_ABI LoginDialogGetResult(void* result) {
	PRINT_NAME();

	if (g_login_status == LOGIN_STATUS_NONE) {
		return LOGIN_ERROR_NOT_INITIALIZED;
	}
	if (result == nullptr) {
		return LOGIN_ERROR_PARAM_INVALID;
	}

	auto* r          = static_cast<LoginDialogResult*>(result);
	r->result        = LOGIN_RESULT_OK;
	r->selected_user = g_login_selected_user;
	r->reserved[0]   = 0;
	r->reserved[1]   = 0;

	return OK;
}

void KYTY_SYSV_ABI LoginDialogParamInitialize(void* param) {
	PRINT_NAME();

	if (param == nullptr) {
		return;
	}

	auto* p = static_cast<LoginDialogParam*>(param);
	std::memset(p, 0, sizeof(LoginDialogParam));
	p->size = sizeof(LoginDialogParam);
	for (int i = 0; i < 4; i++) {
		p->exclude_users_from_login_list[i]  = LOGIN_USER_INVALID;
		p->exclude_users_from_logout_list[i] = LOGIN_USER_INVALID;
	}
	p->initial_focus = LOGIN_USER_INVALID;
}

} // namespace LoginDialog

namespace SigninDialog {

LIB_NAME("SigninDialog", "SigninDialog");

constexpr int SIGNIN_STATUS_NONE          = 0;
constexpr int SIGNIN_STATUS_INITIALIZED   = 1;
constexpr int SIGNIN_STATUS_RUNNING       = 2;
constexpr int SIGNIN_STATUS_FINISHED      = 3;
constexpr int SIGNIN_RESULT_USER_CANCELED = 1;

constexpr int SIGNIN_ERROR_NOT_INITIALIZED     = static_cast<int>(0x81350001u);
constexpr int SIGNIN_ERROR_ALREADY_INITIALIZED = static_cast<int>(0x81350002u);
constexpr int SIGNIN_ERROR_PARAM_INVALID       = static_cast<int>(0x81350003u);
constexpr int SIGNIN_ERROR_INVALID_STATE       = static_cast<int>(0x81350005u);
constexpr int SIGNIN_ERROR_INVALID_USER_ID     = static_cast<int>(0x81350007u);

struct SigninDialogResult {
	int32_t result;
	int32_t reserved[3];
};

struct SigninDialogParam {
	int32_t size;
	int32_t user_id;
	int32_t reserved[2];
};

static_assert(sizeof(SigninDialogResult) == 16);
static_assert(sizeof(SigninDialogParam) == 16);

int KYTY_SYSV_ABI SigninDialogInitialize() {
	PRINT_NAME();
	std::scoped_lock lock(g_dialog_mutex);
	if (g_signin.status != SIGNIN_STATUS_NONE) {
		return SIGNIN_ERROR_ALREADY_INITIALIZED;
	}
	g_signin.status = SIGNIN_STATUS_INITIALIZED;
	return OK;
}

int KYTY_SYSV_ABI SigninDialogTerminate() {
	PRINT_NAME();
	std::unique_lock lock(g_dialog_mutex);
	if (g_signin.status == SIGNIN_STATUS_NONE) {
		return SIGNIN_ERROR_NOT_INITIALIZED;
	}
	SetDialogStatus(g_signin, SIGNIN_STATUS_NONE, lock);
	return OK;
}

int KYTY_SYSV_ABI SigninDialogOpen(const void* param) {
	PRINT_NAME();
	std::unique_lock lock(g_dialog_mutex);
	if (g_signin.status == SIGNIN_STATUS_NONE) {
		return SIGNIN_ERROR_NOT_INITIALIZED;
	}
	if (g_signin.status != SIGNIN_STATUS_INITIALIZED && g_signin.status != SIGNIN_STATUS_FINISHED) {
		return SIGNIN_ERROR_INVALID_STATE;
	}
	if (param == nullptr) {
		return SIGNIN_ERROR_PARAM_INVALID;
	}
	const auto* p = static_cast<const SigninDialogParam*>(param);
	if (p->size != sizeof(SigninDialogParam) || p->reserved[0] != 0 || p->reserved[1] != 0) {
		return SIGNIN_ERROR_PARAM_INVALID;
	}
	if (p->user_id != Config::GetUserId()) {
		return SIGNIN_ERROR_INVALID_USER_ID;
	}
	SetDialogStatus(g_signin, SIGNIN_STATUS_RUNNING, lock);
	return OK;
}

int KYTY_SYSV_ABI SigninDialogClose() {
	PRINT_NAME();
	std::unique_lock lock(g_dialog_mutex);
	if (g_signin.status == SIGNIN_STATUS_NONE) {
		return SIGNIN_ERROR_NOT_INITIALIZED;
	}
	SetDialogStatus(g_signin, SIGNIN_STATUS_FINISHED, lock);
	return OK;
}

int KYTY_SYSV_ABI SigninDialogUpdateStatus() {
	PRINT_NAME();
	std::scoped_lock lock(g_dialog_mutex);
	return g_signin.status;
}

int KYTY_SYSV_ABI SigninDialogGetStatus() {
	PRINT_NAME();
	std::scoped_lock lock(g_dialog_mutex);
	return g_signin.status;
}

int KYTY_SYSV_ABI SigninDialogGetResult(void* result) {
	PRINT_NAME();
	std::scoped_lock lock(g_dialog_mutex);
	if (g_signin.status == SIGNIN_STATUS_NONE) {
		return SIGNIN_ERROR_NOT_INITIALIZED;
	}
	if (g_signin.status != SIGNIN_STATUS_FINISHED) {
		return SIGNIN_ERROR_INVALID_STATE;
	}
	if (result == nullptr) {
		return SIGNIN_ERROR_PARAM_INVALID;
	}
	auto* r        = static_cast<SigninDialogResult*>(result);
	r->result      = SIGNIN_RESULT_USER_CANCELED;
	r->reserved[0] = 0;
	r->reserved[1] = 0;
	r->reserved[2] = 0;
	return OK;
}

} // namespace SigninDialog

namespace SaveDataDialog {

LIB_NAME("SaveDataDialog", "SaveDataDialog");

constexpr int SAVE_STATUS_NONE        = 0;
constexpr int SAVE_STATUS_INITIALIZED = 1;
constexpr int SAVE_STATUS_RUNNING     = 2;
constexpr int SAVE_STATUS_FINISHED    = 3;
constexpr int SAVE_RESULT_OK          = 0;
constexpr int SAVE_BUTTON_ID_OK       = 1;
constexpr int SAVE_MODE_PROGRESS_BAR  = 5;

struct SaveDataDialogParam {
	uint8_t  base_param[48];
	int32_t  size;
	int32_t  mode;
	int32_t  disp_type;
	uint32_t pad0;
	void*    anim_param;
	void*    items;
	void*    user_msg_param;
	void*    sys_msg_param;
	void*    error_code_param;
	void*    prog_bar_param;
	void*    user_data;
	void*    option_param;
	void*    wizard_param;
	uint8_t  reserved[16];
};

struct SaveDataDirName {
	char data[32];
};

struct SaveDataDialogItems {
	int32_t                user_id;
	int32_t                pad0;
	const void*            title_id;
	const SaveDataDirName* dir_names;
	uint32_t               dir_names_num;
};

struct SaveDataDialogResult {
	int32_t  mode;
	int32_t  result;
	int32_t  button_id;
	uint32_t pad0;
	void*    dir_name;
	void*    param;
	void*    user_data;
	uint8_t  reserved[32];
};

static std::atomic<int> g_save_status         = SAVE_STATUS_NONE;
static bool             g_save_running_polled = false;
static int              g_save_mode           = 0;
static void*            g_save_user_data      = nullptr;
static char             g_save_dir_name[sizeof(SaveDataDirName::data)] {};

int KYTY_SYSV_ABI SaveDataDialogInitialize() {
	PRINT_NAME();

	g_save_status         = SAVE_STATUS_INITIALIZED;
	g_save_running_polled = false;
	g_save_mode           = 0;
	g_save_user_data      = nullptr;
	g_save_dir_name[0]    = '\0';

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogGetStatus() {
	PRINT_NAME();

	return g_save_status;
}

int KYTY_SYSV_ABI SaveDataDialogUpdateStatus() {
	PRINT_NAME();

	// Some games require a RUNNING update before FINISHED. A progress bar has no button: it
	// runs until the title closes it.
	if (g_save_status == SAVE_STATUS_RUNNING && g_save_mode != SAVE_MODE_PROGRESS_BAR) {
		if (g_save_running_polled) {
			g_save_status = SAVE_STATUS_FINISHED;
		}
		g_save_running_polled = true;
	}

	return g_save_status;
}

int KYTY_SYSV_ABI SaveDataDialogGetResult(void* result) {
	PRINT_NAME();

	if (result != nullptr) {
		auto* r      = static_cast<SaveDataDialogResult*>(result);
		r->mode      = g_save_mode;
		r->result    = SAVE_RESULT_OK;
		r->button_id = SAVE_BUTTON_ID_OK;
		r->user_data = g_save_user_data;
		if (r->dir_name != nullptr && g_save_dir_name[0] != '\0') {
			std::snprintf(static_cast<SaveDataDirName*>(r->dir_name)->data,
			              sizeof(SaveDataDirName::data), "%s", g_save_dir_name);
		}
	}

	return OK;
}

// What the title asks the save-data dialog, which is never shown and answered with its first button, or its first save.
static void LogSaveBox(const SaveDataDialogParam& p) {
	// The first words of a block: a type, for a user message a second one, then a text.
	struct {
		int32_t     type;
		int32_t     second;
		const char* text;
	} block {};
	const void* from = p.mode == 2 ? p.user_msg_param : p.mode == 3 ? p.sys_msg_param : p.mode == 4 ? p.error_code_param : p.mode == 5 ? p.prog_bar_param : nullptr;
	if (from != nullptr) {
		std::memcpy(&block, from, p.mode == 2 || p.mode == 5 ? sizeof(block) : sizeof(block.type));
	}
	const char* kind = p.disp_type == 1 ? "save" : p.disp_type == 2 ? "load" : p.disp_type == 3 ? "delete" : "?";
	std::string what = "save data (" + std::string(kind) + "), ";
	switch (p.mode) {
		case 1: {
			const auto* items = static_cast<const SaveDataDialogItems*>(p.items);
			what += "list of " + std::to_string(items != nullptr ? items->dir_names_num : 0) + ", taken '" + g_save_dir_name + "'";
			break;
		}
		case 2: what += "message, buttons " + std::to_string(block.type); break;
		case 3: what += "message of the console, type " + std::to_string(block.type); break;
		case 4: what += "error " + std::to_string(static_cast<uint32_t>(block.type)); break;
		case SAVE_MODE_PROGRESS_BAR: what += "progress bar"; break;
		default: what += "mode " + std::to_string(p.mode); break;
	}
	LogBox(what, p.mode == 2 || p.mode == 5 ? ReadTitleText(block.text) : std::string(), {},
	       p.mode == SAVE_MODE_PROGRESS_BAR ? "not shown" : "not shown, answered with the first button");
}

int KYTY_SYSV_ABI SaveDataDialogOpen(const void* param) {
	PRINT_NAME();

	const auto* p = static_cast<const SaveDataDialogParam*>(param);
	if (p != nullptr) {
		g_save_mode        = p->mode;
		g_save_user_data   = p->user_data;
		g_save_dir_name[0] = '\0';
		LOGF("\t size           = %d\n"
		     "\t mode           = %d\n"
		     "\t disp_type      = %d\n"
		     "\t items          = 0x%016" PRIx64 "\n"
		     "\t user_msg_param = 0x%016" PRIx64 "\n"
		     "\t sys_msg_param  = 0x%016" PRIx64 "\n"
		     "\t prog_bar_param = 0x%016" PRIx64 "\n"
		     "\t user_data      = 0x%016" PRIx64 "\n",
		     p->size, p->mode, p->disp_type, reinterpret_cast<uint64_t>(p->items),
		     reinterpret_cast<uint64_t>(p->user_msg_param),
		     reinterpret_cast<uint64_t>(p->sys_msg_param),
		     reinterpret_cast<uint64_t>(p->prog_bar_param),
		     reinterpret_cast<uint64_t>(p->user_data));

		const auto* items = static_cast<const SaveDataDialogItems*>(p->items);
		if (items != nullptr && items->dir_names != nullptr) {
			for (uint32_t i = 0; i < items->dir_names_num; i++) {
				const auto* name = items->dir_names[i].data;
				if (name[0] != '\0') {
					std::snprintf(g_save_dir_name, sizeof(g_save_dir_name), "%s", name);
					break;
				}
			}
		}
	}

	if (p != nullptr) {
		LogSaveBox(*p);
	}

	g_save_status         = SAVE_STATUS_RUNNING;
	g_save_running_polled = false;

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogClose(const void* close_param) {
	PRINT_NAME();

	LOGF("\t close_param = 0x%016" PRIx64 "\n", reinterpret_cast<uint64_t>(close_param));

	g_save_status         = SAVE_STATUS_FINISHED;
	g_save_running_polled = false;

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogIsReadyToDisplay() {
	PRINT_NAME();

	return 1;
}

int KYTY_SYSV_ABI SaveDataDialogTerminate() {
	PRINT_NAME();

	g_save_status         = SAVE_STATUS_NONE;
	g_save_running_polled = false;
	g_save_mode           = 0;
	g_save_user_data      = nullptr;
	g_save_dir_name[0]    = '\0';

	return 0;
}

int KYTY_SYSV_ABI SaveDataDialogProgressBarInc(int target, uint32_t delta) {
	PRINT_NAME();

	LOGF("\t target = %d\n"
	     "\t delta  = %u\n",
	     target, delta);

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogProgressBarSetValue(int target, uint32_t rate) {
	PRINT_NAME();

	LOGF("\t target = %d\n"
	     "\t rate   = %u\n",
	     target, rate);

	return OK;
}

} // namespace SaveDataDialog

namespace MsgDialog {

LIB_NAME("MsgDialog.native", "MsgDialog");

constexpr int STATUS_NONE        = 0;
constexpr int STATUS_INITIALIZED = 1;
constexpr int STATUS_RUNNING     = 2;
constexpr int STATUS_FINISHED    = 3;
constexpr int RESULT_OK          = 0;
constexpr int MODE_PROGRESS_BAR  = 2;

struct MsgDialogParam {
	uint8_t  base_param[48];
	uint64_t size;
	int32_t  mode;
	uint32_t pad0;
	void*    user_msg_param;
	void*    prog_bar_param;
	void*    sys_msg_param;
	int32_t  user_id;
	uint8_t  reserved[40];
	uint32_t pad1;
};

struct MsgDialogResult {
	int32_t mode;
	int32_t result;
	int32_t button_id;
	uint8_t reserved[32];
};

// The blocks behind the parameter, as the titles fill them (offsets read in titles' code by Project Ariel; what the button types mean is
// known from other emulators, not from a console).
struct MsgDialogButtons {
	const char* first;
	const char* second;
	uint8_t     reserved[32];
};

struct MsgDialogUserMessage {
	int32_t                 button_type;
	uint32_t                pad0;
	const char*             message;
	const MsgDialogButtons* labels; // button type 9
	uint8_t                 reserved[24];
};

struct MsgDialogProgressBar {
	int32_t     bar_type;
	uint32_t    pad0;
	const char* message;
	uint8_t     reserved[64];
};

struct MsgDialogSystemMessage {
	int32_t type;
	uint8_t reserved[32];
};

static_assert(offsetof(MsgDialogParam, mode) == 0x38);
static_assert(offsetof(MsgDialogParam, user_msg_param) == 0x40);
static_assert(offsetof(MsgDialogParam, user_id) == 0x58);
static_assert(offsetof(MsgDialogUserMessage, message) == 0x08);
static_assert(offsetof(MsgDialogUserMessage, labels) == 0x10);
static_assert(sizeof(MsgDialogUserMessage) == 0x30);
static_assert(sizeof(MsgDialogButtons) == 0x30);
static_assert(sizeof(MsgDialogProgressBar) == 0x50);
static_assert(sizeof(MsgDialogSystemMessage) == 0x24);

constexpr int MODE_USER_MESSAGE   = 1;
constexpr int MODE_SYSTEM_MESSAGE = 3;
// GetResult before the player has answered (another emulator's value, handled by titles).
constexpr int ERROR_NOT_FINISHED = static_cast<int>(0x80b80005u);

static void SetUserMessage(const MsgDialogUserMessage& user) {
	g_message.text = ReadTitleText(user.message);
	switch (user.button_type) {
		case 1: g_message.buttons = {"Yes", "No"}; break;
		case 2: g_message.buttons = {}; break; // up until the title closes it
		case 3: g_message.buttons = {"OK", "Cancel"}; break;
		case 4:
			g_message.buttons = {"Yes", "No"};
			g_message.focus   = 1;
			break;
		case 9:
			g_message.buttons = {"OK", "Cancel"};
			if (user.labels != nullptr) {
				g_message.buttons = {ReadTitleText(user.labels->first, 256), ReadTitleText(user.labels->second, 256)};
			}
			break;
		default: g_message.buttons = {"OK"}; break;
	}
}

// The console writes these texts itself; the words here are Kyty's.
static const char* SystemMessageText(int type) {
	switch (type) {
		case 0: return "There is nothing in the store to show.";
		case 1: return "Chat is restricted for this user.";
		case 2: return "Content made by other players is restricted for this user.";
		case 4: return "No camera is connected.";
		case 6: return "Communication on PlayStation Network is restricted for this user.";
		default: return "The game shows a message of the console that Kyty does not know.";
	}
}

static void SetMessageStatus(int status, std::unique_lock<std::mutex>& lock) {
	if (ShowMessages()) {
		SetDialogStatus(g_message.state, status, lock);
	} else {
		g_message.state.status = status;
	}
}

int KYTY_SYSV_ABI MsgDialogInitialize() {
	PRINT_NAME();

	std::unique_lock lock(g_dialog_mutex);
	g_message.mode = 0;
	SetMessageStatus(STATUS_INITIALIZED, lock);

	return OK;
}

int KYTY_SYSV_ABI MsgDialogOpen(const void* param) {
	PRINT_NAME();

	const auto*      p = static_cast<const MsgDialogParam*>(param);
	std::unique_lock lock(g_dialog_mutex);
	if (g_message.state.status == STATUS_RUNNING) { // the new box takes the place of the one that is up
		SetMessageStatus(STATUS_FINISHED, lock);
		if (!lock.owns_lock()) {
			lock.lock();
		}
	}
	const auto state = g_message.state;
	g_message        = {};
	g_message.state  = state;
	std::string what = "message box without a parameter";
	if (p != nullptr) {
		g_message.mode = p->mode;
		LOGF("\t size           = 0x%016" PRIx64 "\n"
		     "\t mode           = %d\n"
		     "\t user_msg_param = 0x%016" PRIx64 "\n"
		     "\t prog_bar_param = 0x%016" PRIx64 "\n"
		     "\t sys_msg_param  = 0x%016" PRIx64 "\n"
		     "\t user_id        = %d\n",
		     p->size, p->mode, reinterpret_cast<uint64_t>(p->user_msg_param),
		     reinterpret_cast<uint64_t>(p->prog_bar_param),
		     reinterpret_cast<uint64_t>(p->sys_msg_param), p->user_id);
		what              = "message box, mode " + std::to_string(p->mode);
		g_message.buttons = {"OK"};
		if (p->mode == MODE_USER_MESSAGE && p->user_msg_param != nullptr) {
			const auto& user = *static_cast<const MsgDialogUserMessage*>(p->user_msg_param);
			SetUserMessage(user);
			what = "message box, buttons " + std::to_string(user.button_type);
		} else if (p->mode == MODE_PROGRESS_BAR) {
			g_message.buttons = {};
			g_message.bar     = 0;
			if (p->prog_bar_param != nullptr) {
				g_message.text = ReadTitleText(static_cast<const MsgDialogProgressBar*>(p->prog_bar_param)->message);
			}
			what = "message box with a progress bar";
		} else if (p->mode == MODE_SYSTEM_MESSAGE && p->sys_msg_param != nullptr) {
			const int type = static_cast<const MsgDialogSystemMessage*>(p->sys_msg_param)->type;
			g_message.text = SystemMessageText(type);
			what           = "message box of the console, type " + std::to_string(type);
		}
	}

	const bool waits = p != nullptr && (p->mode == MODE_PROGRESS_BAR || ShowMessages());
	LogBox(what, g_message.text, g_message.buttons,
	       ShowMessages()             ? "shown"
	       : waits                    ? "not shown (KYTY_MSG_DIALOG=1 shows it)"
	       : g_message.buttons.empty() ? "not shown, over at once (KYTY_MSG_DIALOG=1 shows it)"
	                                  : "not shown, answered with the first button (KYTY_MSG_DIALOG=1 shows it)");
	SetMessageStatus(waits ? STATUS_RUNNING : STATUS_FINISHED, lock);

	return OK;
}

int KYTY_SYSV_ABI MsgDialogUpdateStatus() {
	PRINT_NAME();

	std::scoped_lock lock(g_dialog_mutex);
	return g_message.state.status;
}

int KYTY_SYSV_ABI MsgDialogGetStatus() {
	PRINT_NAME();

	std::scoped_lock lock(g_dialog_mutex);
	return g_message.state.status;
}

int KYTY_SYSV_ABI MsgDialogGetResult(void* result) {
	PRINT_NAME();

	std::scoped_lock lock(g_dialog_mutex);
	if (MessageShown()) {
		return ERROR_NOT_FINISHED;
	}
	if (result != nullptr) {
		auto* r      = static_cast<MsgDialogResult*>(result);
		r->mode      = g_message.mode;
		r->result    = RESULT_OK;
		r->button_id = g_message.button;
	}

	return OK;
}

int KYTY_SYSV_ABI MsgDialogTerminate() {
	PRINT_NAME();

	std::unique_lock lock(g_dialog_mutex);
	g_message.mode = 0;
	SetMessageStatus(STATUS_NONE, lock);

	return OK;
}

int KYTY_SYSV_ABI MsgDialogClose() {
	PRINT_NAME();

	std::unique_lock lock(g_dialog_mutex);
	SetMessageStatus(STATUS_FINISHED, lock);

	return OK;
}

static void SetBar(int percent) {
	percent = std::clamp(percent, 0, 100);
	if (g_message.bar >= 0 && g_message.bar != percent) {
		g_message.bar = percent;
		g_dialog_revision += MessageShown() ? 1 : 0;
	}
}

int KYTY_SYSV_ABI MsgDialogProgressBarInc(int target, uint32_t delta) {
	PRINT_NAME();

	LOGF("\t target = %d\n"
	     "\t delta  = %u\n",
	     target, delta);

	std::scoped_lock lock(g_dialog_mutex);
	SetBar(g_message.bar + static_cast<int>(std::min(delta, 100u)));

	return OK;
}

int KYTY_SYSV_ABI MsgDialogProgressBarSetValue(int target, uint32_t rate) {
	PRINT_NAME();

	LOGF("\t target = %d\n"
	     "\t rate   = %u\n",
	     target, rate);

	std::scoped_lock lock(g_dialog_mutex);
	SetBar(static_cast<int>(std::min(rate, 100u)));

	return OK;
}

int KYTY_SYSV_ABI MsgDialogProgressBarSetMsg(int target, const char* msg) {
	PRINT_NAME();

	LOGF("\t target = %d\n"
	     "\t msg    = 0x%016" PRIx64 "\n",
	     target, reinterpret_cast<uint64_t>(msg));

	std::scoped_lock lock(g_dialog_mutex);
	g_message.text = ReadTitleText(msg);
	g_dialog_revision += MessageShown() ? 1 : 0;

	return OK;
}

} // namespace MsgDialog

namespace ErrorDialog {

LIB_NAME("ErrorDialog", "ErrorDialog");

constexpr int STATUS_NONE        = 0;
constexpr int STATUS_INITIALIZED = 1;
constexpr int STATUS_RUNNING     = 2;
constexpr int STATUS_FINISHED    = 3;

constexpr int ERROR_NOT_INITIALIZED     = static_cast<int>(0x80ed0001);
constexpr int ERROR_ALREADY_INITIALIZED = static_cast<int>(0x80ed0002);
constexpr int ERROR_PARAM_INVALID       = static_cast<int>(0x80ed0003);
constexpr int ERROR_INVALID_STATE       = static_cast<int>(0x80ed0005);

struct ErrorDialogParam {
	int32_t size;
	int32_t error_code;
	int32_t user_id;
	int32_t reserved;
};

static_assert(sizeof(ErrorDialogParam) == 16);

int KYTY_SYSV_ABI ErrorDialogInitialize() {
	PRINT_NAME();

	std::scoped_lock lock(g_dialog_mutex);
	if (g_error.status != STATUS_NONE) {
		return ERROR_ALREADY_INITIALIZED;
	}

	g_error.status = STATUS_INITIALIZED;

	return OK;
}

int KYTY_SYSV_ABI ErrorDialogOpen(const void* param) {
	PRINT_NAME();

	std::unique_lock lock(g_dialog_mutex);
	if (g_error.status != STATUS_INITIALIZED && g_error.status != STATUS_FINISHED) {
		return ERROR_INVALID_STATE;
	}
	if (param == nullptr) {
		return ERROR_PARAM_INVALID;
	}

	const auto* p = static_cast<const ErrorDialogParam*>(param);
	if (p->size != sizeof(ErrorDialogParam)) {
		return ERROR_PARAM_INVALID;
	}

	LOGF("\t size       = %d\n"
	     "\t error_code = 0x%08" PRIx32 "\n"
	     "\t user_id    = %d\n",
	     p->size, static_cast<uint32_t>(p->error_code), p->user_id);

	g_error_code = p->error_code;
	SetDialogStatus(g_error, STATUS_RUNNING, lock);

	return OK;
}

int KYTY_SYSV_ABI ErrorDialogClose() {
	PRINT_NAME();

	std::unique_lock lock(g_dialog_mutex);
	if (g_error.status != STATUS_RUNNING) {
		return ERROR_INVALID_STATE;
	}

	SetDialogStatus(g_error, STATUS_FINISHED, lock);

	return OK;
}

int KYTY_SYSV_ABI ErrorDialogTerminate() {
	PRINT_NAME();

	std::unique_lock lock(g_dialog_mutex);
	if (g_error.status == STATUS_NONE) {
		return ERROR_NOT_INITIALIZED;
	}

	SetDialogStatus(g_error, STATUS_NONE, lock);

	return OK;
}

int KYTY_SYSV_ABI ErrorDialogUpdateStatus() {
	PRINT_NAME();

	std::scoped_lock lock(g_dialog_mutex);
	return g_error.status;
}

int KYTY_SYSV_ABI ErrorDialogGetStatus() {
	PRINT_NAME();

	std::scoped_lock lock(g_dialog_mutex);
	return g_error.status;
}

} // namespace ErrorDialog

} // namespace Libs::Dialog
