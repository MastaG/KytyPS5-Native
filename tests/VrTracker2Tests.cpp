#include "common/abi.h"
#include "graphics/presentation/vrInput.h"
#include "graphics/presentation/vrMotion.h"
#include "kernel/pthread.h"
#include "libs/hmd2.h"
#include "libs/systemService.h"
#include "loader/symbolDatabase.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <vector>

namespace Libs {
void InitVrTracker2_1(Loader::SymbolDatabase* symbols);
} // namespace Libs

// No headset runtime or kernel clock is linked here; the tests place the head and the stage.
namespace Libs::Vr {
namespace {
VrPose head_pose;
VrPose   origin_in_stage;
uint64_t head_state = 5;
VrMotion head_motion;
} // namespace
HeadReading ReadHead() {
	return {head_pose, {}, head_state, head_motion};
}
VrPose OriginInStage() {
	return origin_in_stage;
}
VrOptics ReadOptics() {
	return {};
}
VrControllerInput hand_inputs[2];
VrControllerInput ReadController(int hand) {
	return hand_inputs[hand];
}
uint32_t recentred = 0;
uint32_t Recentred() {
	return recentred;
}
bool headset_there = false;
bool HeadsetThere() {
	return headset_there;
}
HeadsetState headset_state = HeadsetState::Worn;
HeadsetState HeadsetNow() {
	return headset_state;
}
} // namespace Libs::Vr

// The headset library's side: the head of each picture is kept under the flip argument the title asked with.
namespace Libs::Hmd2 {
static int64_t         kept_flip_arg = 0;
static Vr::HeadReading kept_head;
static bool            kept_to_come = false;
void KeepHead(int64_t flip_arg, const Vr::HeadReading& head, bool to_come) {
	kept_flip_arg = flip_arg;
	kept_head     = head;
	kept_to_come  = to_come;
}
void TraceFrame(const char*, int64_t, uint64_t) {}
static bool vr_mode = true;
bool InVrMode() {
	return vr_mode;
}
} // namespace Libs::Hmd2

namespace Libs::SystemService {
static std::vector<int32_t> events;
void NotifyEvent(int32_t event_type) {
	events.push_back(event_type);
}
} // namespace Libs::SystemService

namespace Libs::LibKernel {
static uint64_t process_time = 0;
uint64_t KYTY_SYSV_ABI KernelGetProcessTime() {
	return process_time;
}
} // namespace Libs::LibKernel

namespace {

constexpr int ERROR_NOT_INIT                                = -1972109311; // 0x8a740001
constexpr int ERROR_ALREADY_INITIALIZED                     = -1972109310; // 0x8a740002
constexpr int ERROR_ARGUMENT_INVALID                        = -1972109306; // 0x8a740006
constexpr int ERROR_NOT_AVAILABLE_IN_CURRENT_PLAY_AREA_MODE = -1972109279; // 0x8a740021

struct BoundaryGeometry {
	uint32_t                              size;
	uint32_t                              num_points;
	std::array<std::array<float, 3>, 256> points;
};
static_assert(sizeof(BoundaryGeometry) == 0xc08);

TEST(VrTracker2, PlayAreaBoundaryGeometryIsUnavailableWithoutARoomScalePlayArea) {
	Loader::SymbolDatabase symbols;
	Libs::InitVrTracker2_1(&symbols);
	const auto find = [&](const char* nid) {
		return symbols.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
	};
	const auto initialize = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*)>(find("6Jy73SRfG-o"));
	const auto get_geometry =
	    reinterpret_cast<int(KYTY_SYSV_ABI*)(BoundaryGeometry*)>(find("SCph4ZbkqzU"));
	const auto set_coordinate_system =
	    reinterpret_cast<int(KYTY_SYSV_ABI*)(int)>(find("UVCMLmS-Eas"));

	EXPECT_EQ(set_coordinate_system(0), 0); // (upstream: ERROR_NOT_INIT; PPSA01317 calls it while booting)
	BoundaryGeometry geometry {sizeof(geometry)};
	EXPECT_EQ(get_geometry(&geometry), ERROR_NOT_INIT);
	std::array<uint64_t, 9> param {}; // The memory pointer is at 0x20.
	param[4] = reinterpret_cast<uint64_t>(&param);
	ASSERT_EQ(initialize(param.data()), 0);
	// Local floor, local and stage; the reserved systems start at 1000.
	EXPECT_EQ(set_coordinate_system(-1), ERROR_ARGUMENT_INVALID);
	EXPECT_EQ(set_coordinate_system(3), ERROR_ARGUMENT_INVALID);
	EXPECT_EQ(set_coordinate_system(1000), ERROR_ARGUMENT_INVALID);
	EXPECT_EQ(get_geometry(nullptr), ERROR_ARGUMENT_INVALID);
	geometry.size = 0;
	EXPECT_EQ(get_geometry(&geometry), ERROR_ARGUMENT_INVALID);

