#include "common/abi.h"
#include "common/logging/log.h"
#include "graphics/presentation/vrInput.h"
#include "kernel/pthread.h"
#include "libs/errno.h"
#include "libs/hmd2.h"
#include "libs/libs.h"
#include "libs/systemService.h"
#include "loader/symbolDatabase.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>

namespace Libs {

LIB_VERSION("VrTracker2", 1, "VrTracker2", 1, 1);

namespace VrTracker2 {

constexpr int32_t ERROR_NOT_INIT            = -1972109311; // 0x8a740001
constexpr int32_t ERROR_ALREADY_INITIALIZED = -1972109310; // 0x8a740002
constexpr int32_t ERROR_ARGUMENT_INVALID    = -1972109306; // 0x8a740006
constexpr int32_t ERROR_NOT_AVAILABLE_IN_CURRENT_PLAY_AREA_MODE = -1972109279; // 0x8a740021

constexpr uint32_t MEMORY_SIZE      = 32u << 20u;
constexpr uint32_t MEMORY_ALIGNMENT = 0x10000;
// Device types: the headset, then the right and the left controller.
constexpr int32_t  DEVICE_TYPE_HMD                = 0;
constexpr int32_t  DEVICE_TYPE_VR_CONTROLLER_LEFT = 2;
constexpr uint32_t STATUS_NOT_TRACKING            = 0; // (inferred: what a device that is not registered gets)
constexpr uint32_t STATUS_TRACKING                = 1;
constexpr uint32_t QUALITY_FULL                   = 9;
// Which of the speeds are. PPSA01556 takes a controller as at rest when the last two are set, its acceleration is below 1 and its turning below 0.314:
// so the acceleration is without gravity.
constexpr uint8_t  VELOCITY_VALID                 = 1;
constexpr uint8_t  ACCELERATION_VALID             = 2;
constexpr uint8_t  ANGULAR_VELOCITY_VALID         = 4;
constexpr uint32_t COORDINATE_SYSTEM_LOCAL_FLOOR  = 0;
constexpr uint32_t COORDINATE_SYSTEM_LOCAL        = 1;
constexpr uint32_t COORDINATE_SYSTEM_STAGE        = 2;

struct SceFQuaternion {
	float x;
	float y;
	float z;
	float w;
};

struct SceVrTracker2QueryMemoryResult {
	uint32_t sizeOfThis;
	uint32_t memorySize;
	uint32_t memoryAlignment;
	uint32_t reserved[5];
};

struct SceVrTracker2InitializeParam {
	uint32_t sizeOfThis;
	uint32_t profile;
	int32_t  highThreadPriority;
	int32_t  lowThreadPriority;
	uint64_t highThreadAffinity;
	uint64_t lowThreadAffinity;
	void*    memoryPointer;
	uint8_t  options[32]; // Memory size and tracking options; nothing here depends on them.
};

struct SceVrTracker2GetResultParam {
	uint32_t sizeOfThis;
	int32_t  handle;
	uint32_t reserved00;
	uint64_t predictionTime;
	uint32_t reserved01;
	int64_t  flipArg;
	uint32_t reserved02[2];
};

struct SceVrTracker2PoseData {
	Hmd2::SceFVector3 position;
	uint32_t          reserved00;
	SceFQuaternion    orientation;
	uint32_t          reserved01[8];
};

struct SceVrTracker2ResultData {
	int32_t           handle;
	uint32_t          connected;
	uint32_t          playAreaUpdateCounter;
	uint32_t          playAreaMode;
	uint64_t          timestamp;
	uint32_t          status;
	uint32_t          positionQuality;
	uint32_t          orientationQuality;
	Hmd2::SceFVector3 velocity;
	Hmd2::SceFVector3 acceleration;
	Hmd2::SceFVector3 angularVelocity;
	uint32_t          reserved01[3];
	uint8_t           motionSensorDataValidFlags;
	uint8_t           reserved010[3];
	int64_t           flipArg;
	union {
		struct {
			SceVrTracker2PoseData devicePose;
			SceVrTracker2PoseData leftEyePose;
			SceVrTracker2PoseData rightEyePose;
			SceVrTracker2PoseData headPose;
			SceVrTracker2PoseData gazeOriginPose;
		} hmdInfo;
		struct {
			SceVrTracker2PoseData devicePose;
			uint64_t              lastValidVisionTimestamp;
			uint64_t              lastValidSensorTimestamp;
			uint32_t              reserved[60];
		} vrControllerInfo;
	};
	uint32_t reserved02;
};

struct SceVrTracker2PlayAreaBoundaryGeometryData {
	uint32_t          sizeOfThis;
	uint32_t          numPoints;
	Hmd2::SceFVector3 point[256];
};

static_assert(sizeof(SceVrTracker2QueryMemoryResult) == 0x20);
static_assert(sizeof(SceVrTracker2InitializeParam) == 0x48);
static_assert(offsetof(SceVrTracker2InitializeParam, memoryPointer) == 0x20);
static_assert(sizeof(SceVrTracker2GetResultParam) == 0x30);
static_assert(offsetof(SceVrTracker2GetResultParam, flipArg) == 0x20);
static_assert(sizeof(SceVrTracker2PoseData) == 0x40);
static_assert(sizeof(SceVrTracker2ResultData) == 0x1a8);
static_assert(offsetof(SceVrTracker2ResultData, status) == 0x18);
static_assert(offsetof(SceVrTracker2ResultData, motionSensorDataValidFlags) == 0x54);
static_assert(offsetof(SceVrTracker2ResultData, flipArg) == 0x58);
static_assert(offsetof(SceVrTracker2ResultData, hmdInfo.devicePose) == 0x60);
static_assert(offsetof(SceVrTracker2ResultData, hmdInfo.gazeOriginPose) == 0x160);
static_assert(offsetof(SceVrTracker2ResultData, vrControllerInfo.lastValidVisionTimestamp) == 0xa0);
static_assert(sizeof(SceVrTracker2PlayAreaBoundaryGeometryData) == 0xc08);

static std::atomic<bool> g_initialized = false;
// Handle registered for each device type.
static std::atomic<int32_t>  g_devices[DEVICE_TYPE_VR_CONTROLLER_LEFT + 1] = {-1, -1, -1};
static std::atomic<uint32_t> g_coordinate_system = COORDINATE_SYSTEM_LOCAL_FLOOR;
// The local system's origin in the tracking space: the tracking origin, or where the head was when the title last reset it.
static std::mutex            g_local_mutex;
static Vr::VrPose            g_local {true};
static std::atomic<uint32_t> g_play_area_updates = 0; // told with each result; PPSA01556 takes a reset as done when it went up
static uint32_t              g_recentred = 0; // Vr::Recentred at the last look, with g_local_mutex
static std::optional<uint64_t> g_tell_after; // the title is to be told of it, once there is another state of the head than this one; with g_local_mutex

// The player looks straight ahead from another place: the tracking origin has moved there, and what the title had set as its own before is over.
// The title keeps more than that (where its camera and its menus are), so it is asked to reset the view as when Options is held. It answers with
// ResetLocalCoordinate, for which the head has to be seen from the new origin already: the word that it moved may come before the state that says so.
static void LookForRecentring() {
	{
		std::scoped_lock lock {g_local_mutex};
		const uint32_t   now = Vr::Recentred();
		if (now != g_recentred) {
			g_recentred = now;
			g_local     = {true};
			g_play_area_updates++;
			g_tell_after = Vr::RecentresTogether() ? std::optional(Vr::ReadHead().state) : std::nullopt;
			return;
		}
		if (!g_tell_after || *g_tell_after == Vr::ReadHead().state) {
			return;
		}
		g_tell_after.reset();
	}
	if (Hmd2::InVrMode()) {
		Log::WriteToConsoleAndLog("VR: the player has recentred: the title is asked to reset the view\n");
		SystemService::NotifyEvent(SystemService::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
	}
}

// The tracking origin in a coordinate system: the local floor has its origin on the stage floor
// below the local one's, and without a stage every system is the local one.
static Vr::VrPose OriginInCoordinateSystem(uint32_t system) {
	const auto stage = Vr::OriginInStage();
	if (stage.valid && system == COORDINATE_SYSTEM_STAGE) {
		return stage;
	}
	std::scoped_lock lock {g_local_mutex};
	auto             origin = Vr::Inverse(g_local);
	if (stage.valid && system == COORDINATE_SYSTEM_LOCAL_FLOOR) {
		origin.position[1] += stage.position[1] + g_local.position[1];
	}
	return origin;
}

// Writes a pose moved along its own x axis by shift metres. w stays non-negative so that a
// rotation always has one representation, whatever sign the runtime reports.
static void SetPose(SceVrTracker2PoseData& out, const Vr::VrPose& pose, float shift = 0.0f) {
	const auto moved = Vr::Compose(pose, {true, {0.0f, 0.0f, 0.0f, 1.0f}, {shift, 0.0f, 0.0f}});
	const auto [x, y, z, w] = moved.orientation;
	const float s           = w < 0.0f ? -1.0f : 1.0f;
	out.position            = {moved.position[0], moved.position[1], moved.position[2]};
	out.orientation         = {s * x, s * y, s * z, s * w};
}

static int32_t KYTY_SYSV_ABI QueryMemory(const void*                     param,
                                         SceVrTracker2QueryMemoryResult* result) {
	PRINT_NAME();
	if (param == nullptr || result == nullptr) {
		return ERROR_ARGUMENT_INVALID;
	}
	result->memorySize      = MEMORY_SIZE;
	result->memoryAlignment = MEMORY_ALIGNMENT;
	return OK;
}

static int32_t KYTY_SYSV_ABI Initialize(const SceVrTracker2InitializeParam* param) {
	PRINT_NAME();
	if (param == nullptr || param->memoryPointer == nullptr) {
		return ERROR_ARGUMENT_INVALID;
	}
	return g_initialized.exchange(true) ? ERROR_ALREADY_INITIALIZED : OK;
}

// PPSA01556 calls it when it goes back to the TV, frees the memory and initializes anew for the next time. The devices and the reset of
// the local system go with it.
static int32_t KYTY_SYSV_ABI Finalize() {
	PRINT_NAME();
	if (!g_initialized.exchange(false)) {
		return ERROR_NOT_INIT;
	}
	for (auto& device: g_devices) {
		device.store(-1);
	}
	g_coordinate_system = COORDINATE_SYSTEM_LOCAL_FLOOR;
	std::scoped_lock lock {g_local_mutex};
	g_local = {true};
	return OK;
}

static int32_t KYTY_SYSV_ABI RegisterDevice(int32_t device_type, int32_t handle) {
	PRINT_NAME();
	LOGF("\t device_type = %d\n"
	     "\t handle      = %d\n",
	     device_type, handle);
	if (!g_initialized.load()) {
		return ERROR_NOT_INIT;
	}
	if (device_type < DEVICE_TYPE_HMD || device_type > DEVICE_TYPE_VR_CONTROLLER_LEFT ||
	    handle < 0) {
		return ERROR_ARGUMENT_INVALID;
	}
	g_devices[device_type].store(handle);
	return OK;
}

// By handle, as sceVrTrackerUnregisterDevice of the first tracker. The device is then answered as not connected.
static int32_t KYTY_SYSV_ABI UnregisterDevice(int32_t handle) {
	PRINT_NAME();
	LOGF("\t handle      = %d\n", handle);
	if (!g_initialized.load()) {
		return ERROR_NOT_INIT;
	}
	bool found = false;
	for (auto& device: g_devices) {
		int32_t expected = handle;
		found            = (handle >= 0 && device.compare_exchange_strong(expected, -1)) || found;
	}
	return found ? OK : ERROR_ARGUMENT_INVALID;
}

// Without a headset no device is connected, as the headset's and the pad library say. Its pose is then the tracking origin and not all
// zeros, for a title that draws one more picture with it.
static int32_t KYTY_SYSV_ABI GetResult(const SceVrTracker2GetResultParam* param,
                                       SceVrTracker2ResultData*           result) {
	PRINT_NAME();
	if (param == nullptr || result == nullptr) {
		return ERROR_ARGUMENT_INVALID;
	}
	if (!g_initialized.load()) {
		return ERROR_NOT_INIT;
	}
	std::memset(result, 0, sizeof(*result));
	result->handle  = param->handle;
	result->flipArg = param->flipArg;
	const uint64_t now    = LibKernel::KernelGetProcessTime();
	result->timestamp     = param->predictionTime != 0 ? param->predictionTime : now;
	LookForRecentring();
	result->playAreaUpdateCounter = g_play_area_updates.load();
	int32_t type = DEVICE_TYPE_HMD;
	while (type <= DEVICE_TYPE_VR_CONTROLLER_LEFT && g_devices[type].load() != param->handle) {
		type++;
	}
	if (param->handle < 0 || type > DEVICE_TYPE_VR_CONTROLLER_LEFT) {
		return OK; // Not registered: not connected, tracking not started.
	}
	const bool there = Vr::HeadsetNow() != Vr::HeadsetState::Absent;
	if (there) {
		result->connected          = 1;
		result->status             = STATUS_TRACKING;
		result->positionQuality    = QUALITY_FULL;
		result->orientationQuality = QUALITY_FULL;
	}
	// A headset that is there and does not see the device: connected, without a place. (KYTY_VR_VIRTUAL: the head stands at the origin.)
	const auto unseen = [&](const Vr::VrPose& pose) {
		if (there && !pose.valid && Vr::HeadsetThere()) {
			result->status          = STATUS_NOT_TRACKING;
			result->positionQuality = result->orientationQuality = 0;
		}
	};
	const auto origin = OriginInCoordinateSystem(g_coordinate_system.load());
	const auto put    = [&](const Vr::VrMotion& motion) {
		if (!there) {
			return;
		}
		if (!Vr::TellsMotion()) {
			result->motionSensorDataValidFlags = VELOCITY_VALID | ACCELERATION_VALID;
			return;
		}
		if (!motion.valid) { // (the head that KYTY_VR_VIRTUAL stands at the origin does not move, and that is known)
			result->motionSensorDataValidFlags = Vr::HeadsetThere() ? 0 : VELOCITY_VALID | ACCELERATION_VALID | ANGULAR_VELOCITY_VALID;
			return;
		}
		const auto as = [&](const float (&speed)[3]) {
			const auto [x, y, z] = Vr::Turned(origin, speed);
			return Hmd2::SceFVector3 {x, y, z};
		};
		result->velocity                   = as(motion.velocity);
		result->acceleration               = as(motion.acceleration);
		result->angularVelocity            = as(motion.turning);
		result->motionSensorDataValidFlags = VELOCITY_VALID | ACCELERATION_VALID | ANGULAR_VELOCITY_VALID;
	};
	if (type == DEVICE_TYPE_HMD) {
		const auto head = Vr::ReadHead();
		const auto pose = Vr::Compose(origin, head.pose);
		unseen(head.pose);
		put(head.motion);
		// PPSA01556 asks twice for a picture: for the time it is shown, which it draws with, and for that of the last look of the eyes.
		Hmd2::KeepHead(param->flipArg, head, param->predictionTime == 0 || param->predictionTime > now);
		Hmd2::TraceFrame("Head", param->flipArg, head.state);
		auto&      hmd  = result->hmdInfo;
		SetPose(hmd.devicePose, pose);
		const float eye = head.optics.eye_offset_m;
		SetPose(hmd.leftEyePose, pose, -eye);
		SetPose(hmd.rightEyePose, pose, eye);
		hmd.headPose       = hmd.devicePose;
		hmd.gazeOriginPose = hmd.devicePose;
		return OK;
	}
	auto&      controller = result->vrControllerInfo;
	const auto input      = there ? Vr::ReadController(type == DEVICE_TYPE_VR_CONTROLLER_LEFT ? 0 : 1) : Vr::VrControllerInput {};
	unseen(input.pose);
	put(input.motion);
	SetPose(controller.devicePose, Vr::Compose(origin, input.pose));
	// Of one that no camera sees: when it was seen last. It never runs back, though a title may ask for an earlier time.
	static std::atomic<uint64_t> seen_at[2];
	auto&                        seen = seen_at[type == DEVICE_TYPE_VR_CONTROLLER_LEFT ? 0 : 1];
	if (!input.unseen) {
		for (uint64_t was = seen; was < result->timestamp && !seen.compare_exchange_weak(was, result->timestamp);) {
		}
	}
	controller.lastValidVisionTimestamp = input.unseen ? std::min(seen.load(), result->timestamp) : result->timestamp;
	controller.lastValidSensorTimestamp = result->timestamp;
	return OK;
}

// Before Initialize this returns OK, not upstream's ERROR_NOT_INIT, and keeps the choice: until now the NID was
// unresolved and its stub returned 0, and PPSA01317 calls it while booting.
static int32_t KYTY_SYSV_ABI SetCoordinateSystem(int32_t type) {
	PRINT_NAME();
	LOGF("\t type = %d\n", type);
	if (static_cast<uint32_t>(type) > COORDINATE_SYSTEM_STAGE) {
		return g_initialized.load() ? ERROR_ARGUMENT_INVALID : OK;
	}
	g_coordinate_system.store(type);
	return OK;
}

// The local system starts anew where the head is and looks, upright. A head nobody sees leaves it where it was, and the title is told that
// it is done all the same: it waits for that and for nothing else.
static int32_t KYTY_SYSV_ABI ResetLocalCoordinate(int32_t handle) {
	PRINT_NAME();
	LOGF("\t handle      = %d\n", handle);
	if (!g_initialized.load()) {
		return ERROR_NOT_INIT;
	}
	if (handle < 0 || g_devices[DEVICE_TYPE_HMD].load() != handle) {
		return ERROR_ARGUMENT_INVALID;
	}
	if (const auto head = Vr::ReadHead(); head.pose.valid) {
		std::scoped_lock lock {g_local_mutex};
		g_local = Vr::Upright(head.pose);
	}
	g_play_area_updates++;
	return OK;
}

// Where another coordinate system's origin is in the one that was set. PPSA01556 asks the local one for the local floor: the floor's height.
static int32_t KYTY_SYSV_ABI LocateCoordinateSystem(int32_t type, SceVrTracker2PoseData* pose) {
	PRINT_NAME();
	LOGF("\t type = %d\n", type);
	if (!g_initialized.load()) {
		return ERROR_NOT_INIT;
	}
	if (pose == nullptr || static_cast<uint32_t>(type) > COORDINATE_SYSTEM_STAGE) {
		return ERROR_ARGUMENT_INVALID;
	}
	*pose = {};
	SetPose(*pose, Vr::Compose(OriginInCoordinateSystem(g_coordinate_system.load()), Vr::Inverse(OriginInCoordinateSystem(static_cast<uint32_t>(type)))));
	return OK;
}

// There is no room-scale play area, and a stationary one has no boundary geometry.
static int32_t KYTY_SYSV_ABI
GetPlayAreaBoundaryGeometry(SceVrTracker2PlayAreaBoundaryGeometryData* geometry) {
	PRINT_NAME();
	if (!g_initialized.load()) {
		return ERROR_NOT_INIT;
	}
	if (geometry == nullptr || geometry->sizeOfThis != sizeof(*geometry)) {
		return ERROR_ARGUMENT_INVALID;
	}
	*geometry = {sizeof(*geometry)};
	return ERROR_NOT_AVAILABLE_IN_CURRENT_PLAY_AREA_MODE;
}

} // namespace VrTracker2

LIB_DEFINE(InitVrTracker2_1) {
	LIB_FUNC("TwqZnaIjWv4", VrTracker2::QueryMemory);
	LIB_FUNC("6Jy73SRfG-o", VrTracker2::Initialize);
	LIB_FUNC("IQ3UD6SZbXo", VrTracker2::Finalize);
	LIB_FUNC("Dog+g25QYjw", VrTracker2::RegisterDevice);
	LIB_FUNC("kFt4MB3SUEk", VrTracker2::UnregisterDevice);
	LIB_FUNC("J4Vh3VVX0iU", VrTracker2::GetResult);
	LIB_FUNC("UVCMLmS-Eas", VrTracker2::SetCoordinateSystem);
	LIB_FUNC("IdI2f+xHIeA", VrTracker2::ResetLocalCoordinate);
	LIB_FUNC("f7G97dWnEis", VrTracker2::LocateCoordinateSystem);
	LIB_FUNC("SCph4ZbkqzU", VrTracker2::GetPlayAreaBoundaryGeometry);
}

} // namespace Libs
