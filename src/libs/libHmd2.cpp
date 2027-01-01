#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "graphics/guest_gpu/tile.h"
#include "graphics/host_gpu/renderer/image/imageInfo.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/presentation/vrInput.h"
#include "graphics/shader/shaderBindings.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "libs/agc.h"
#include "libs/errno.h"
#include "libs/hmd2.h"
#include "libs/hmd2Picture.h"
#include "libs/libs.h"
#include "loader/symbolDatabase.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>

namespace Libs {

LIB_VERSION("Hmd2", 1, "Hmd2", 1, 1);

namespace Hmd2 {

constexpr int32_t ERROR_ALREADY_INITIALIZED = -1972240383; // 0x8a720001
constexpr int32_t ERROR_NOT_INITIALIZED     = -1972240382; // 0x8a720002
constexpr int32_t ERROR_HANDLE_INVALID                   = -1972240381; // 0x8a720003
constexpr int32_t ERROR_PARAMETER_NULL      = -1972240376; // 0x8a720008
constexpr int32_t ERROR_PARAMETER_INVALID                = -1972240375; // 0x8a720009
constexpr int32_t ERROR_REPROJECTION_ALREADY_INITIALIZED = -1972240372; // 0x8a72000c
constexpr int32_t ERROR_REPROJECTION_IN_VR_MODE = -1972240356; // 0x8a72001c

// Any non-negative value is a valid headset handle.
constexpr int32_t  HMD_HANDLE                    = 0x0f000001;
constexpr int32_t  GAZE_TRACKING_STATUS_DISABLE  = -1;
constexpr int32_t  GAZE_TRACKING_STATUS_ENABLE   = 0; // (as Ekt0re has it in KytyPS5 PR 2646)
constexpr uint32_t VIBRATION_FREQ_MAX            = 25;

struct SceHmd2InitializeParam {
	void*   reserved0;
	uint8_t reserved[8];
};

struct SceHmd2DeviceInformation {
	uint32_t status;
	uint32_t reserve0;
	struct {
		struct {
			uint32_t width;
			uint32_t height;
		} panelResolution;
		struct {
			uint16_t refreshRate90Hz;
			uint16_t refreshRate120Hz;
		} flipToDisplayLatency;
	} deviceInfo;
	uint8_t hmuMount;
	uint8_t lensSeparationDistance;
	uint8_t reserve1[2];
	float   virtualImageDistance;
};

struct SceHmd2FieldOfView {
	float tanOut;
	float tanIn;
	float tanTop;
	float tanBottom;
};

struct SceHmd2ReprojectionInitializeParam {
	void*    pReprojectionBuff;
	void*    pDisplayBuff;
	int32_t  threadPriority;
	int32_t  cpuAffinityMask;
	uint32_t pipeId;
	uint32_t queueId;
	uint32_t type;
	void*    pSeeThroughBuff;
	int32_t  reprojectionTiming;
	uint32_t reserved[5];
};

// (as PPSA01556 fills it: the memory it allocated by the two functions for the sizes)
struct SceHmd2ReprojectionMirroringParam {
	void* pWorkMemory;
	void* pDisplayBuff;
};

struct SceHmd2ReprojectionBuffer {
	const SceHmd2ReprojectionSource* src;
	uint32_t                         srcCount;
};

struct SceHmd2ReprojectionRenderConfig {
	uint32_t syncMode;
	uint32_t phase;
	uint32_t reserved[2];
};

struct SceHmd2ReprojectionParam {
	const void* settings;
	int32_t     settingCount;
	const void* option;
};

struct SceHmd2ReprojectionStatus {
	int64_t  flipArg;
	uint64_t ptcBeginFrame;
	uint64_t ptcSetParam;
	uint64_t ptcRequestFlipToReprojection;
	uint64_t ptcAcceptFlipToReprojection;
	uint64_t ptcReprojectionStart;
	uint64_t ptcReprojectionEnd;
	uint64_t ptcDisplayPredicted;
	uint64_t ptcLastVblank;
	uint64_t ptcLastFlip;
	uint32_t reprojectionCount;
	uint32_t reserved[5];
};

struct SceHmd2GazeGetResultParam {
	uint32_t sizeOfThis;
	int32_t  handle;
	int64_t  flipArg;
};

struct SceHmd2GazeEyeResult {
	int32_t isPupilDiameterValid;
	float   pupilDiameter;
	int32_t isBlink;
};

struct SceHmd2GazeResult {
	uint32_t             sizeOfThis;
	int32_t              status;
	uint64_t             timestamp;
	int32_t              isGazeValid;
	SceFVector3          gazeDirection;
	SceHmd2GazeEyeResult left;
	SceHmd2GazeEyeResult right;
};

struct SceHmd2GazeResultForFoveatedRendering {
	uint32_t    sizeOfThis;
	int32_t     status;
	SceFVector3 gazeDirection;
	uint32_t    reserved;
};

static_assert(sizeof(SceHmd2InitializeParam) == 16);
static_assert(offsetof(SceHmd2InitializeParam, reserved) == 8);
static_assert(sizeof(SceHmd2DeviceInformation) == 28);
static_assert(offsetof(SceHmd2DeviceInformation, deviceInfo) == 8);
static_assert(offsetof(SceHmd2DeviceInformation, hmuMount) == 20);
static_assert(offsetof(SceHmd2DeviceInformation, virtualImageDistance) == 24);
static_assert(sizeof(SceHmd2FieldOfView) == 16);
static_assert(alignof(SceHmd2FieldOfView) == 4);
static_assert(sizeof(SceHmd2ReprojectionInitializeParam) == 72);
static_assert(alignof(SceHmd2ReprojectionInitializeParam) == 8);
static_assert(offsetof(SceHmd2ReprojectionInitializeParam, threadPriority) == 16);
static_assert(offsetof(SceHmd2ReprojectionInitializeParam, type) == 32);
static_assert(offsetof(SceHmd2ReprojectionInitializeParam, pSeeThroughBuff) == 40);
static_assert(offsetof(SceHmd2ReprojectionInitializeParam, reprojectionTiming) == 48);
static_assert(offsetof(SceHmd2ReprojectionInitializeParam, reserved) == 52);
static_assert(sizeof(SceHmd2ReprojectionBuffer) == 16);
static_assert(sizeof(SceHmd2ReprojectionRenderConfig) == 16);
static_assert(sizeof(SceHmd2ReprojectionParam) == 24);
static_assert(offsetof(SceHmd2ReprojectionParam, option) == 16);
static_assert(sizeof(SceHmd2GazeGetResultParam) == 16);
static_assert(offsetof(SceHmd2GazeGetResultParam, flipArg) == 8);
static_assert(sizeof(SceHmd2GazeResult) == 56);
static_assert(offsetof(SceHmd2GazeResult, gazeDirection) == 20);
static_assert(offsetof(SceHmd2GazeResult, right) == 44);
static_assert(sizeof(SceHmd2GazeResultForFoveatedRendering) == 24);
static_assert(offsetof(SceHmd2GazeResultForFoveatedRendering, gazeDirection) == 8);
static_assert(sizeof(SceHmd2ReprojectionStatus) == 104);

static std::atomic<bool> g_initialized = false;
static std::mutex g_reprojection_mutex;
// Kyty's own and not in the work memory the title gives: PPSA01556 frees that memory after sceHmd2ReprojectionTerminate, while a flip on
// another thread may still ask for the mode.
static ReprojectionState               g_reprojection;
static std::atomic<ReprojectionState*> g_reprojection_state {nullptr}; // null: not initialized

ReprojectionState* GetReprojectionState() {
	return g_reprojection_state.load(std::memory_order_acquire);
}

bool InVrMode() {
	const auto* state = GetReprojectionState();
	return state != nullptr && state->output_mode.load() != 0;
}

static Graphics::SizeAlign ReprojectionDisplaySize() {
	// The host display target is one uncompressed tiled 10-bit panel surface.
	Graphics::TileSizeAlign size {};
	Graphics::TileGetTextureTotalSize(Graphics::Prospero::BufferFormat::k10_10_10_2UNorm,
	                                  PANEL_WIDTH, PANEL_HEIGHT, 1, 1,
	                                  Graphics::Prospero::TileMode::kRenderTarget, false, size);
	EXIT_IF(size.size == 0 || size.align == 0);
	return {size.size, size.align};
}

static int32_t KYTY_SYSV_ABI Hmd2Initialize(const SceHmd2InitializeParam* param) {
	PRINT_NAME();
	if (param == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	if (g_initialized.exchange(true)) {
		return ERROR_ALREADY_INITIALIZED;
	}
	LOGF("Hmd2: initialized, virtual headset=%s\n", Config::VrEnabled() ? "enabled" : "disabled");
	return OK;
}

static int32_t KYTY_SYSV_ABI Hmd2Terminate() {
	PRINT_NAME();
	return g_initialized.exchange(false) ? OK : ERROR_NOT_INITIALIZED;
}

static int32_t KYTY_SYSV_ABI Hmd2GetDeviceInformation(SceHmd2DeviceInformation* info) {
	PRINT_NAME();
	if (info == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	*info = {};
	if (!g_initialized.load()) {
		return ERROR_NOT_INITIALIZED;
	}
	const auto headset = Vr::HeadsetNow();
	// Titles ask this all the time and change between the TV and the headset by it: said when the answer changes.
	static std::atomic<int> told {-1};
	if (told.exchange(static_cast<int>(headset)) != static_cast<int>(headset)) {
		std::fprintf(stderr, "Hmd2: the title is told: %s\n", headset == Vr::HeadsetState::Worn ? "the headset is worn" : headset == Vr::HeadsetState::NotWorn ? "the headset is not worn" : "no headset");
	}
	if (headset != Vr::HeadsetState::Absent) {
		// READY; the lens separation and the field of view are the headset's (vrInput.h).
		info->hmuMount               = headset == Vr::HeadsetState::Worn ? 1 : 0;
		info->lensSeparationDistance = static_cast<uint8_t>(std::lround(Vr::ReadOptics().eye_offset_m * 2000.0f));
		// Headset characteristics: 4000x2040 panel and 2 m virtual image distance.
		info->deviceInfo.panelResolution = {PANEL_WIDTH, PANEL_HEIGHT};
		info->virtualImageDistance       = 2.0f;
		// Host presentation has no emulated headset scan-out delay; latency remains zero.
	} else {
		info->status = 2; // SCE_HMD2_DEVICE_STATUS_NOT_DETECTED
	}
	LOGF("Hmd2: device status=%u panel=%ux%u mounted=%u\n", info->status,
	     info->deviceInfo.panelResolution.width, info->deviceInfo.panelResolution.height,
	     info->hmuMount);
	return OK;
}

static int32_t KYTY_SYSV_ABI Hmd2GetDeviceInformationByHandle(int32_t                   handle,
                                                              SceHmd2DeviceInformation* info) {
	PRINT_NAME();
	return handle == HMD_HANDLE ? Hmd2GetDeviceInformation(info) : ERROR_HANDLE_INVALID;
}

static int32_t KYTY_SYSV_ABI Hmd2GetFieldOfViewWithoutHandle(SceHmd2FieldOfView* fov) {
	PRINT_NAME();
	if (!g_initialized.load()) {
		return ERROR_NOT_INITIALIZED;
	}
	if (fov == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	const auto optics = Vr::ReadOptics();
	*fov              = {optics.out, optics.in, optics.top, optics.bottom};
	LOGF("Hmd2: FOV tangents out=%f in=%f top=%f bottom=%f\n", fov->tanOut, fov->tanIn,
	     fov->tanTop, fov->tanBottom);
	return OK;
}

static int32_t KYTY_SYSV_ABI Hmd2GetFieldOfView(int32_t handle, SceHmd2FieldOfView* fov) {
	PRINT_NAME();
	return handle == HMD_HANDLE ? Hmd2GetFieldOfViewWithoutHandle(fov) : ERROR_HANDLE_INVALID;
}

static Graphics::SizeAlign KYTY_SYSV_ABI Hmd2ReprojectionQueryBufferSizeAlign() {
	const Graphics::SizeAlign size {sizeof(ReprojectionState), alignof(ReprojectionState)};
	LOGF("Hmd2: reprojection work size=%" PRIu64 " alignment=%zu\n", size.m_size, size.m_align);
	return size;
}

static Graphics::SizeAlign KYTY_SYSV_ABI Hmd2ReprojectionQueryDisplayBufferSizeAlign() {
	const auto size = ReprojectionDisplaySize();
	LOGF("Hmd2: reprojection display size=%" PRIu64 " alignment=%zu\n", size.m_size,
	     size.m_align);
	return size;
}

static int32_t KYTY_SYSV_ABI
Hmd2ReprojectionInitialize(const SceHmd2ReprojectionInitializeParam* param, void*) {
	std::scoped_lock lock {g_reprojection_mutex};
	if (GetReprojectionState() != nullptr) {
		return ERROR_REPROJECTION_ALREADY_INITIALIZED;
	}
	if (param == nullptr || param->pReprojectionBuff == nullptr || param->pDisplayBuff == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	EXIT_NOT_IMPLEMENTED(param->pSeeThroughBuff != nullptr);
	const auto display_size = ReprojectionDisplaySize();
	const auto timing       = param->reprojectionTiming != 0 ? static_cast<uint32_t>(param->reprojectionTiming) : REPROJECTION_TIMING_US;
	g_reprojection.output_mode.store(0);
	g_reprojection.timing_us.store(timing, std::memory_order_relaxed);
	g_reprojection_state.store(&g_reprojection, std::memory_order_release);
	LOGF("Hmd2: reprojection initialized work=%p display=%p size=%" PRIu64 " timing=%u\n",
	     param->pReprojectionBuff, param->pDisplayBuff, display_size.m_size, timing);
	return OK;
}

static void LeaveVrMode(ReprojectionState& state) {
	if (state.output_mode.exchange(0) != 0) {
		std::fprintf(stderr, "Hmd2: VR mode off\n");
		Vr::HeadsetShowsNothing();
	}
}

// Leaves VR mode, too, if the title did not. PPSA01556 calls it when it goes back to the TV and initializes anew for the next time.
static int32_t KYTY_SYSV_ABI Hmd2ReprojectionTerminate() {
	PRINT_NAME();
	std::scoped_lock lock {g_reprojection_mutex};
	auto*            state = GetReprojectionState();
	if (state == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	LeaveVrMode(*state);
	g_reprojection_state.store(nullptr, std::memory_order_release);
	return OK;
}

// Mirroring: the console shows the headset's picture on the TV, from memory of the title's. Kyty's TV shows it in VR mode anyway (videoOut.cpp,
// HeadsetOnTv) and needs none, so the sizes are only the least a title can allocate, not a console's.
static Graphics::SizeAlign KYTY_SYSV_ABI Hmd2ReprojectionGetMirroringSizeAlign() {
	PRINT_NAME();
	return {0x10000, 0x10000};
}

// Without a mirrored picture a title draws the TV's own: that one is not shown in VR mode.
static int32_t KYTY_SYSV_ABI Hmd2ReprojectionEnableMirroring(const SceHmd2ReprojectionMirroringParam* param) {
	PRINT_NAME();
	if (GetReprojectionState() == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	return param != nullptr && param->pWorkMemory != nullptr && param->pDisplayBuff != nullptr ? OK : ERROR_PARAMETER_NULL;
}

static int32_t KYTY_SYSV_ABI Hmd2ReprojectionDisableMirroring() {
	PRINT_NAME();
	return GetReprojectionState() != nullptr ? OK : ERROR_REPROJECTION_NOT_INITIALIZED;
}

static int32_t KYTY_SYSV_ABI Hmd2ReprojectionEnableVrMode(uint64_t output_mode) {
	auto* state = GetReprojectionState();
	if (state == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	if (output_mode != OUTPUT_MODE_89_91HZ && output_mode != OUTPUT_MODE_119_88HZ) {
		return VideoOut::VIDEO_OUT_ERROR_INVALID_VALUE;
	}
	if (Vr::HeadsetNow() == Vr::HeadsetState::Absent) { // (as sceHmd2GetDeviceInformation says)
		return VideoOut::VIDEO_OUT_ERROR_NO_DEVICE;
	}
	uint64_t expected = 0;
	if (!state->output_mode.compare_exchange_strong(expected, output_mode)) {
		return ERROR_REPROJECTION_IN_VR_MODE;
	}
	std::fprintf(stderr, "Hmd2: VR mode on, %s Hz\n", output_mode == OUTPUT_MODE_119_88HZ ? "119.88" : "89.91");
	return OK;
}

// PPSA01317 calls it when the headset is taken off, and enables VR mode again when it is put on. Its answer outside VR
// mode is not known: OK here.
static int32_t KYTY_SYSV_ABI Hmd2ReprojectionDisableVrMode() {
	PRINT_NAME();
	auto* state = GetReprojectionState();
	if (state == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	LeaveVrMode(*state);
	return OK;
}

static int32_t KYTY_SYSV_ABI Hmd2Open(int32_t user_id, int32_t type, int32_t index,
                                      const void* param) {
	PRINT_NAME();
	if (!g_initialized.load()) {
		return ERROR_NOT_INITIALIZED;
	}
	if (user_id != Config::GetUserId() || type != 0 || index != 0 || param != nullptr) {
		return ERROR_PARAMETER_INVALID;
	}
	return HMD_HANDLE;
}

// The one headset keeps its handle: a title that closes it opens it again.
static int32_t KYTY_SYSV_ABI Hmd2Close(int32_t handle) {
	PRINT_NAME();
	if (!g_initialized.load()) {
		return ERROR_NOT_INITIALIZED;
	}
	return handle == HMD_HANDLE ? OK : ERROR_HANDLE_INVALID;
}

static int32_t KYTY_SYSV_ABI Hmd2SetVibration(int32_t handle, int32_t frequency) {
	PRINT_NAME();
	if (handle != HMD_HANDLE) {
		return ERROR_HANDLE_INVALID;
	}
	// A disconnected headset accepts any frequency.
	return Vr::HeadsetNow() != Vr::HeadsetState::Absent && static_cast<uint32_t>(frequency) > VIBRATION_FREQ_MAX
	           ? ERROR_PARAMETER_INVALID
	           : OK;
}

// The picture the title works on: from sceHmd2ReprojectionBeginFrame.
static std::atomic<int64_t> g_open_picture {0};

static int32_t KYTY_SYSV_ABI Hmd2ReprojectionBeginFrame(int64_t flip_arg) {
	PRINT_NAME();
	LOGF("\t flip_arg = %" PRId64 "\n", flip_arg);
	g_open_picture.store(flip_arg, std::memory_order_relaxed);
	TraceFrame("BeginFrame", flip_arg);
	return OK;
}

// Microseconds of process time, the clock VrTracker2 predicts poses for. The headset shows a frame
// one refresh after it begins.
static int32_t KYTY_SYSV_ABI Hmd2ReprojectionGetPredictedDisplayTime(int64_t   flip_arg,
                                                                     uint64_t* timestamp) {
	PRINT_NAME();
	if (timestamp == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	const auto* state = GetReprojectionState();
	const bool  fast  = state != nullptr && state->output_mode.load() == OUTPUT_MODE_119_88HZ;
	*timestamp        = LibKernel::KernelGetProcessTime() + (fast ? 8342 : 11122);
	LOGF("\t flip_arg = %" PRId64 ", time = %" PRIu64 "\n", flip_arg, *timestamp);
	TraceFrame("DisplayTime", flip_arg, *timestamp);
	return OK;
}

static int32_t KYTY_SYSV_ABI Hmd2ReprojectionSetRenderConfig(SceHmd2ReprojectionRenderConfig config,
                                                             const void* option) {
	PRINT_NAME();
	LOGF("\t sync_mode = %u, phase = %u\n", config.syncMode, config.phase);
	if (GetReprojectionState() == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	return option != nullptr ? ERROR_PARAMETER_INVALID : OK;
}

static FlipPictures     g_flip_pictures;
static Vr::HeadReadings g_heads;
static std::atomic_bool g_stereo_seen {false};

void KeepHead(int64_t flip_arg, const Vr::HeadReading& head, bool to_come) {
	g_heads.Keep(PictureOfReading(flip_arg, g_open_picture.load(std::memory_order_relaxed)), head, LibKernel::KernelGetProcessTime(), to_come);
}


// What cannot be shown is said, each reason once a run.
static void SayNotShown(const char* where, const char* why) {
	static std::mutex                 mutex;
	static std::set<std::string_view> said; // (all of them are literals)
	std::scoped_lock                  lock {mutex};
	if (said.insert(why).second) {
		Log::WriteToConsoleAndLog(fmt::format("Hmd2: {}: not shown: {}\n", where, why));
	}
}

// KYTY_VR_LAYERS=0: of a title's picture only the first layer is shown. =room (test): panels are fixed to the room, where the title counts from, and
// not to the head.
enum class LayersMode { Off, Head, Room };
static LayersMode Layers() {
	const char*            e    = std::getenv("KYTY_VR_LAYERS");
	const std::string_view mode = e != nullptr ? e : "";
	return mode == "0" ? LayersMode::Off : mode == "room" ? LayersMode::Room : LayersMode::Head;
}

// KYTY_VR_TRACE=1: layer `number` of `count` of a picture as it lies in memory, whenever its type changes and at every 300th call, at most 30 times a
// run. 472 bytes are what PPSA01317 fills.
static void TraceLayer(int32_t index, int64_t flip_arg, int32_t number, int32_t count, const void* layer, size_t size) {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_TRACE");
		return e != nullptr && e[0] == '1';
	}();
	if (!on) {
		return;
	}
	std::array<uint32_t, 118> w {};
	std::memcpy(w.data(), layer, std::min(size, sizeof(w)));
	static std::mutex mutex;
	struct Seen {
		uint32_t type = 0, calls = 0, lines = 0;
	};
	static std::array<Seen, 8> all;
	std::scoped_lock           lock {mutex};
	auto&                      seen = all[std::min<size_t>(static_cast<size_t>(number), all.size() - 1)];
	if ((w[0] == seen.type && ++seen.calls % 300 != 0) || seen.lines >= 30) {
		return;
	}
	seen.type = w[0];
	seen.lines++;
	std::string text = fmt::format("vr trace: buffer {} flip_arg {} layer {} of {}:", index, flip_arg, number + 1, count);
	for (size_t i = 0; i < w.size(); i++) {
		if (w[i] != 0) {
			const float f = std::bit_cast<float>(w[i]);
			text += std::abs(f) > 1e-5f && std::abs(f) < 1e6f ? fmt::format(" +{:x}={:08x}({:.5g})", i * 4, w[i], f) : fmt::format(" +{:x}={:08x}", i * 4, w[i]);
		}
	}
	std::fprintf(stderr, "%s\n", text.c_str());
}

// The head a picture was drawn for, and what the log says about it and its field of view.
static void GiveHead(const char* where, int64_t flip_arg, ReprojectionPicture& picture) {
	picture.head = g_heads.Find(flip_arg);
	if (picture.drawn && picture.head) {
		const auto& drawn = *picture.drawn;
		const auto& given = picture.head->optics;
		// Said again when it is another by 0.02, and 30 times at most: the Steam Frame gives slightly other lenses with every picture.
		static std::mutex           mutex;
		static std::array<float, 2> told {};
		static int                  lines = 0;
		const std::array<float, 2>  now {drawn.out + drawn.in, given.out + given.in};
		std::scoped_lock            lock {mutex};
		if (lines < 30 && (std::abs(now[0] - told[0]) > 0.02f || std::abs(now[1] - told[1]) > 0.02f)) {
			told = now;
			lines++;
			std::fprintf(stderr, "Hmd2: the title draws for %.3f out, %.3f in, %.3f up, %.3f down; the headset has %.3f, %.3f, %.3f, %.3f; eyes %.1f mm apart\n", drawn.out, drawn.in,
			             drawn.top, drawn.bottom, given.out, given.in, given.top, given.bottom, given.eye_offset_m * 2000.0f);
		}
	}
	if (picture.stereo) {
		g_stereo_seen = true;
		if (!picture.head) {
			SayNotShown(where, "the head pose of this picture is not known: the last one is used");
		}
	}
	TraceFrame("SetParam", flip_arg, picture.head ? picture.head->state : 0);
}

// As SetParam, with the layers' textures: what the flip of buffer `index` with this argument shows. PPSA01317 gives
// its film and menus this way, as one flat texture in the memory it registered as eye textures.
static int32_t KYTY_SYSV_ABI Hmd2ReprojectionSetParamWithBuffer(int32_t index, int64_t flip_arg,
                                                                const SceHmd2ReprojectionParam* param,
                                                                const void*                     option) {
	PRINT_NAME();
	if (GetReprojectionState() == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	if (param == nullptr || param->settings == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	LOGF("\t index = %d, flip_arg = %" PRId64 ", layers = %d\n", index, flip_arg, param->settingCount);
	if (option != nullptr || param->settingCount < 1) {
		return ERROR_PARAMETER_INVALID;
	}
	if (param->settingCount > 1) {
		SayNotShown("sceHmd2ReprojectionSetParamWithBuffer", "layers after the first one");
	}
	TraceLayer(index, flip_arg, 0, param->settingCount, param->settings, 472);
	SceHmd2ReprojectionSettingHead head {};
	std::memcpy(&head, param->settings, sizeof(head));
	ReprojectionPicture picture;
	const char*         why = "";
	if (!ReadReprojectionPicture(head.layerType, head.textures, picture, &why)) {
		SayNotShown("sceHmd2ReprojectionSetParamWithBuffer", why);
	}
	if (picture.count == 2) {
		SceHmd2ReprojectionSettingVr3d layer {};
		std::memcpy(&layer, param->settings, sizeof(layer));
		const char* problem = nullptr;
		picture.spread_from = FindSpreadTables(layer, &problem);
		if (problem != nullptr) {
			SayNotShown("sceHmd2ReprojectionSetParamWithBuffer", problem);
		}
	}
	picture.drawn = DrawnFieldOfView(param->settings);
	GiveHead("sceHmd2ReprojectionSetParamWithBuffer", flip_arg, picture);
	VideoOut::ReserveHeadsetPicture(index, picture);
	g_flip_pictures.Set(index, flip_arg, picture); // (without textures when it cannot be shown: the flip is black)
	return OK;
}

// As SetParamWithBuffer without textures: the flip shows those the buffer was registered with, for the head and the field of view said here.
// PPSA01556 gives all its pictures so.
static int32_t KYTY_SYSV_ABI Hmd2ReprojectionSetParam(int32_t index, int64_t flip_arg,
                                                      const SceHmd2ReprojectionParam* param,
                                                      const void*                     option) {
	PRINT_NAME();
	if (GetReprojectionState() == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	if (param == nullptr || param->settings == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	LOGF("\t index = %d, flip_arg = %" PRId64 ", layers = %d\n", index, flip_arg, param->settingCount);
	if (option != nullptr) {
		return ERROR_PARAMETER_INVALID;
	}
	const auto* layers = static_cast<const SceHmd2ReprojectionParamVr3d*>(param->settings);
	const auto  count  = std::min(param->settingCount, static_cast<int32_t>(REPROJECTION_MAX_SOURCE_COUNT));
	const auto  mode   = Layers();
	if (param->settingCount > 1 && (count < param->settingCount || mode == LayersMode::Off)) {
		SayNotShown("sceHmd2ReprojectionSetParam", mode == LayersMode::Off ? "layers after the first one (KYTY_VR_LAYERS=0)" : "layers after the fifth one");
	}
	for (int32_t i = 0; i < count; i++) {
		TraceLayer(index, flip_arg, i, param->settingCount, layers + i, sizeof(SceHmd2ReprojectionParamVr3d));
	}
	ReprojectionPicture picture;
	picture.registered = true;
	if (count > 0) {
		SceHmd2ReprojectionParamVr3d first {};
		std::memcpy(&first.layerType, layers, sizeof(first.layerType));
		if (first.layerType == REPROJECTION_LAYER_TYPE_VR3D) { // (a flat one is shorter)
			std::memcpy(&first, layers, sizeof(first));
		}
		picture.stereo = first.layerType == REPROJECTION_LAYER_TYPE_VR3D;
		picture.drawn  = DrawnFieldOfView<SceHmd2ReprojectionParamVr3d>(layers);
		GiveHead("sceHmd2ReprojectionSetParam", flip_arg, picture);
		for (int32_t i = 1; i < count && mode != LayersMode::Off; i++) {
			auto&       layer = picture.layers[picture.layer_count];
			const char* why   = nullptr;
			if (!ReadLayerParam(layers + i, first, layer, &why)) {
				SayNotShown("sceHmd2ReprojectionSetParam", why);
				continue;
			}
			if (mode == LayersMode::Room && layer.type == REPROJECTION_LAYER_TYPE_PANEL) {
				Vr::VrPose head {true};
				std::copy_n(first.orientation, 4, head.orientation);
				std::copy_n(first.position, 3, head.position);
				layer.pose = Vr::Compose(Vr::Inverse(head), layer.pose);
			}
			picture.layer_count++;
		}
	}
	g_flip_pictures.Set(index, flip_arg, picture);
	return OK;
}

void DropFlipPictures() {
	g_flip_pictures.Clear();
}

void TraceFrame(const char* what, int64_t flip_arg, uint64_t value) {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_TRACE");
		return e != nullptr && e[0] == '1';
	}();
	static std::atomic<uint32_t> lines {0};
	if (on && g_stereo_seen && lines.fetch_add(1, std::memory_order_relaxed) < 400) {
		std::fprintf(stderr, "vr frame [%" PRIu64 "] %s flip_arg %" PRId64 " value %" PRIu64 " thread %zx\n", LibKernel::KernelGetProcessTime(), what,
		             flip_arg, value, std::hash<std::thread::id> {}(std::this_thread::get_id()) & 0xffffu);
	}
}

// The foveation tables of a picture that flips now.
static void ReadSpread(ReprojectionPicture& picture) {
	if (!picture.spread_from) {
		return;
	}
	// The title gave their addresses some pictures ago; one that ends, or leaves the headset, may have given the memory back.
	const char* problem = nullptr;
	bool        there   = true;
	for (const auto& eye: picture.spread_from->at) {
		for (const auto& table: eye) {
			there = there && LibKernel::Memory::IsGuestReadable(reinterpret_cast<uint64_t>(table.data()), table.size_bytes());
		}
	}
	if (there) {
		picture.spread = ReadSpreadTables(*picture.spread_from, &problem);
	} else {
		problem = "foveation tables whose memory is gone: the picture stays as it was drawn";
	}
	if (problem != nullptr) {
		SayNotShown("a headset flip", problem);
	}
}

ReprojectionPicture TakeFlipPicture(int32_t index, int64_t flip_arg, const ReprojectionPicture& registered) {
	TraceFrame("Flip", flip_arg);
	ReprojectionPicture given;
	const bool          any = g_flip_pictures.Take(index, flip_arg, given);
	ReprojectionPicture out = any && !given.registered ? std::move(given) : registered;
	out.layer_count         = 0; // (a buffer's other layers are shown when they are named)
	if (any && given.registered) {
		out.head        = given.head;
		out.drawn       = given.drawn;
		const char* why = nullptr;
		JoinLayers(given, registered, out, &why);
		// As with the tables below: the title may have given the memory back since it registered the buffer.
		const auto shown = std::remove_if(out.layers.begin(), out.layers.begin() + out.layer_count, [&](const ReprojectionLayer& layer) {
			for (const auto& words: layer.textures) {
				Graphics::ShaderTextureResource texture;
				std::memcpy(texture.fields, words.data(), sizeof(texture.fields));
				if (!LibKernel::Memory::IsGuestReadable(texture.Base40(), layer.bytes)) {
					why = "a layer over the picture whose memory is gone";
					return true;
				}
			}
			return false;
		});
		out.layer_count = static_cast<uint32_t>(shown - out.layers.begin());
		if (why != nullptr) {
			SayNotShown("a headset flip", why);
		}
	}
	ReadSpread(out);
	return out;
}

// No reprojection pass runs on the host, so every status field is zero.
static int32_t KYTY_SYSV_ABI Hmd2ReprojectionGetStatus(SceHmd2ReprojectionStatus* status) {
	PRINT_NAME();
	if (GetReprojectionState() == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	if (status == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	*status = {};
	return OK;
}

// Where the eyes look, from the headset: a title places the sharp part of its foveated picture there. Without an eye
// tracker DISABLE, which a PS5 also returns when the user turned eye tracking off, and the display's center.
template <typename Result>
static int32_t GazeResult(const SceHmd2GazeGetResultParam* param, Result* result) {
	if (param == nullptr || result == nullptr) {
		return ERROR_PARAMETER_NULL;
	}
	if (param->sizeOfThis != sizeof(*param) || result->sizeOfThis != sizeof(*result)) {
		return ERROR_PARAMETER_INVALID;
	}
	if (param->handle != HMD_HANDLE) {
		return ERROR_HANDLE_INVALID;
	}
	*result               = {};
	result->sizeOfThis    = sizeof(*result);
	result->status        = GAZE_TRACKING_STATUS_DISABLE;
	result->gazeDirection = {0.0f, 0.0f,
	                         -1.0f}; // The display center; +z points away from the lens.
	if (const auto gaze = Vr::ReadGaze(); Config::VrEnabled() && gaze.valid) {
		result->status        = GAZE_TRACKING_STATUS_ENABLE;
		result->gazeDirection = {gaze.direction[0], gaze.direction[1], gaze.direction[2]};
		if constexpr (std::is_same_v<Result, SceHmd2GazeResult>) {
			result->isGazeValid = 1;
		}
	}
	return OK;
}

static int32_t KYTY_SYSV_ABI Hmd2GazeGetResult(const SceHmd2GazeGetResultParam* param,
                                               SceHmd2GazeResult*               result) {
	PRINT_NAME();
	const auto error = GazeResult(param, result);
	if (error == OK) {
		result->timestamp = LibKernel::KernelGetProcessTime();
	}
	return error;
}

static int32_t KYTY_SYSV_ABI Hmd2GazeGetResultForFoveatedRendering(
    const SceHmd2GazeGetResultParam* param, SceHmd2GazeResultForFoveatedRendering* result) {
	PRINT_NAME();
	return GazeResult(param, result);
}

bool GetRegisteredPicture(const void* reprojection_buffer, ReprojectionPicture& out) {
	const auto* buffer = static_cast<const SceHmd2ReprojectionBuffer*>(reprojection_buffer);
	if (buffer == nullptr || buffer->src == nullptr || buffer->srcCount == 0 ||
	    buffer->srcCount > REPROJECTION_MAX_SOURCE_COUNT) {
		return false;
	}
	const char* why = "";
	if (!ReadReprojectionPicture(buffer->src->layerType, buffer->src->data, out, &why)) {
		SayNotShown("a registered reprojection buffer", why);
		return false;
	}
	const char* problem = nullptr;
	out.spread_from     = FindSpreadTables(*buffer->src, &problem);
	if (problem != nullptr) {
		SayNotShown("a registered reprojection buffer", problem);
	}
	for (uint32_t i = 1; i < buffer->srcCount && out.stereo && Layers() != LayersMode::Off; i++) {
		auto& layer = out.layers[out.layer_count];
		if (!ReadRegisteredLayer(buffer->src[i], i, layer, &why)) {
			SayNotShown("a registered reprojection buffer", why);
			continue;
		}
		for (const auto& words: layer.textures) {
			Graphics::ShaderTextureResource texture;
			std::memcpy(texture.fields, words.data(), sizeof(texture.fields));
			Graphics::TileSizeAlign size {};
			Graphics::TileGetTextureTotalSize(texture.Format(), layer.width, layer.height, 1, 1, texture.TileMode(), false, size);
			layer.bytes = std::max(layer.bytes, size.size * (uint64_t {texture.BaseArray5()} + 1));
		}
		out.layer_count++;
	}
	return true;
}

static int32_t KYTY_SYSV_ABI Hmd2ReprojectionSetTiming(int32_t timing) {
	auto* state = GetReprojectionState();
	if (state == nullptr) {
		return ERROR_REPROJECTION_NOT_INITIALIZED;
	}
	EXIT_NOT_IMPLEMENTED(timing < 2000 || timing > 7000);
	const auto rounded = static_cast<uint32_t>((timing + 99) / 100 * 100);
	state->timing_us.store(rounded, std::memory_order_release);
	LOGF("Hmd2: reprojection timing=%u us\n", rounded);
	return OK;
}

} // namespace Hmd2

LIB_DEFINE(InitHmd2_1) {
	LIB_FUNC("c812oYs7Vsc", Hmd2::Hmd2Initialize);
	LIB_FUNC("QU2M1pPNbaY", Hmd2::Hmd2Terminate);
	LIB_FUNC("bIi4YUfSRys", Hmd2::Hmd2GetDeviceInformation);
	LIB_FUNC("4BlE4IPXP0Q", Hmd2::Hmd2GetDeviceInformationByHandle);
	LIB_FUNC("E+b+c1Idyew", Hmd2::Hmd2GetFieldOfView);
	LIB_FUNC("gF8+lvc7GuQ", Hmd2::Hmd2GetFieldOfViewWithoutHandle);
	LIB_FUNC("U-CnbmeyYaA", Hmd2::Hmd2ReprojectionQueryBufferSizeAlign);
	LIB_FUNC("-C2nkoEYOnU", Hmd2::Hmd2ReprojectionQueryDisplayBufferSizeAlign);
	LIB_FUNC("C0rPwER-yxg", Hmd2::Hmd2ReprojectionInitialize);
	LIB_FUNC("4Q11W4M2h5Q", Hmd2::Hmd2ReprojectionTerminate);
	LIB_FUNC("Pb1d+j-bBSc", Hmd2::Hmd2ReprojectionGetMirroringSizeAlign); // the work memory
	LIB_FUNC("wEO+gMHs9NU", Hmd2::Hmd2ReprojectionGetMirroringSizeAlign); // the display buffer
	LIB_FUNC("Qx7SkcgAzok", Hmd2::Hmd2ReprojectionEnableMirroring);
	LIB_FUNC("asilo8VNGvg", Hmd2::Hmd2ReprojectionDisableMirroring);
	LIB_FUNC("VVvFh51o20s", Hmd2::Hmd2ReprojectionEnableVrMode);
	LIB_FUNC("wj1kOyNF4vM", Hmd2::Hmd2ReprojectionDisableVrMode);
	LIB_FUNC("FkQX7rjFomk", Hmd2::Hmd2ReprojectionSetTiming);
	LIB_FUNC("f3kPeoTZnIE", Hmd2::Hmd2Open);
	LIB_FUNC("oPhtjySuHa8", Hmd2::Hmd2Close);
	LIB_FUNC("Al4qjNREVQQ", Hmd2::Hmd2SetVibration);
	LIB_FUNC("Ocf081WpBpA", Hmd2::Hmd2ReprojectionBeginFrame);
	LIB_FUNC("SVEG+1D7qHA", Hmd2::Hmd2ReprojectionGetPredictedDisplayTime);
	LIB_FUNC("hA9LshbSkzw", Hmd2::Hmd2ReprojectionSetRenderConfig);
	LIB_FUNC("xMo9ENEu2E0", Hmd2::Hmd2ReprojectionSetParam);
	LIB_FUNC("QxBJF-G2v5k", Hmd2::Hmd2ReprojectionSetParamWithBuffer);
	LIB_FUNC("8GkaY2B7opM", Hmd2::Hmd2ReprojectionGetStatus);
	LIB_FUNC("lAoFUedcfqA", Hmd2::Hmd2GazeGetResult);
	LIB_FUNC("retc+-uRMhk", Hmd2::Hmd2GazeGetResultForFoveatedRendering);
}

} // namespace Libs
