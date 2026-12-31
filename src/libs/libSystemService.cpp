#include "common/askCount.h"
#include "common/liveFlags.h"
#include "graphics/presentation/menuPause.h"
#include "common/abi.h"
#include "common/assert.h"
#include "common/common.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "emulator.h"
#include "graphics/presentation/gameMenu.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/window.h"
#include "libs/dialog.h"
#include "libs/errno.h"
#include "libs/hdrCalibration.h"
#include "libs/hdrCalibrationStore.h"
#include "libs/hostZone.h"
#include "libs/libs.h"
#include "libs/systemParams.h"
#include "libs/systemService.h"
#include "loader/symbolDatabase.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>

#if KYTY_PLATFORM != KYTY_PLATFORM_WINDOWS
#include <langinfo.h>
#include <locale.h>
#endif

namespace Libs {

LIB_VERSION("SystemService", 1, "SystemService", 1, 1);

namespace SystemService {

[[maybe_unused]] constexpr int PARAM_ID_LANG                = 1;
[[maybe_unused]] constexpr int PARAM_ID_DATE_FORMAT         = 2;
[[maybe_unused]] constexpr int PARAM_ID_TIME_FORMAT         = 3;
[[maybe_unused]] constexpr int PARAM_ID_TIME_ZONE           = 4;
[[maybe_unused]] constexpr int PARAM_ID_SUMMERTIME          = 5;
[[maybe_unused]] constexpr int PARAM_ID_SYSTEM_NAME         = 6;
constexpr int                  PARAM_ID_LANG_PS5            = 400; // PPSA01325

[[maybe_unused]] constexpr int PARAM_DATE_FORMAT_YYYYMMDD = 0;
[[maybe_unused]] constexpr int PARAM_DATE_FORMAT_DDMMYYYY = 1;
[[maybe_unused]] constexpr int PARAM_DATE_FORMAT_MMDDYYYY = 2;

[[maybe_unused]] constexpr int PARAM_TIME_FORMAT_12HOUR = 0;
[[maybe_unused]] constexpr int PARAM_TIME_FORMAT_24HOUR = 1;

[[maybe_unused]] constexpr int MAX_SYSTEM_NAME_LENGTH = 65;

struct SystemServiceStatus {
	int32_t event_num                  = 0;
	bool    is_system_ui_overlaid      = false;
	bool    is_in_background_execution = false;
	bool    is_vr_play_area_overlaid   = false;
	uint8_t reserved[129]              = {};
};
static_assert(sizeof(SystemServiceStatus) == 136); // a console clears all of them

struct SystemServiceEvent {
	int32_t event_type;
	uint8_t data[8192];
};

static std::mutex          g_event_mutex;
static std::deque<int32_t> g_events;

// A title that never asks for its events leaves them here, so one of a kind waits at most. Nothing is lost: an event carries no more than its kind, and the
// title looks after it what has changed. An event with data of its own is another matter, whatever its kind: none
// of those may be left out. So far that is the game intent.
void NotifyEvent(int32_t event_type) {
	std::scoped_lock lock(g_event_mutex);
	if (event_type != SYSTEM_SERVICE_EVENT_GAME_INTENT && std::find(g_events.begin(), g_events.end(), event_type) != g_events.end()) {
		return;
	}
	g_events.push_back(event_type);
}

struct SystemServiceDisplaySafeAreaInfo {
	float   ratio;
	uint8_t reserved[128];
};

struct SystemServiceHdrToneMapLuminance {
	float max_full_frame_tone_map_luminance;
	float max_tone_map_luminance;
	float min_tone_map_luminance;
};

// The date format, time format, time zone and daylight saving a title asks the console for come from the host
// (libs/systemParams.h). KYTY_SYSPARAM_HOST=0 (read once) turns that off: the fixed DD/MM/YYYY, 24-hour, UTC+3, no
// daylight saving of before. The formats are read once, from the locale of LC_ALL / LC_TIME / LANG in the environment and in
// ~/.config/locale.conf and /etc/locale.conf (HostParams::TimeLocaleOf; none, C or POSIX: the fixed ones stay); the
// zone on every call, so a daylight-saving change during a session is followed.
struct HostFormats {
	bool on          = false;
	int  date_format = PARAM_DATE_FORMAT_DDMMYYYY;
	int  time_format = PARAM_TIME_FORMAT_24HOUR;
};

static HostParams::Zone HostZoneNow() {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	return {+180, 0};
#else
	const auto offset = HostZone::At(std::time(nullptr));
	return HostParams::ZoneOf(offset.standard, offset.daylight);
#endif
}

static const HostFormats& HostFormatsOnce() {
	static const HostFormats formats = [] {
		HostFormats f;
		const char* v = std::getenv("KYTY_SYSPARAM_HOST");
		f.on          = !(v != nullptr && v[0] == '0' && v[1] == '\0');
		if (!f.on) {
			return f;
		}
		std::string name = "none";
		std::string d_fmt, t_fmt;
#if KYTY_PLATFORM != KYTY_PLATFORM_WINDOWS
		const auto env = [](const char* name) {
			const char* value = std::getenv(name);
			return std::string(value != nullptr ? value : "");
		};
		// The user's file wins over the system's, as systemd reads them. At most 4 KiB of each.
		const auto conf = [&env](const char* key) {
			std::string home = env("XDG_CONFIG_HOME");
			if (home.empty() && !env("HOME").empty()) {
				home = env("HOME") + "/.config";
			}
			for (const std::string& path: {home.empty() ? std::string() : home + "/locale.conf", std::string("/etc/locale.conf")}) {
				std::ifstream file(path);
				if (path.empty() || !file) {
					continue;
				}
				std::string text(4096, '\0');
				file.read(text.data(), static_cast<std::streamsize>(text.size()));
				text.resize(static_cast<size_t>(file.gcount()));
				if (auto value = HostParams::LocaleConfValue(text, key); !value.empty()) {
					return value;
				}
			}
			return std::string();
		};
		const std::string lc_all = env("LC_ALL"), lc_time = env("LC_TIME"), lang = env("LANG");
		const std::string conf_lc_time = conf("LC_TIME"), conf_lang = conf("LANG");
		if (const auto locale = HostParams::TimeLocaleOf(lc_all, lc_time, conf_lc_time, lang, conf_lang); !locale.empty()) {
			name = std::string(locale);
			// A locale object of its own: the process's locale stays "C".
			if (locale_t loc = newlocale(LC_TIME_MASK, name.c_str(), static_cast<locale_t>(nullptr)); loc != static_cast<locale_t>(nullptr)) {
				d_fmt = nl_langinfo_l(D_FMT, loc);
				t_fmt = nl_langinfo_l(T_FMT, loc);
				freelocale(loc);
			} else {
				name += " (not installed)";
			}
		}
#endif
		f.date_format = HostParams::DateFormatOf(d_fmt).value_or(PARAM_DATE_FORMAT_DDMMYYYY);
		f.time_format = HostParams::TimeFormatOf(t_fmt).value_or(PARAM_TIME_FORMAT_24HOUR);
		const auto zone = HostZoneNow();
		char       line[256];
		std::snprintf(line, sizeof(line),
		              "[sysparam] console settings from the host (KYTY_SYSPARAM_HOST=0 turns it off): time zone %+d min, daylight saving %d, date "
		              "format %d, time format %d (locale %s, date '%s', time '%s')",
		              zone.minutes, zone.summertime, f.date_format, f.time_format, name.c_str(), d_fmt.c_str(), t_fmt.c_str());
		Common::Live::StatOnce("sysparam-host", line);
		return f;
	}();
	return formats;
}

static int KYTY_SYSV_ABI SystemServiceHideSplashScreen() {
	PRINT_NAME();
	Graphics::HideSplashScreen();
	return OK;
}

int KYTY_SYSV_ABI SystemServiceLoadExec(const char* path, const char* const argv[]) {
	PRINT_NAME();
	return Emulator::LoadExec(path, argv);
}

static int KYTY_SYSV_ABI SystemServiceParamGetInt(int param_id, int* value) {
	PRINT_NAME();

	if (value == nullptr) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	int         v    = 0;
	const auto& host = HostFormatsOnce();

	switch (param_id) {
		case PARAM_ID_LANG:
		case PARAM_ID_LANG_PS5: v = static_cast<int>(Config::GetConsoleLanguage()); break;
		case PARAM_ID_DATE_FORMAT: v = host.date_format; break;
		case PARAM_ID_TIME_FORMAT: v = host.time_format; break;
		case PARAM_ID_TIME_ZONE: v = host.on ? HostZoneNow().minutes : +180; break;
		case PARAM_ID_SUMMERTIME: v = host.on ? HostZoneNow().summertime : 0; break;
		default: {
			const auto answer = ConsoleParams::ValueOf(param_id);
			if (!answer.has_value()) {
				// A PS5 refuses every other id and writes nothing, the PS4's parental level (7) and enter button (1000) among them.
				LOGF_COLOR(Log::Color::Yellow, " unknown param_id %d\n", param_id);
				char key[32], line[96];
				std::snprintf(key, sizeof(key), "sysparam:%d", param_id);
				std::snprintf(line, sizeof(line), "[sysparam] param_id %d (0x%x) is unknown to a PS5: error returned", param_id,
				              static_cast<unsigned>(param_id));
				Common::Live::StatOnce(key, line);
				return SYSTEM_SERVICE_ERROR_PARAMETER;
			}
			v = *answer;
			break;
		}
	}

	LOGF(" %d = %d\n", param_id, v);

	*value = v;

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceParamGetString(int param_id, char* buf, size_t buf_size) {
	PRINT_NAME();

	if (buf == nullptr || buf_size == 0) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	const char* value = nullptr;
	switch (param_id) {
		case PARAM_ID_SYSTEM_NAME: value = "Kyty"; break;
		default: {
			// An id without a string answer: an error for the title to handle, as a console gives for an id it does
			// not have, and one line in live.log. It ended the emulator before.
			LOGF_COLOR(Log::Color::Yellow, " unsupported string param_id %d\n", param_id);
			char key[32], line[96];
			std::snprintf(key, sizeof(key), "sysparam-str:%d", param_id);
			std::snprintf(line, sizeof(line), "[sysparam] unsupported string param_id %d (0x%x): error returned", param_id,
			              static_cast<unsigned>(param_id));
			Common::Live::StatOnce(key, line);
			buf[0] = '\0';
			return SYSTEM_SERVICE_ERROR_PARAMETER;
		}
	}

	const auto len = std::strlen(value);
	if (len + 1 > buf_size) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	std::memcpy(buf, value, len + 1);
	LOGF(" %d = %s\n", param_id, value);

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceReceiveEvent(SystemServiceEvent* event) {
	PRINT_NAME();

	if (event == nullptr) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	std::scoped_lock lock(g_event_mutex);
	if (g_events.empty()) {
		return SYSTEM_SERVICE_ERROR_NO_EVENT; // and the record stays as it is
	}
	std::memset(event->data, 0, sizeof(event->data));
	event->event_type = g_events.front();
	g_events.pop_front();
	LOGF("\t SystemService event = 0x%08x\n", static_cast<uint32_t>(event->event_type));
	return OK;
}

// Graphics::MenuPause (on by default; KYTY_MENU_PAUSE=0 at start or the Home menu's row turns it off): while
// Kyty's Home menu is open the game is told the system UI covers it, as it is for a system dialog and as a console
// tells it while its own menu is up. A title that checks this pauses itself and goes on when the menu closes; one that
// never asks for its status is not affected. Nothing is frozen: the game's threads, sound and rendering run on, so a
// row of the menu that applies live still shows. The same while a menu of the system lies over the title at an app of KytyLink's that plays.

static int KYTY_SYSV_ABI SystemServiceGetStatus(SystemServiceStatus* status) {
	PRINT_NAME();

	if (status == nullptr) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	const auto dialog                  = Dialog::SystemDialog::GetVisualState();
	*status                            = SystemServiceStatus();
	status->is_system_ui_overlaid      = dialog.active;
	if (const bool home = Graphics::GameMenuOpen(); Graphics::MenuPause::Covers(home)) {
		status->is_system_ui_overlaid = true;
		if (home) {
			Common::Live::StatOnce("menu-pause", "[menu] pause with the Home menu: the title asked for its status with the Home menu open and was told the system UI covers it");
		} else {
			Common::Live::StatOnce("menu-pause-app", "[menu] pause with a menu at the app: the title asked for its status meanwhile and was told the system UI covers it");
		}
	}
	status->is_in_background_execution = dialog.background;
	{
		std::scoped_lock lock(g_event_mutex);
		status->event_num = static_cast<int32_t>(g_events.size());
	}

	return OK;
}

static int KYTY_SYSV_ABI
SystemServiceGetDisplaySafeAreaInfo(SystemServiceDisplaySafeAreaInfo* info) {
	PRINT_NAME();

	if (info == nullptr) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	info->ratio = 1.0f;

	return OK;
}

static int KYTY_SYSV_ABI
SystemServiceGetHdrToneMapLuminance(SystemServiceHdrToneMapLuminance* luminance) {
	PRINT_NAME();
	static std::atomic<uint64_t> asks {0};
	Common::Live::CountAsk(asks, "HDR calibration (sceSystemServiceGetHdrToneMapLuminance)");

	if (luminance == nullptr) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	// As a PS5 whose HDR has not been adjusted in the system settings: the console keeps the three
	// adjustment screens' results as 10-bit PQ codes and turns them into nits; without them it reports
	// 637.32 (PQ code 0x2cf) full frame, 981.15 (0x2ff) peak and 0.12494 minimum. The full-frame value
	// is what games tone map most of the picture to: a low one (80 nits before) gives a dim, washed out
	// picture on an HDR display (issue #7).
	// KYTY_HDR_PEAK_NITS / KYTY_HDR_FRAME_NITS / KYTY_HDR_MIN_NITS (libs/hdrCalibration.h) give the display's own
	// values instead, as the console's adjustment would; read once. Without them: what the Home menu's Adjust HDR
	// page saved (libs/hdrCalibrationStore.h: in this run, else its file, read once). None: the answer above, with no
	// log line.
	// While KytyLink's app shows the game in HDR, its screen comes before what was saved here.
	struct Start {
		HdrCalibration::Luminance l;
		std::string               notes;
	};
	static const Start at_start = [] {
		Start start;
		start.l = HdrCalibration::Store::PinnedBySettings()
		              ? HdrCalibration::Resolve(std::getenv("KYTY_HDR_PEAK_NITS"), std::getenv("KYTY_HDR_FRAME_NITS"), std::getenv("KYTY_HDR_MIN_NITS"), &start.notes)
		              : HdrCalibration::Store::Load(HdrCalibration::Store::FileFor(std::getenv("KYTY_MENU_SETTINGS")), &start.notes);
		return start;
	}();
	using From = HdrCalibration::Store::From;
	const auto [calibration, from] = HdrCalibration::Store::AnswerNow(at_start.l);
	static std::atomic_bool said {false};
	if (HdrCalibration::Store::Give(calibration) && (said || from != From::Start || calibration.set || !at_start.notes.empty())) {
		said = true;
		const bool        noted = (from == From::Start || from == From::Settings) && !at_start.notes.empty();
		const char* const where = from == From::App    ? "the app's screen"
		                          : from == From::Page ? "Adjust HDR page, this run"
		                          : !calibration.set   ? "the defaults"
		                          : from == From::Settings ? "from the KYTY_HDR_*_NITS settings" : "from the Adjust HDR page's file";
		char              line[512];
		std::snprintf(line, sizeof(line), "[hdr] calibration answered to the game: peak %.2f, full frame %.2f, minimum %.4f nits (%s)%s%s", static_cast<double>(calibration.peak),
		              static_cast<double>(calibration.frame), static_cast<double>(calibration.min), where, noted ? "; " : "", noted ? at_start.notes.c_str() : "");
		Common::Live::Stat(line);
		std::fprintf(stderr, "%s\n", line);
	}
	luminance->max_full_frame_tone_map_luminance = calibration.frame;
	luminance->max_tone_map_luminance            = calibration.peak;
	luminance->min_tone_map_luminance            = calibration.min;

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceGetNoticeScreenSkipFlag(bool* value) {
	PRINT_NAME();

	if (value == nullptr) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}

	*value = Config::SkipNoticeScreen();

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceDisableNoticeScreenSkipFlagAutoSet() {
	PRINT_NAME();

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceSetNoticeScreenSkipFlag() {
	PRINT_NAME();

	return OK;
}

static int KYTY_SYSV_ABI SystemServicePowerTick() {
	PRINT_NAME();

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceDisableMusicPlayer() {
	return OK;
}

// The counterpart of sceSystemServiceDisableMusicPlayer(). A title can disable the system
// background music player, and this call re-enables it. It's implemented whit a stub and returns 0.
static int KYTY_SYSV_ABI sceSystemServiceReenableMusicPlayer() {
	return OK;
}

static int KYTY_SYSV_ABI SystemServiceDisableMediaPlay() {
	return OK;
}

static int KYTY_SYSV_ABI SystemServiceReenableMediaPlay() {
	return OK;
}

static int KYTY_SYSV_ABI SystemServiceShowDisplaySafeAreaSettings() {
	PRINT_NAME();

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceShowControllerSettings() {
	PRINT_NAME();

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceGetRemoteplayStatus(bool* active) {
	PRINT_NAME();

	if (active == nullptr) {
		return SYSTEM_SERVICE_ERROR_REMOTEPLAY_PARAMETER;
	}

	*active = false;

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceOpenChallengeActivity() {
	PRINT_NAME();

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceOpenTournamentOccurrence() {
	PRINT_NAME();

	return OK;
}

static int KYTY_SYSV_ABI SystemServiceReportAbnormalTermination(const void* info) {
	PRINT_NAME();

	LOGF("\t info = 0x%016" PRIx64 "\n", reinterpret_cast<uint64_t>(info));

	return OK;
}

// What a PS5 fills in (11.60, xXPBSXx's measurement, AnyPS5 PR 16546): 0x40 bytes, the size first, user -1 at 0x0c, zeros. The other fields have no known name.
struct SystemServicePlayerDialogParam {
	uint64_t size;
	uint32_t unknown;
	int32_t  user_id;
	uint8_t  reserved[48];
};
static_assert(sizeof(SystemServicePlayerDialogParam) == 0x40);

static void KYTY_SYSV_ABI SystemServiceInitializePlayerDialogParam(SystemServicePlayerDialogParam* param) {
	PRINT_NAME();

	if (param != nullptr) {
		*param         = {};
		param->size    = sizeof(*param);
		param->user_id = -1;
	}
}

static int KYTY_SYSV_ABI SystemServiceLaunchPlayerDialog() {
	PRINT_NAME();

	return OK;
}

} // namespace SystemService

// sceSystemServiceDeclareReadyForSuspend is exported by library SystemServiceSuspend of module
// SystemService; dev binds imports by library, so it gets its own LIB_VERSION here.
namespace SystemServiceSuspend {

LIB_VERSION("SystemServiceSuspend", 1, "SystemService", 1, 1);

static int KYTY_SYSV_ABI SystemServiceDeclareReadyForSuspend() {
	PRINT_NAME();

	return OK;
}

LIB_DEFINE(InitSystemServiceSuspend_1) {
	LIB_FUNC("EqcPA3ugRP8", SystemServiceSuspend::SystemServiceDeclareReadyForSuspend);
}

} // namespace SystemServiceSuspend

namespace SystemGesture {

LIB_VERSION("SystemGesture", 1, "SystemGesture", 1, 1);

constexpr int SYSTEM_GESTURE_INPUT_TOUCH_PAD = 0;

constexpr int SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT     = -2138505215; /* 0x80890001 */
constexpr int SYSTEM_GESTURE_ERROR_EVENT_DATA_NOT_FOUND = -2138505211; /* 0x80890005 */
constexpr int SYSTEM_GESTURE_ERROR_INVALID_HANDLE       = -2138505210; /* 0x80890006 */

constexpr int32_t SYSTEM_GESTURE_HANDLE = 1;

struct SystemGestureVector2 {
	float x;
	float y;
};

struct SystemGesturePrimitiveTouchEvent {
	int32_t              event_state;
	uint16_t             primitive_id;
	uint8_t              is_updated;
	uint8_t              reserved0;
	SystemGestureVector2 pressed_position;
	SystemGestureVector2 current_position;
	SystemGestureVector2 delta_vector;
	uint64_t             delta_time;
	uint64_t             elapsed_time;
	uint8_t              reserve[32];
};

struct SystemGestureRectangle {
	float   x;
	float   y;
	float   width;
	float   height;
	uint8_t reserve[8];
};

struct SystemGestureTouchRecognizer {
	uint64_t reserve[361];
};

struct SystemGestureTouchRecognizerInformation {
	int32_t                gesture_type;
	SystemGestureRectangle rectangle;
	uint64_t               updated_time;
	uint8_t                reserve[256];
};

struct SystemGestureTouchEvent {
	uint8_t reserve[168];
};

static bool SystemGestureIsValidHandle(int32_t gesture_handle) {
	return gesture_handle == SYSTEM_GESTURE_HANDLE;
}

static int KYTY_SYSV_ABI SystemGestureInitializePrimitiveTouchRecognizer(const void*) {
	return OK;
}

static int KYTY_SYSV_ABI SystemGestureFinalizePrimitiveTouchRecognizer() {
	return OK;
}

static int32_t KYTY_SYSV_ABI SystemGestureOpen(int32_t input_type, const void*) {
	if (input_type != SYSTEM_GESTURE_INPUT_TOUCH_PAD) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}

	return SYSTEM_GESTURE_HANDLE;
}

static int KYTY_SYSV_ABI SystemGestureClose(int32_t gesture_handle) {
	return SystemGestureIsValidHandle(gesture_handle) ? OK : SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
}

static int KYTY_SYSV_ABI SystemGestureResetPrimitiveTouchRecognizer(int32_t gesture_handle) {
	return SystemGestureIsValidHandle(gesture_handle) ? OK : SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
}

static int KYTY_SYSV_ABI SystemGestureUpdatePrimitiveTouchRecognizer(int32_t gesture_handle,
                                                                     const void*) {
	return SystemGestureIsValidHandle(gesture_handle) ? OK : SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
}

static int KYTY_SYSV_ABI SystemGestureGetPrimitiveTouchEvents(
    int32_t gesture_handle, SystemGesturePrimitiveTouchEvent* event_buffer,
    uint32_t capacity_of_buffer, uint32_t* number_of_event) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (number_of_event == nullptr) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}

	*number_of_event = 0;
	if (event_buffer != nullptr && capacity_of_buffer != 0) {
		std::memset(event_buffer, 0, sizeof(SystemGesturePrimitiveTouchEvent));
	}

	return OK;
}

static int KYTY_SYSV_ABI SystemGestureGetPrimitiveTouchEventsCount(int32_t gesture_handle) {
	return SystemGestureIsValidHandle(gesture_handle) ? 0 : SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
}

static int KYTY_SYSV_ABI SystemGestureGetPrimitiveTouchEventByIndex(
    int32_t gesture_handle, uint32_t, SystemGesturePrimitiveTouchEvent* event) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (event != nullptr) {
		std::memset(event, 0, sizeof(SystemGesturePrimitiveTouchEvent));
	}
	return SYSTEM_GESTURE_ERROR_EVENT_DATA_NOT_FOUND;
}

static int KYTY_SYSV_ABI SystemGestureGetPrimitiveTouchEventByPrimitiveID(
    int32_t gesture_handle, uint16_t, SystemGesturePrimitiveTouchEvent* event) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (event != nullptr) {
		std::memset(event, 0, sizeof(SystemGesturePrimitiveTouchEvent));
	}
	return SYSTEM_GESTURE_ERROR_EVENT_DATA_NOT_FOUND;
}

static int KYTY_SYSV_ABI
SystemGestureCreateTouchRecognizer(int32_t gesture_handle, SystemGestureTouchRecognizer* recognizer,
                                   int32_t, const SystemGestureRectangle*, const void*) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (recognizer == nullptr) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}

	std::memset(recognizer, 0, sizeof(SystemGestureTouchRecognizer));

	return OK;
}

static int KYTY_SYSV_ABI SystemGestureAppendTouchRecognizer(
    int32_t gesture_handle, SystemGestureTouchRecognizer* recognizer) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	return (recognizer != nullptr ? OK : SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT);
}

static int KYTY_SYSV_ABI SystemGestureRemoveTouchRecognizer(
    int32_t gesture_handle, SystemGestureTouchRecognizer* recognizer) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	return (recognizer != nullptr ? OK : SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT);
}

static int KYTY_SYSV_ABI SystemGestureResetTouchRecognizer(
    int32_t gesture_handle, SystemGestureTouchRecognizer* recognizer) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (recognizer != nullptr) {
		std::memset(recognizer, 0, sizeof(SystemGestureTouchRecognizer));
	}
	return (recognizer != nullptr ? OK : SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT);
}

static int KYTY_SYSV_ABI SystemGestureGetTouchRecognizerInformation(
    int32_t gesture_handle, const SystemGestureTouchRecognizer* recognizer,
    SystemGestureTouchRecognizerInformation* information) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (recognizer == nullptr || information == nullptr) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}

	std::memset(information, 0, sizeof(SystemGestureTouchRecognizerInformation));

	return OK;
}