	geometry             = {sizeof(geometry), 1};
	geometry.points[255] = {1.0f, 1.0f, 1.0f};
	EXPECT_EQ(get_geometry(&geometry), ERROR_NOT_AVAILABLE_IN_CURRENT_PLAY_AREA_MODE);
	EXPECT_EQ(geometry.size, sizeof(geometry));
	EXPECT_EQ(geometry.num_points, 0u);
	EXPECT_EQ(geometry.points[255], (std::array<float, 3> {}));
}

// The tracking origin is turned 90 degrees right on the stage; the head is pitched 90 degrees up.
TEST(VrTracker2, PosesFollowTheCoordinateSystem) {
	Loader::SymbolDatabase symbols;
	Libs::InitVrTracker2_1(&symbols);
	const auto find = [&](const char* nid) {
		return symbols.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
	};
	const auto initialize = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*)>(find("6Jy73SRfG-o"));
	const auto register_device =
	    reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int)>(find("Dog+g25QYjw"));
	const auto get_result =
	    reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*, void*)>(find("J4Vh3VVX0iU"));
	const auto set_coordinate_system =
	    reinterpret_cast<int(KYTY_SYSV_ABI*)(int)>(find("UVCMLmS-Eas"));

	std::array<uint64_t, 9> param {}; // The memory pointer is at 0x20.
	param[4]              = reinterpret_cast<uint64_t>(&param);
	const int initialized = initialize(param.data());
	ASSERT_TRUE(initialized == 0 || initialized == ERROR_ALREADY_INITIALIZED);
	ASSERT_EQ(register_device(0, 7), 0); // The headset.
	ASSERT_EQ(register_device(2, 8), 0); // The left controller.
	constexpr float s         = 0.70710678f;
	constexpr float e         = Libs::Hmd2::EYE_OFFSET_M;
	Libs::Vr::head_pose       = {true, {s, 0.0f, 0.0f, s}, {1.0f, 0.2f, 3.0f}};
	Libs::Vr::origin_in_stage = {true, {0.0f, -s, 0.0f, s}, {2.0f, 1.5f, -1.0f}};
	using Vector              = std::array<float, 3>;
	using Quaternion          = std::array<float, 4>;
	alignas(8) std::array<float, 0x1a8 / 4> result {};
	// The pose at byte offset 0x60 + 0x40 * index of the result for the handle.
	const auto pose_is = [&](int handle, int index, Vector position, Quaternion orientation) {
		std::array<uint64_t, 6> get {}; // The handle is at 4.
		get[0]            = sizeof(get) | uint64_t {static_cast<uint32_t>(handle)} << 32u;
		const float* pose = result.data() + (0x60 + 0x40 * index) / 4;
		bool         near = get_result(get.data(), result.data()) == 0;
		for (int i = 0; i < 4; i++) {
			near = near && (i == 3 || std::abs(pose[i] - position[i]) < 1e-5f) &&
			       std::abs(pose[4 + i] - orientation[i]) < 1e-5f;
		}
		return near;
	};
	// The device pose, then the eyes, each half the lens separation along the head's x axis.
	const auto head_is = [&](Vector head, Vector left, Vector right, Quaternion orientation) {
		return pose_is(7, 0, head, orientation) && pose_is(7, 1, left, orientation) &&
		       pose_is(7, 2, right, orientation);
	};
	const auto local_is = [&] {
		return head_is({1.0f, 0.2f, 3.0f}, {1.0f - e, 0.2f, 3.0f}, {1.0f + e, 0.2f, 3.0f},
		               {s, 0.0f, 0.0f, s});
	};
	const auto local_floor_is = [&] {
		return head_is({1.0f, 1.7f, 3.0f}, {1.0f - e, 1.7f, 3.0f}, {1.0f + e, 1.7f, 3.0f},
		               {s, 0.0f, 0.0f, s});
	};
	EXPECT_TRUE(local_floor_is()) << "the default is not the local floor";
	std::array<uint64_t, 6> ask {sizeof(ask) | uint64_t {7} << 32u, 0, 0, 0, 1234, 0}; // The flip argument is at 0x20.
	ASSERT_EQ(get_result(ask.data(), result.data()), 0);
	EXPECT_EQ(Libs::Hmd2::kept_flip_arg, 1234);
	EXPECT_EQ(Libs::Hmd2::kept_head.state, 5u);
	EXPECT_EQ(Libs::Hmd2::kept_head.pose.position[2], 3.0f) << "the head kept is not in the headset's own space";
	EXPECT_EQ(set_coordinate_system(1), 0);
	EXPECT_TRUE(local_is());
	EXPECT_EQ(set_coordinate_system(2), 0);
	EXPECT_TRUE(head_is({-1.0f, 1.7f, 0.0f}, {-1.0f, 1.7f, -e}, {-1.0f, 1.7f, e},
	                    {0.5f, -0.5f, 0.5f, 0.5f}));
	EXPECT_TRUE(pose_is(8, 0, {2.0f, 1.5f, -1.0f}, {0.0f, -s, 0.0f, s}));
	Libs::Vr::origin_in_stage.valid = false;
	EXPECT_TRUE(local_is()) << "a missing stage moved the poses";
	EXPECT_EQ(set_coordinate_system(0), 0);
	EXPECT_TRUE(local_is()) << "a missing stage moved the local floor";
	Libs::Vr::origin_in_stage.valid = true;
	EXPECT_TRUE(local_floor_is());
}

