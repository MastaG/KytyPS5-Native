#include "common/abi.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "kernel/pthread.h"
#include "libs/errno.h"
#include "libs/libs.h"
#include "libs/shareCapture.h"
#include "loader/symbolDatabase.h"
#include "loader/systemContent.h"

#include <SDL3/SDL_filesystem.h>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>

namespace Libs {

LIB_VERSION("Share", 1, "Share", 1, 1);

namespace Share {

constexpr int SHARE_ERROR_INVALID_PARAM = -2120876030; /* 0x81960002 */
constexpr int SHARE_ERROR_NOT_SUPPORTED = -2120876025; /* 0x81960007 */
constexpr int SHARE_REQUEST_ID_INVALID  = -1;

struct ShareCurrentRecordingStatus {
	uint32_t recording_2k_status;
	uint32_t recording_4k_status;
	uint8_t  reserved[8];
};

union ShareCurrentStatus {
	ShareCurrentRecordingStatus recording_status;
	uint8_t                     reserved[16];
};

// As PPSA38500 reads it: the request, 2 for a screenshot, 0 or an error, and in the sixth place its own pointer. It leaves the fourth and the fifth alone; what
// they are is not known, so they are null.
using ShareContentEventCallback = KYTY_SYSV_ABI void (*)(int32_t req_id, int32_t event, int32_t result, const void* unknown4, const void* unknown5, void* user_data);
constexpr int32_t SHARE_EVENT_SCREENSHOT = 2;

static std::mutex                g_callback_mutex;
static ShareContentEventCallback g_callback           = nullptr;
static void*                     g_callback_user_data = nullptr;

struct ScreenshotRequest {
	int32_t                  id = SHARE_REQUEST_ID_INVALID;
	std::shared_ptr<Capture> capture;
};

// <the user's Pictures>/KytyPS5-Native/<title id>/<date>_<time>.jpg
static std::filesystem::path SaveScreenshot(const Picture& picture) {
	const char* pictures = SDL_GetUserFolder(SDL_FOLDER_PICTURES);
	if (pictures == nullptr) {
		return {};
	}
	std::string title_id;
	if (!Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) || title_id.empty()) {
		title_id = "unknown";
	}
	const std::time_t now = std::time(nullptr);
	std::tm           local {};
	localtime_r(&now, &local);
	char name[32] {};
	(void)std::strftime(name, sizeof(name), "%Y-%m-%d_%H-%M-%S", &local);
	return SaveJpeg(picture, std::filesystem::path(pictures) / "KytyPS5-Native" / title_id, name);
}

// A thread of the title's kind, since it runs the title's callback.
static KYTY_SYSV_ABI void* ScreenshotThread(void* arg) {
	const std::unique_ptr<ScreenshotRequest> request(static_cast<ScreenshotRequest*>(arg));

	std::filesystem::path path;
	if (const auto picture = request->capture->Wait(std::chrono::seconds(5))) {
		path = SaveScreenshot(*picture);
	}
	std::fprintf(stderr, "share: screenshot %d: %s\n", request->id, path.empty() ? "not saved" : path.c_str());

	ShareContentEventCallback callback  = nullptr;
	void*                     user_data = nullptr;
	{
		std::lock_guard lock(g_callback_mutex);
		callback  = g_callback;
		user_data = g_callback_user_data;
	}
	if (callback != nullptr) {
		callback(request->id, SHARE_EVENT_SCREENSHOT, path.empty() ? SHARE_ERROR_NOT_SUPPORTED : OK, nullptr, nullptr, user_data);
	}
	return nullptr;
}

static bool share_feature_flag_valid(uint32_t feature_flags) {
	constexpr uint32_t share_feature_flag_all = 0xffffffffu;
	return feature_flags != 0 && (feature_flags & share_feature_flag_all) == feature_flags;
}

static KYTY_SYSV_ABI int ShareCaptureScreenshot(const void* param, int32_t* req_id) {
	PRINT_NAME();

	LOGF("\t param  = 0x%016" PRIx64 "\n"
	     "\t req_id = 0x%016" PRIx64 "\n",
	     reinterpret_cast<uint64_t>(param), reinterpret_cast<uint64_t>(req_id));

	if (param == nullptr || req_id == nullptr) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	static std::atomic<int32_t> last_id {0};
	auto                        request = std::make_unique<ScreenshotRequest>(++last_id, std::make_shared<Capture>());
	const auto                  capture = request->capture;
	*req_id                             = request->id; // before the callback can say it

	LibKernel::Pthread thread = nullptr;
	if (LibKernel::PthreadCreate(&thread, nullptr, ScreenshotThread, request.get(), "SceShareScreenshot") != OK) {
		*req_id = SHARE_REQUEST_ID_INVALID;
		return SHARE_ERROR_NOT_SUPPORTED;
	}
	(void)request.release(); // the thread's now
	LibKernel::PthreadDetach(thread);
	Ask(capture);
	return OK;
}

static KYTY_SYSV_ABI int ShareCaptureScreenshotExtended(const void* extended_param,
                                                        int32_t*    req_id) {
	PRINT_NAME();

	LOGF("\t extended_param = 0x%016" PRIx64 "\n"
	     "\t req_id         = 0x%016" PRIx64 "\n",
	     reinterpret_cast<uint64_t>(extended_param), reinterpret_cast<uint64_t>(req_id));

	if (req_id != nullptr) {
		*req_id = SHARE_REQUEST_ID_INVALID;
	}

	return SHARE_ERROR_NOT_SUPPORTED;
}

static KYTY_SYSV_ABI int ShareCaptureVideoClip(const void* param, int32_t* req_id) {
	PRINT_NAME();

	LOGF("\t param  = 0x%016" PRIx64 "\n"
	     "\t req_id = 0x%016" PRIx64 "\n",
	     reinterpret_cast<uint64_t>(param), reinterpret_cast<uint64_t>(req_id));

	if (req_id != nullptr) {
		*req_id = SHARE_REQUEST_ID_INVALID;
	}

	return SHARE_ERROR_NOT_SUPPORTED;
}

static KYTY_SYSV_ABI int ShareCaptureVideoClipExtended(const void* extended_param,
                                                       int32_t*    req_id) {
	PRINT_NAME();

	LOGF("\t extended_param = 0x%016" PRIx64 "\n"
	     "\t req_id         = 0x%016" PRIx64 "\n",
	     reinterpret_cast<uint64_t>(extended_param), reinterpret_cast<uint64_t>(req_id));

	if (req_id != nullptr) {
		*req_id = SHARE_REQUEST_ID_INVALID;
	}

	return SHARE_ERROR_NOT_SUPPORTED;
}

static KYTY_SYSV_ABI int ShareUnregisterContentEventCallback(void* callback) {
	PRINT_NAME();

	LOGF("\t callback = 0x%016" PRIx64 "\n", reinterpret_cast<uint64_t>(callback));

	std::lock_guard lock(g_callback_mutex);
	g_callback           = nullptr;
	g_callback_user_data = nullptr;

	return OK;
}

static KYTY_SYSV_ABI int ShareOpenMenuForContent(const void* content_id) {
	PRINT_NAME();

	LOGF("\t content_id = 0x%016" PRIx64 "\n", reinterpret_cast<uint64_t>(content_id));

	return SHARE_ERROR_NOT_SUPPORTED;
}

static KYTY_SYSV_ABI int ShareSetScreenshotOverlayImage(const char* file_path, int32_t margin_x,
                                                        int32_t margin_y, int32_t origin) {
	PRINT_NAME();

	LOGF("\t file_path = %s\n"
	     "\t margin_x  = %d\n"
	     "\t margin_y  = %d\n"
	     "\t origin    = %d\n",
	     (file_path != nullptr ? file_path : "<null>"), margin_x, margin_y, origin);

	return OK;
}

static KYTY_SYSV_ABI int ShareSetCaptureSource(uint32_t feature_flags, const void* tap_point) {
	PRINT_NAME();

	LOGF("\t feature_flags = 0x%08" PRIx32 "\n"
	     "\t tap_point     = 0x%016" PRIx64 "\n",
	     feature_flags, reinterpret_cast<uint64_t>(tap_point));

	if (!share_feature_flag_valid(feature_flags)) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	return OK;
}

static KYTY_SYSV_ABI int ShareSetContentParam(const char* content_param) {
	PRINT_NAME();

	LOGF("\t content_param = %s\n", (content_param != nullptr ? content_param : "<null>"));

	if (content_param == nullptr) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	return OK;
}

static KYTY_SYSV_ABI int ShareSetContentParamForApplicationTitle(const char* application_title) {
	PRINT_NAME();

	LOGF("\t application_title = %s\n",
	     (application_title != nullptr ? application_title : "<null>"));

	if (application_title == nullptr) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	return OK;
}

static KYTY_SYSV_ABI int ShareRegisterContentEventCallback(void* callback, void* user_data) {
	PRINT_NAME();

	LOGF("\t callback  = 0x%016" PRIx64 "\n"
	     "\t user_data = 0x%016" PRIx64 "\n",
	     reinterpret_cast<uint64_t>(callback), reinterpret_cast<uint64_t>(user_data));

	std::lock_guard lock(g_callback_mutex);
	g_callback           = reinterpret_cast<ShareContentEventCallback>(callback);
	g_callback_user_data = user_data;

	return OK;
}

static KYTY_SYSV_ABI int ShareGetCurrentStatus(uint32_t feature_flag, ShareCurrentStatus* status) {
	PRINT_NAME();

	LOGF("\t feature_flag = 0x%08" PRIx32 "\n"
	     "\t status       = 0x%016" PRIx64 "\n",
	     feature_flag, reinterpret_cast<uint64_t>(status));

	if (!share_feature_flag_valid(feature_flag) || status == nullptr) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	std::memset(status, 0, sizeof(*status));
	return OK;
}

static KYTY_SYSV_ABI int ShareGetRunningStatus(uint32_t* feature_flags) {
	PRINT_NAME();

	LOGF("\t feature_flags = 0x%016" PRIx64 "\n", reinterpret_cast<uint64_t>(feature_flags));

	if (feature_flags == nullptr) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	*feature_flags = 0;
	return OK;
}

static KYTY_SYSV_ABI int ShareFeaturePermit(uint32_t feature_flags) {
	PRINT_NAME();

	LOGF("\t feature_flags = 0x%08" PRIx32 "\n", feature_flags);

	if (!share_feature_flag_valid(feature_flags)) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	return OK;
}

static KYTY_SYSV_ABI int ShareFeatureProhibit(uint32_t feature_flags) {
	PRINT_NAME();

	LOGF("\t feature_flags = 0x%08" PRIx32 "\n", feature_flags);

	if (!share_feature_flag_valid(feature_flags)) {
		return SHARE_ERROR_INVALID_PARAM;
	}

	return OK;
}

} // namespace Share