static int KYTY_SYSV_ABI SystemGestureUpdateTouchRecognizer(
    int32_t gesture_handle, SystemGestureTouchRecognizer* recognizer) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	return (recognizer != nullptr ? OK : SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT);
}

static int KYTY_SYSV_ABI SystemGestureUpdateAllTouchRecognizer(int32_t gesture_handle) {
	return SystemGestureIsValidHandle(gesture_handle) ? OK : SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
}

static int KYTY_SYSV_ABI SystemGestureUpdateTouchRecognizerRectangle(
    int32_t gesture_handle, SystemGestureTouchRecognizer* recognizer,
    const SystemGestureRectangle* rectangle) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (recognizer == nullptr || rectangle == nullptr) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}
	return OK;
}

static int KYTY_SYSV_ABI SystemGestureGetTouchEvents(int32_t gesture_handle,
                                                     const SystemGestureTouchRecognizer* recognizer,
                                                     SystemGestureTouchEvent* event_buffer,
                                                     uint32_t                 capacity_of_buffer,
                                                     uint32_t*                number_of_event) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (recognizer == nullptr || number_of_event == nullptr) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}

	*number_of_event = 0;
	if (event_buffer != nullptr && capacity_of_buffer != 0) {
		std::memset(event_buffer, 0, sizeof(SystemGestureTouchEvent));
	}

	return OK;
}

