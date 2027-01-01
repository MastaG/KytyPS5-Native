#include "common/abi.h"
#include "graphics/presentation/vrInput.h"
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
} // namespace
HeadReading ReadHead() {
	return {head_pose, {}, head_state};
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

int main(int argc, char** argv) {
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