// Leaving VR and coming back: PPSA01317 unregisters the headset when it is taken off and registers it again when it is put on.
TEST(VrTracker2, AnUnregisteredDeviceIsNotConnectedUntilItIsRegisteredAgain) {
	Loader::SymbolDatabase symbols;
	Libs::InitVrTracker2_1(&symbols);
	const auto find = [&](const char* nid) {
		return symbols.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
	};
	const auto initialize = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*)>(find("6Jy73SRfG-o"));
	const auto add        = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int)>(find("Dog+g25QYjw"));
	const auto remove     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int)>(find("kFt4MB3SUEk"));
	const auto get_result = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*, void*)>(find("J4Vh3VVX0iU"));
	std::array<uint64_t, 9> param {};
	param[4] = reinterpret_cast<uint64_t>(&param);
	(void)initialize(param.data());
	// Whether two answers for the handle are the same bytes: a device that is not there leaves all but the handle and time zero.
	const auto answer = [&](int handle) {
		alignas(8) std::array<uint8_t, 0x1a8> result {};
		std::array<uint64_t, 6>               get {};
		get[0] = sizeof(get) | uint64_t {static_cast<uint32_t>(handle)} << 32u;
		EXPECT_EQ(get_result(get.data(), result.data()), 0);
		int set = 0;
		for (const uint8_t b: result) {
			set += b != 0;
		}
		return set;
	};
	ASSERT_EQ(add(0, 7), 0);
	const int there = answer(7);
	EXPECT_EQ(remove(9), ERROR_ARGUMENT_INVALID);
	EXPECT_EQ(answer(7), there);
	EXPECT_EQ(remove(7), 0);
	EXPECT_LT(answer(7), there);
	EXPECT_EQ(remove(7), ERROR_ARGUMENT_INVALID);
	ASSERT_EQ(add(0, 7), 0);
	EXPECT_EQ(answer(7), there);
	// A headset that is there and has no place for the head: no longer "tracking, full quality".
	const auto before       = Libs::Vr::head_pose;
	Libs::Vr::head_pose     = {};
	const int seen          = answer(7);
	Libs::Vr::headset_there = true;
	EXPECT_LT(answer(7), seen);
	Libs::Vr::headset_there = false;
	Libs::Vr::head_pose     = before;
}

// The headset and the Sense controllers are connected while there is one; the title registered them before it came.
TEST(VrTracker2, DevicesComeWithTheHeadset) {
	Loader::SymbolDatabase symbols;
	Libs::InitVrTracker2_1(&symbols);
	const auto find = [&](const char* nid) {
		return symbols.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
	};
	const auto initialize = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*)>(find("6Jy73SRfG-o"));
	const auto add        = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int)>(find("Dog+g25QYjw"));
	const auto get_result = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*, void*)>(find("J4Vh3VVX0iU"));
	std::array<uint64_t, 9> param {};
	param[4] = reinterpret_cast<uint64_t>(&param);
	(void)initialize(param.data());
	// (connected, status)
	alignas(8) std::array<uint32_t, 0x1a8 / 4> result {};
	const auto                                 answer = [&](int handle) {
		std::array<uint64_t, 6>                    get {};
		get[0] = sizeof(get) | uint64_t {static_cast<uint32_t>(handle)} << 32u;
		EXPECT_EQ(get_result(get.data(), result.data()), 0);
		return std::pair {result[1], result[6]};
	};
	using Answer = std::pair<uint32_t, uint32_t>;
	ASSERT_EQ(add(0, 20), 0);
	ASSERT_EQ(add(1, 21), 0);
	ASSERT_EQ(add(2, 22), 0);
	for (int round = 0; round < 2; round++) {
		Libs::Vr::headset_state = Libs::Vr::HeadsetState::Absent;
		for (const int handle: {20, 21, 22}) {
			EXPECT_EQ(answer(handle), (Answer {0, 0})) << handle;
			EXPECT_EQ(result[7] + result[8] + (result[21] & 0xffu), 0u) << "quality or motion data of a device that is not there";
			EXPECT_NE(result[(0x60 + 0x1c) / 4], 0u) << "an orientation of all zeros"; // (w)
		}
		for (const auto there: {Libs::Vr::HeadsetState::NotWorn, Libs::Vr::HeadsetState::Worn}) {
			Libs::Vr::headset_state = there;
			for (const int handle: {20, 21, 22}) {
				EXPECT_EQ(answer(handle), (Answer {1, 1})) << handle;
			}
		}
	}
}