LIB_DEFINE(InitShare_1) {
	LIB_FUNC("4jt8pMDudgk", Share::ShareCaptureVideoClip);
	LIB_FUNC("5wjxESwX68I", Share::ShareFeatureProhibit);
	LIB_FUNC("7QZtURYnXG4", Share::ShareSetContentParam);
	LIB_FUNC("8qAJ0Jd58-Q", Share::ShareOpenMenuForContent);
	LIB_FUNC("AcDNpEpoT9U", Share::ShareCaptureVideoClipExtended);
	LIB_FUNC("ErH6tKS7fzE", Share::ShareCaptureScreenshot);
	LIB_FUNC("GQTObcITIXI", Share::ShareCaptureScreenshotExtended);
	LIB_FUNC("KnsfHKmZqFA", Share::ShareUnregisterContentEventCallback);
	LIB_FUNC("ORspsWDXPps", Share::ShareSetContentParamForApplicationTitle);
	LIB_FUNC("QNop2YAtIDE", Share::ShareGetCurrentStatus);
	LIB_FUNC("Sygnk9dr5WQ", Share::ShareRegisterContentEventCallback);
	LIB_FUNC("T64o-315wbg", Share::ShareSetScreenshotOverlayImage);
	LIB_FUNC("YBiIdcDPrxs", Share::ShareFeaturePermit);
	LIB_FUNC("crFxyW3HdK0", Share::ShareGetRunningStatus);
	LIB_FUNC("kCurUZVFqcI", Share::ShareSetCaptureSource);
}

} // namespace Libs