static int KYTY_SYSV_ABI SystemGestureGetTouchEventsCount(
    int32_t gesture_handle, const SystemGestureTouchRecognizer* recognizer) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	return (recognizer != nullptr ? 0 : SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT);
}

static int KYTY_SYSV_ABI SystemGestureGetTouchEventByIndex(
    int32_t gesture_handle, const SystemGestureTouchRecognizer* recognizer, uint32_t,
    SystemGestureTouchEvent* event) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (recognizer == nullptr) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}
	if (event != nullptr) {
		std::memset(event, 0, sizeof(SystemGestureTouchEvent));
	}
	return SYSTEM_GESTURE_ERROR_EVENT_DATA_NOT_FOUND;
}

static int KYTY_SYSV_ABI SystemGestureGetTouchEventByEventID(
    int32_t gesture_handle, const SystemGestureTouchRecognizer* recognizer, uint32_t,
    SystemGestureTouchEvent* event) {
	if (!SystemGestureIsValidHandle(gesture_handle)) {
		return SYSTEM_GESTURE_ERROR_INVALID_HANDLE;
	}
	if (recognizer == nullptr) {
		return SYSTEM_GESTURE_ERROR_INVALID_ARGUMENT;
	}
	if (event != nullptr) {
		std::memset(event, 0, sizeof(SystemGestureTouchEvent));
	}
	return SYSTEM_GESTURE_ERROR_EVENT_DATA_NOT_FOUND;
}