// A controller that no camera sees: connected, where it was last, and it says when that was.
TEST(VrTracker2, AnUnseenControllerStaysConnected) {
	Loader::SymbolDatabase symbols;
	Libs::InitVrTracker2_1(&symbols);
	const auto find = [&](const char* nid) {
		return symbols.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
	};
	const auto initialize = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*)>(find("6Jy73SRfG-o"));
	const auto add        = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int)>(find("Dog+g25QYjw"));
	const auto get_result = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*, void*)>(find("J4Vh3VVX0iU"));
	std::array<uint64_t, 9> param {};
	param[4] = reinterpret_cast<uint64_t>(&param);
	(void)initialize(param.data());
	ASSERT_EQ(add(2, 22), 0);
	struct Answer {
		uint32_t             connected, status;
		std::array<float, 3> place;
		uint64_t             seen;
	};
	const auto answer = [&](uint64_t time) {
		alignas(8) std::array<uint8_t, 0x1a8> result {};
		std::array<uint64_t, 6>               get {};
		get[0] = sizeof(get) | uint64_t {22} << 32u;
		get[2] = time;
		EXPECT_EQ(get_result(get.data(), result.data()), 0);
		Answer is {};
		std::memcpy(&is.connected, &result[4], 4);
		std::memcpy(&is.status, &result[0x18], 4);
		std::memcpy(is.place.data(), &result[0x60], 12);
		std::memcpy(&is.seen, &result[0xa0], 8);
		return is;
	};
	Libs::Vr::headset_state = Libs::Vr::HeadsetState::Worn;
	Libs::Vr::headset_there = true;
	auto& hand              = Libs::Vr::hand_inputs[0];
	hand.connected          = true;
	hand.pose               = {true, {0.0f, 0.0f, 0.0f, 1.0f}, {0.1f, 0.2f, 0.3f}};
	const auto seen         = answer(1000000);
	EXPECT_EQ(seen.connected, 1u);
	EXPECT_EQ(seen.status, 1u);
	EXPECT_EQ(seen.seen, 1000000u);
	hand.unseen      = true;
	const auto rests = answer(2000000);
	EXPECT_EQ(rests.status, 1u);
	EXPECT_EQ(rests.seen, 1000000u);
	EXPECT_EQ(rests.place, seen.place);
	hand.pose.valid  = false;
	const auto later = answer(3000000);
	EXPECT_EQ(later.connected, 1u);
	EXPECT_NE(later.status, 1u);
	EXPECT_EQ(later.seen, 1000000u);
	EXPECT_EQ(later.place, seen.place);
	EXPECT_EQ(answer(900000).seen, 900000u); // never later than the time that it is asked for
	hand.pose.valid = true;
	hand.unseen     = false;
	EXPECT_EQ(answer(4000000).seen, 4000000u);
	hand                    = {};
	Libs::Vr::headset_there = false;
}

// PPSA01556 in VR, call by call: it recentres, takes that as done when the counter has gone up, asks where the floor is, and leaves.
TEST(VrTracker2, TheLocalSystemStartsAnewWhereTheHeadIs) {
	Loader::SymbolDatabase symbols;
	Libs::InitVrTracker2_1(&symbols);
	const auto find = [&](const char* nid) {
		return symbols.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
	};
	const auto initialize = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*)>(find("6Jy73SRfG-o"));
	const auto finalize   = reinterpret_cast<int(KYTY_SYSV_ABI*)()>(find("IQ3UD6SZbXo"));
	const auto add        = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int)>(find("Dog+g25QYjw"));
	const auto set_system = reinterpret_cast<int(KYTY_SYSV_ABI*)(int)>(find("UVCMLmS-Eas"));
	const auto reset      = reinterpret_cast<int(KYTY_SYSV_ABI*)(int)>(find("IdI2f+xHIeA"));
	const auto locate     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, float*)>(find("f7G97dWnEis"));
	const auto get_result = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*, void*)>(find("J4Vh3VVX0iU"));
	std::array<uint64_t, 9> param {};
	param[4] = reinterpret_cast<uint64_t>(&param);
	(void)finalize(); // (whatever the tests before left)
	std::array<float, 16> pose;
	EXPECT_EQ(finalize(), ERROR_NOT_INIT);
	EXPECT_EQ(reset(7), ERROR_NOT_INIT);
	EXPECT_EQ(locate(0, pose.data()), ERROR_NOT_INIT);

	// The head's place and direction, the counter.
	alignas(8) std::array<float, 0x1a8 / 4> result {};
	const auto                              ask = [&](uint64_t time = 0) {
		std::array<uint64_t, 6>                 get {};
		get[0] = sizeof(get) | uint64_t {7} << 32u;
		get[2] = time;
		get[4] = 55;
		EXPECT_EQ(get_result(get.data(), result.data()), 0);
		uint32_t counter = 0;
		std::memcpy(&counter, &result[2], sizeof(counter));
		return counter;
	};
	const auto head_is = [&](float x, float y, float z) {
		return std::abs(result[24] - x) < 1e-5f && std::abs(result[25] - y) < 1e-5f && std::abs(result[26] - z) < 1e-5f;
	};
	constexpr float s = 0.70710678f;
	for (int round = 0; round < 2; round++) {
		ASSERT_EQ(initialize(param.data()), 0) << "the second start failed";
		EXPECT_EQ(set_system(1), 0);
		EXPECT_EQ(reset(7), ERROR_ARGUMENT_INVALID) << "a device that is not registered";
		ASSERT_EQ(add(0, 7), 0);
		// The head is turned 90 degrees left (it looks to -x) and the tracking origin is 1.5 m above the floor.
		Libs::Vr::head_pose       = {true, {0.0f, s, 0.0f, s}, {1.0f, 0.2f, 3.0f}};
		Libs::Vr::origin_in_stage = {true, {0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.5f, 0.0f}};
		const uint32_t before     = ask();
		EXPECT_TRUE(head_is(1.0f, 0.2f, 3.0f)) << "a reset of the time before is still there";
		pose.fill(9.0f);
		EXPECT_EQ(locate(0, pose.data()), 0);
		EXPECT_NEAR(pose[1], -1.5f, 1e-5f) << "the floor below the tracking origin";
		EXPECT_EQ(pose[3], 0.0f);
		EXPECT_NEAR(pose[7], 1.0f, 1e-5f);
		EXPECT_EQ(pose[15], 0.0f);

		EXPECT_EQ(reset(8), ERROR_ARGUMENT_INVALID);
		EXPECT_EQ(ask(), before);
		EXPECT_EQ(reset(7), 0);
		EXPECT_GT(ask(), before) << "the title waits for the counter";
		EXPECT_TRUE(head_is(0.0f, 0.0f, 0.0f));
		EXPECT_NEAR(result[28 + 3], 1.0f, 1e-5f) << "the head does not look forward";
		// The floor keeps its place in the room: the head is 1.7 m above it, as before.
		EXPECT_EQ(locate(0, pose.data()), 0);
		EXPECT_NEAR(result[25] - pose[1], 1.7f, 1e-5f);
		// One step forward, the way the head looked, is one towards -z.
		Libs::Vr::head_pose.position[0] = 0.0f;
		(void)ask();
		EXPECT_TRUE(head_is(0.0f, 0.0f, -1.0f));
		// The other systems: the local floor goes along but for its height, the stage stays.
		EXPECT_EQ(set_system(0), 0);
		(void)ask();
		EXPECT_TRUE(head_is(0.0f, 1.7f, -1.0f));
		EXPECT_EQ(set_system(2), 0);
		(void)ask();
		EXPECT_TRUE(head_is(0.0f, 1.7f, 3.0f));
		EXPECT_EQ(locate(1, pose.data()), 0); // (the local one's origin on the stage: where the head was)
		EXPECT_TRUE(std::abs(pose[0] - 1.0f) < 1e-5f && std::abs(pose[1] - 1.7f) < 1e-5f && std::abs(pose[2] - 3.0f) < 1e-5f);
		EXPECT_EQ(locate(2, pose.data()), 0);
		EXPECT_TRUE(std::abs(pose[0]) + std::abs(pose[1]) + std::abs(pose[2]) < 1e-5f);
		EXPECT_EQ(locate(3, pose.data()), ERROR_ARGUMENT_INVALID);
		EXPECT_EQ(locate(-1, pose.data()), ERROR_ARGUMENT_INVALID);
		EXPECT_EQ(locate(0, nullptr), ERROR_ARGUMENT_INVALID);
		// A head nobody sees: told as done, and the system stays.
		EXPECT_EQ(set_system(1), 0);
		const uint32_t seen       = ask();
		Libs::Vr::head_pose.valid = false;
		EXPECT_EQ(reset(7), 0);
		EXPECT_GT(ask(), seen);
		EXPECT_TRUE(head_is(0.0f, 0.0f, -1.0f));
		// The player asks for it, in the headset: the tracking origin moves to the head, and what the title had set before is over.
		auto& events = Libs::SystemService::events;
		events.clear();
		const uint32_t own  = ask();
		Libs::Vr::head_pose = {true, {0.0f, 0.0f, 0.0f, 1.0f}, {0.1f, 0.0f, 0.0f}};
		Libs::Vr::recentred++;
		EXPECT_EQ(ask(), own + 1);
		EXPECT_TRUE(head_is(0.1f, 0.0f, 0.0f));
		EXPECT_EQ(ask(), own + 1);
		// The title is asked to reset the view, once, and not before the head is seen from the new origin.
		EXPECT_TRUE(events.empty());
		Libs::Vr::head_state++;
		EXPECT_EQ(ask(), own + 1);
		EXPECT_TRUE(events.size() == 1 && events[0] == Libs::SystemService::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
		Libs::Vr::head_state++;
		EXPECT_EQ(ask(), own + 1);
		EXPECT_EQ(events.size(), 1u);
		// Out of VR mode it is not.
		Libs::Hmd2::vr_mode = false;
		Libs::Vr::recentred++;
		EXPECT_EQ(ask(), own + 2);
		Libs::Vr::head_state++;
		(void)ask();
		Libs::Hmd2::vr_mode = true;
		Libs::Vr::head_state++;
		(void)ask();
		EXPECT_EQ(events.size(), 1u);
		EXPECT_EQ(finalize(), 0);
		EXPECT_EQ(finalize(), ERROR_NOT_INIT);
	}
	Libs::Vr::head_pose       = {};
	Libs::Vr::origin_in_stage = {};
	// Which of two answers for one picture it is drawn for.
	ASSERT_EQ(initialize(param.data()), 0);
	ASSERT_EQ(add(0, 7), 0);
	Libs::LibKernel::process_time = 1000;
	const auto to_come            = [&](uint64_t time) {
		(void)ask(time);
		return Libs::Hmd2::kept_to_come;
	};
	EXPECT_TRUE(to_come(9342) && to_come(0));
	EXPECT_FALSE(to_come(999) || to_come(1000));
	Libs::LibKernel::process_time = 0;
}

} // namespace