LIB_DEFINE(InitSystemGesture_1) {
	LIB_FUNC("qpo-mEOwje0", SystemGesture::SystemGestureOpen);
	LIB_FUNC("j4yXIA2jJ68", SystemGesture::SystemGestureClose);
	LIB_FUNC("3pcAvmwKCvM", SystemGesture::SystemGestureInitializePrimitiveTouchRecognizer);
	LIB_FUNC("3QYCmMlOlCY", SystemGesture::SystemGestureFinalizePrimitiveTouchRecognizer);
	LIB_FUNC("o11J529VaAE", SystemGesture::SystemGestureResetPrimitiveTouchRecognizer);
	LIB_FUNC("GgFMb22sbbI", SystemGesture::SystemGestureUpdatePrimitiveTouchRecognizer);
	LIB_FUNC("L8YmemOeSNY", SystemGesture::SystemGestureGetPrimitiveTouchEvents);
	LIB_FUNC("JhwByySf9FY", SystemGesture::SystemGestureGetPrimitiveTouchEventsCount);
	LIB_FUNC("KAeP0+cQPVU", SystemGesture::SystemGestureGetPrimitiveTouchEventByIndex);
	LIB_FUNC("yBaQ0h9m1NM", SystemGesture::SystemGestureGetPrimitiveTouchEventByPrimitiveID);
	LIB_FUNC("FWF8zkhr854", SystemGesture::SystemGestureCreateTouchRecognizer);
	LIB_FUNC("1MMK0W-kMgA", SystemGesture::SystemGestureAppendTouchRecognizer);
	LIB_FUNC("ELvBVG-LKT0", SystemGesture::SystemGestureRemoveTouchRecognizer);
	LIB_FUNC("oBuH3zFWYIg", SystemGesture::SystemGestureResetTouchRecognizer);
	LIB_FUNC("0KrW5eMnrwY", SystemGesture::SystemGestureGetTouchRecognizerInformation);
	LIB_FUNC("j4h82CQWENo", SystemGesture::SystemGestureUpdateTouchRecognizer);
	LIB_FUNC("wPJGwI2RM2I", SystemGesture::SystemGestureUpdateAllTouchRecognizer);
	LIB_FUNC("4WOA1eTx3V8", SystemGesture::SystemGestureUpdateTouchRecognizerRectangle);
	LIB_FUNC("fLTseA7XiWY", SystemGesture::SystemGestureGetTouchEvents);
	LIB_FUNC("h8uongcBNVs", SystemGesture::SystemGestureGetTouchEventsCount);
	LIB_FUNC("TSKvgSz5ChU", SystemGesture::SystemGestureGetTouchEventByIndex);
	LIB_FUNC("lpsXm7tzeoc", SystemGesture::SystemGestureGetTouchEventByEventID);
}

} // namespace SystemGesture