// How fast things move, from their poses.
namespace {
using Libs::Vr::HeadsetMotion;
using Libs::Vr::VrControllerInput;
using Libs::Vr::VrMotion;
using Libs::Vr::VrPose;

// A hand that goes along x and turns about an axis of the room, seen at `s`.
VrPose Going(double s, float speed, std::array<float, 3> turning) {
	const float rate = std::sqrt(turning[0] * turning[0] + turning[1] * turning[1] + turning[2] * turning[2]);
	const auto  half = static_cast<float>(s) * rate / 2.0f;
	const float by   = rate > 0.0f ? std::sin(half) / rate : 0.0f;
	// (it is held at an angle, so that the room's axes and its own are not the same)
	return Libs::Vr::Compose({true, {turning[0] * by, turning[1] * by, turning[2] * by, std::cos(half)}, {static_cast<float>(s) * speed, 1.0f, -0.3f}},
	                         {true, {0.5f, 0.5f, 0.5f, 0.5f}, {0.0f, 0.0f, 0.0f}});
}

struct Headset {
	HeadsetMotion     motion;
	VrControllerInput hands[2];
	VrPose            origin {true};
	uint64_t          number = 100;
	double            each_s = 1.0 / 72.0;
	uint64_t          came   = 5000;

	// The network brings the states up to 9 ms late, and one in `lost` not at all.
	void State(const VrPose& head, uint64_t lost = 0) {
		number++;
		if (lost != 0 && number % lost == 0) {
			return;
		}
		const uint64_t late = number * 7 % 10;
		came                = std::max(came, 5000 + static_cast<uint64_t>(static_cast<double>(number) * each_s * 1000.0) + late);
		motion.Step(number, came, head, hands, origin);
	}
	[[nodiscard]] VrMotion Head() const { return motion.Head(came); }
	[[nodiscard]] VrMotion Hand(size_t hand) const { return motion.Hand(hand, came); }
	[[nodiscard]] double Now() const { return static_cast<double>(number + 1) * each_s; }
};
} // namespace

TEST(VrMotion, SpeedsAreThoseOfTheMovementHoweverUnevenlyItArrives) {
	for (const double rate: {60.0, 72.0, 90.0, 120.0, 144.0}) {
		// How the connection starts: evenly, with a first state that is late, or with a dozen that waited somewhere and come together.
		for (const uint64_t start: {0, 1, 12}) {
			Headset headset;
			headset.each_s = 1.0 / rate;
			headset.came   = 5000 + static_cast<uint64_t>((100.0 + static_cast<double>(start)) * headset.each_s * 1000.0) + (start == 1 ? 40 : 0);
			for (int i = 0; i < 400; i++) {
				const auto pose       = Going(headset.Now(), 0.8f, {0.5f, -2.0f, 1.0f});
				headset.hands[1].pose = pose;
				headset.State(pose, 11);
				EXPECT_FALSE(headset.Hand(0).valid);
				for (const auto& m: {headset.Head(), headset.Hand(1)}) {
					EXPECT_FALSE(m.valid && i < 10) << rate;
					if (!m.valid && i < 200) {
						continue;
					}
					// From the first that is told on.
					ASSERT_TRUE(m.valid) << rate << " at " << i;
					ASSERT_NEAR(m.velocity[0], 0.8f, 0.05f) << rate << " at " << i << " start " << start;
					ASSERT_NEAR(m.velocity[1], 0.0f, 0.001f);
					ASSERT_NEAR(m.turning[0], 0.5f, 0.04f);
					ASSERT_NEAR(m.turning[1], -2.0f, 0.13f);
					ASSERT_NEAR(m.turning[2], 1.0f, 0.07f);
					ASSERT_NEAR(m.acceleration[0], 0.0f, 0.9f);
				}
			}
		}
	}
}

TEST(VrMotion, AccelerationIsTheChangeOfSpeed) {
	Headset headset;
	for (int i = 0; i < 200; i++) {
		const auto s = static_cast<float>(headset.Now());
		headset.State({true, {0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.5f * s * s, 0.0f}});
	}
	EXPECT_NEAR(headset.Head().acceleration[1], 3.0f, 0.15f);
}