LIB_DEFINE(InitSystemService_1) {
	LIB_FUNC("JoBqSQt1yyA", SystemService::SystemServiceLoadExec);
	LIB_FUNC("Vo5V8KAwCmk", SystemService::SystemServiceHideSplashScreen);
	LIB_FUNC("fZo48un7LK4", SystemService::SystemServiceParamGetInt);
	LIB_FUNC("SsC-m-S9JTA", SystemService::SystemServiceParamGetString);
	LIB_FUNC("656LMQSrg6U", SystemService::SystemServiceReceiveEvent);
	LIB_FUNC("rPo6tV8D9bM", SystemService::SystemServiceGetStatus);
	LIB_FUNC("1n37q1Bvc5Y", SystemService::SystemServiceGetDisplaySafeAreaInfo);
	LIB_FUNC("mPpPxv5CZt4", SystemService::SystemServiceGetHdrToneMapLuminance);
	LIB_FUNC("3RQ5aQfnstU", SystemService::SystemServiceGetNoticeScreenSkipFlag);
	LIB_FUNC("8Lo6Zv94aho", SystemService::SystemServiceDisableNoticeScreenSkipFlagAutoSet);
	LIB_FUNC("Q3utJvma4Mo", SystemService::SystemServiceSetNoticeScreenSkipFlag);
	LIB_FUNC("XbbJC3E+L5M", SystemService::SystemServicePowerTick);
	LIB_FUNC("x1UB9bwDSOw", SystemService::SystemServiceDisableMusicPlayer);
	LIB_FUNC("9kPCz7Or+1Y", SystemService::sceSystemServiceReenableMusicPlayer);
	LIB_FUNC("64nkF7LGk8w", SystemService::SystemServiceDisableMediaPlay);
	LIB_FUNC("uInYhy7xa+U", SystemService::SystemServiceReenableMediaPlay);
	LIB_FUNC("tPfQU2pD4-M", SystemService::SystemServiceShowDisplaySafeAreaSettings);
	LIB_FUNC("w9wlKcHrmm8", SystemService::SystemServiceShowControllerSettings);
	LIB_FUNC("Getl+RqEhVQ", SystemService::SystemServiceGetRemoteplayStatus);
	LIB_FUNC("sPuK5ic3GD4", SystemService::SystemServiceOpenChallengeActivity);
	LIB_FUNC("gELp9ue2ccQ", SystemService::SystemServiceOpenTournamentOccurrence);
	LIB_FUNC("3s8cHiCBKBE", SystemService::SystemServiceReportAbnormalTermination);
	LIB_FUNC("m5CYKX20wfg", SystemService::SystemServiceInitializePlayerDialogParam);
	LIB_FUNC("uaieF+glFPs", SystemService::SystemServiceLaunchPlayerDialog);
	SystemGesture::InitSystemGesture_1(s);
	SystemServiceSuspend::InitSystemServiceSuspend_1(s);
}

} // namespace Libs