TEST(VrMotion, NobodyMovedWhenTheHeadsetFindsAThingElsewhere) {
	Headset headset;
	auto&   hand = headset.hands[0];
	hand.pose    = {true, {0.0f, 0.0f, 0.0f, 1.0f}, {0.1f, 1.0f, 0.0f}};
	// It rests from here on. What it did to get here is no movement, and after a tenth of a second and a bit it is known again that it rests.
	const auto rests = [&](const char* after, int states = 20) {
		for (int i = 0; i < states; i++) {
			headset.State({true, {0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.6f, 0.0f}});
			const auto m = headset.Hand(0);
			for (size_t axis = 0; axis < 3; axis++) {
				EXPECT_LT(std::abs(m.velocity[axis]) + std::abs(m.acceleration[axis]) + std::abs(m.turning[axis]), 0.001f) << after;
			}
		}
		EXPECT_EQ(headset.Hand(0).valid, hand.pose.valid) << after;
		EXPECT_TRUE(headset.Head().valid) << after;
	};
	rests("the start", 100);
	hand.unseen = true; // a guess from here on, and the next place is the cameras'
	rests("it is not seen");
	hand.unseen           = false;
	hand.pose.position[0] = 0.15f;
	rests("it is seen again");
	hand.pose.position[0] = 0.45f; // 30 cm from one state to the next
	rests("a leap");
	hand.pose.orientation[1] = 1.0f;
	hand.pose.orientation[3] = 0.0f;
	rests("a turn on the spot");
	hand.pose.position[0] = 0.55f;
	headset.origin        = {true, {0.0f, 1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
	rests("the player has recentred");
	hand.pose.valid = false;
	rests("it is gone", 3);
	hand.pose = {true, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
	rests("it is back");
	headset.number += 6;
	hand.pose.position[0] = 0.1f;
	rests("six states were lost");
	headset.number += 200;
	hand.pose.position[0] = 0.15f;
	rests("three seconds were lost");
	headset.number        = 3;
	headset.came          = 0;
	hand.pose.position[0] = 0.2f;
	rests("another app", 100);
}

// A headset that says nothing may be moving all the same, and one whose app made no states for a while has moved on meanwhile.
TEST(VrMotion, NobodyKnowsTheSpeedOfAHeadsetThatIsSilent) {
	Headset headset;
	double  paused = 0.0;
	const auto go  = [&] { headset.State(Going(headset.Now() + paused, 1.0f, {0.0f, 2.0f, 0.0f})); };
	for (int i = 0; i < 200; i++) {
		go();
	}
	ASSERT_TRUE(headset.Head().valid);
	EXPECT_TRUE(headset.motion.Head(headset.came + 90).valid);
	EXPECT_FALSE(headset.motion.Head(headset.came + 110).valid);
	EXPECT_EQ(headset.motion.Head(headset.came + 110).velocity[0], 0.0f);
	// 80 ms without a state; the numbers go on as if nothing had been.
	paused         = 0.08;
	for (int i = 0; i < 40; i++) {
		const auto     pose = Going(headset.Now() + paused, 1.0f, {0.0f, 2.0f, 0.0f});
		const uint64_t came = 5080 + static_cast<uint64_t>(headset.Now() * 1000.0);
		headset.motion.Step(++headset.number, came, pose, headset.hands, headset.origin);
		if (const auto m = headset.motion.Head(came); m.valid) {
			EXPECT_NEAR(m.velocity[0], 1.0f, 0.03f) << i;
			EXPECT_NEAR(m.turning[1], 2.0f, 0.06f) << i;
		} else {
			EXPECT_LT(i, 12);
		}
	}
}

// A runtime that says the same time twice has told nothing new.
TEST(VrMotion, ATimeCountsOnce) {
	HeadsetMotion           motion;
	const VrControllerInput hands[2];
	for (int i = 0; i < 40; i++) {
		const double s = i / 90.0;
		motion.StepAt(s, 1000, Going(s, 1.0f, {0.0f, 2.0f, 0.0f}), hands, {});
		motion.StepAt(s, 1000, Going(s, 1.0f, {0.0f, 2.0f, 0.0f}), hands, {});
	}
	ASSERT_TRUE(motion.Head(1000).valid);
	EXPECT_NEAR(motion.Head(1000).velocity[0], 1.0f, 0.01f);
}

// A turn has one size, whichever of its two quaternions the runtime gives.
TEST(VrMotion, AQuaternionAndItsNegativeAreOneTurn) {
	Headset headset;
	for (int i = 0; i < 100; i++) {
		auto pose = Going(headset.Now(), 0.0f, {0.0f, 3.0f, 0.0f});
		for (float& v: pose.orientation) {
			v = i % 2 != 0 ? -v : v;
		}
		headset.State(pose);
	}
	EXPECT_NEAR(headset.Head().turning[1], 3.0f, 0.1f);
}

// A title gets them in the axes that its poses are in, and each kind is called valid only when it is known.
TEST(VrTracker2, SpeedsFollowTheCoordinateSystem) {
	Loader::SymbolDatabase symbols;
	Libs::InitVrTracker2_1(&symbols);
	const auto find = [&](const char* nid) { return symbols.FindByNid(nid, Loader::SymbolType::Func)->vaddr; };
	const auto initialize = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*)>(find("6Jy73SRfG-o"));
	const auto add        = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int)>(find("Dog+g25QYjw"));
	const auto system     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int)>(find("UVCMLmS-Eas"));
	const auto get_result = reinterpret_cast<int(KYTY_SYSV_ABI*)(const void*, void*)>(find("J4Vh3VVX0iU"));
	std::array<uint64_t, 9> param {};
	param[4] = reinterpret_cast<uint64_t>(&param);
	(void)initialize(param.data());
	ASSERT_EQ(add(0, 31), 0);
	ASSERT_EQ(add(1, 32), 0);
	ASSERT_EQ(system(2), 0);
	struct Answer {
		std::array<float, 9> speeds;
		uint8_t              valid;
	};
	const auto answer = [&](uint64_t handle) {
		alignas(8) std::array<uint8_t, 0x1a8> result {};
		std::array<uint64_t, 6>               get {};
		get[0] = sizeof(get) | handle << 32u;
		EXPECT_EQ(get_result(get.data(), result.data()), 0);
		Answer is {};
		std::memcpy(is.speeds.data(), &result[0x24], sizeof(is.speeds));
		is.valid = result[0x54];
		return is;
	};
	using namespace Libs::Vr;
	headset_state   = HeadsetState::Worn;
	headset_there   = true;
	head_pose       = {true};
	origin_in_stage = {true, {0.0f, std::sqrt(0.5f), 0.0f, std::sqrt(0.5f)}, {1.0f, 2.0f, 3.0f}}; // a quarter to the left: -z there is -x here
	hand_inputs[1]  = {.connected = true, .pose = {true}};
	for (const uint64_t handle: {31u, 32u}) {
		const auto none = answer(handle);
		EXPECT_EQ(none.valid, 0u);
		EXPECT_EQ(none.speeds, (std::array<float, 9> {}));
	}
	const VrMotion motion {true, {0.0f, 0.5f, -1.0f}, {0.0f, 0.0f, -2.0f}, {3.0f, 4.0f, 0.0f}};
	head_motion           = motion;
	hand_inputs[1].motion = motion;
	for (const uint64_t handle: {31u, 32u}) {
		const auto                 is = answer(handle);
		const std::array<float, 9> want {-1.0f, 0.5f, 0.0f, -2.0f, 0.0f, 0.0f, 0.0f, 4.0f, -3.0f};
		EXPECT_EQ(is.valid, 7u);
		for (size_t i = 0; i < want.size(); i++) {
			EXPECT_NEAR(is.speeds[i], want[i], 1e-5f) << i;
		}
	}
	head_motion     = {};
	hand_inputs[1]  = {};
	headset_there   = false;
	head_pose       = {};
	origin_in_stage = {};
}

int main(int argc, char** argv) {
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
