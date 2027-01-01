#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_VRMOTION_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_VRMOTION_H_

#include "graphics/presentation/vrInput.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

// How fast the head and the controllers move and turn, from one pose to the next. A headset on another machine sends poses only, and the speeds its software
// gives for controllers are not always right, so they are made here, in one way for every headset.
namespace Libs::Vr {

// The way from a to b, as a turn about an axis of the space both are given in; its length is the angle in radians.
[[nodiscard]] inline std::array<float, 3> TurnBetween(const VrPose& a, const VrPose& b) {
	const auto [ax, ay, az, aw] = a.orientation;
	const auto [bx, by, bz, bw] = b.orientation;
	float       x = aw * bx - bw * ax + ay * bz - az * by;
	float       y = aw * by - bw * ay + az * bx - ax * bz;
	float       z = aw * bz - bw * az + ax * by - ay * bx;
	float       w = ax * bx + ay * by + az * bz + aw * bw;
	const float s = w < 0.0f ? -1.0f : 1.0f; // the shorter way round
	x *= s, y *= s, z *= s, w *= s;
	const float length = std::sqrt(x * x + y * y + z * z);
	const float by_sin = length > 1e-7f ? 2.0f * std::atan2(length, w) / length : 2.0f;
	return {x * by_sin, y * by_sin, z * by_sin};
}

// One thing that is tracked. The speed is that of the last 50 ms and not that from the last pose to this one: a hand that is held still trembles by some
// 0.1 degrees from pose to pose, which would be a turn of up to 0.5 radians a second. (Recorded, 1010 poses of a hand at rest: PPSA01556 takes a controller
// as at rest below 0.314 radians a second and 1 m/s2. Over 4 poses 99 % of them are, from pose to pose 52 %.) So it is that of 25 ms before the pose, and
// the acceleration that of 50 ms before.
class PoseMotion {
public:
	static constexpr double SPAN_S = 0.05;
	static constexpr double GAP_S  = 0.06; // without a pose for longer: nobody knows the way between
	// From one pose to the next. Taken to be more than a hand does (the fastest turn in the recording was 20): it was found again in another place.
	static constexpr float MOST_M_S = 15.0f, MOST_RAD_S = 70.0f;

	// At every new pose, `at_s` by any clock that runs evenly. `unseen`: as VrControllerInput has it. One that is seen again leaps to where it is.
	void Step(double at_s, const VrPose& pose, bool unseen = false) {
		if (m_count != 0 && at_s == Last(0).at_s) {
			return;
		}
		if (m_count != 0 && !(unseen == m_unseen && at_s > Last(0).at_s && at_s - Last(0).at_s <= GAP_S && !Leaps(at_s, pose))) {
			*this = {};
		}
		if (!pose.valid) {
			*this = {};
			return;
		}
		m_unseen        = unseen;
		m_poses[m_next] = {at_s, pose};
		m_next          = (m_next + 1) % m_poses.size();
		m_count         = std::min(m_count + 1, m_poses.size());
		m_motion        = {};
		const size_t half = Before(0);
		const size_t full = half != 0 ? Before(half) : 0;
		if (full == 0) {
			return;
		}
		const auto& now = Last(0);
		const auto& mid = Last(half);
		const auto& old = Last(full);
		const auto  dt = static_cast<float>(now.at_s - mid.at_s), before = static_cast<float>(mid.at_s - old.at_s);
		const auto  turn = TurnBetween(mid.pose, now.pose);
		VrMotion    motion {.valid = true};
		for (size_t i = 0; i < 3; i++) {
			motion.velocity[i]     = (now.pose.position[i] - mid.pose.position[i]) / dt;
			const float was        = (mid.pose.position[i] - old.pose.position[i]) / before;
			motion.acceleration[i] = (motion.velocity[i] - was) / ((dt + before) / 2.0f);
			motion.turning[i]      = turn[i] / dt;
		}
		m_motion = motion;
	}
	[[nodiscard]] const VrMotion& Now() const { return m_motion; }

private:
	struct At {
		double at_s = 0.0;
		VrPose pose;
	};
	[[nodiscard]] const At& Last(size_t back) const { return m_poses[(m_next + m_poses.size() - 1 - back) % m_poses.size()]; }
	[[nodiscard]] bool Leaps(double at_s, const VrPose& pose) const {
		const auto& last = Last(0);
		const auto  dt   = static_cast<float>(at_s - last.at_s);
		const auto  turn = TurnBetween(last.pose, pose);
		const float way  = std::hypot(pose.position[0] - last.pose.position[0], pose.position[1] - last.pose.position[1], pose.position[2] - last.pose.position[2]);
		return !(way <= MOST_M_S * dt && std::hypot(turn[0], turn[1], turn[2]) <= MOST_RAD_S * dt);
	}
	// The pose that is SPAN_S older than the one `from` back, or the nearest to that; 0: there is none yet.
	[[nodiscard]] size_t Before(size_t from) const {
		for (size_t back = from + 1; back < m_count; back++) {
			const double span = Last(from).at_s - Last(back).at_s;
			if (span >= SPAN_S) {
				const double shorter = Last(from).at_s - Last(back - 1).at_s;
				return back - 1 > from && SPAN_S - shorter < span - SPAN_S ? back - 1 : back;
			}
		}
		return 0;
	}

	std::array<At, 32> m_poses; // twice the span at 144 a second and some to spare
	size_t             m_next = 0, m_count = 0;
	bool               m_unseen = false;
	VrMotion           m_motion;
};

// The head and both controllers.
class HeadsetMotion {
public:
	// A state of a headset on another machine: its number, and when it came. A network brings them unevenly, so the time between two is taken from how many
	// lie between them and how long one takes. Each is counted once.
	void Step(uint64_t number, uint64_t came_ms, const VrPose& head, const VrControllerInput (&hands)[2], const VrPose& origin) {
		if (m_kept != 0) {
			const auto& last = m_when[(m_kept - 1) % m_when.size()];
			if (number == last.number) {
				return;
			}
			if (number < last.number || came_ms < last.came_ms) { // another app, that counts anew
				*this = {};
			} else {
				const double apart_s = static_cast<double>(number - last.number) * m_each_s;
				const double came_s  = static_cast<double>(came_ms - last.came_ms) / 1000.0;
				m_at_s += apart_s;
				// The app made none for a while: its numbers do not tell for how long, nor what happened meanwhile.
				if (came_s - apart_s > PAUSE_S) {
					Forget();
					m_kept = 0;
				}
			}
		}
		m_when[m_kept++ % m_when.size()] = {number, came_ms};
		if (const double each_s = Pace(); each_s != 0.0) {
			m_each_s = each_s;
		}
		if (m_each_s == 0.0) {
			return;
		}
		StepAt(m_at_s, came_ms, head, hands, origin);
	}
	// One whose poses are for a known time; `now_ms`: HeadsetNowMs.
	void StepAt(double at_s, uint64_t now_ms, const VrPose& head, const VrControllerInput (&hands)[2], const VrPose& origin) {
		if (Moved(origin)) {
			Forget();
		}
		m_origin = origin;
		m_last_ms = now_ms;
		m_of[0].Step(at_s, head);
		m_of[1].Step(at_s, hands[0].pose, hands[0].unseen);
		m_of[2].Step(at_s, hands[1].pose, hands[1].unseen);
	}
	// Nobody knows it any more when the headset has been silent for a while.
	[[nodiscard]] VrMotion Head(uint64_t now_ms) const { return Of(0, now_ms); }
	[[nodiscard]] VrMotion Hand(size_t hand, uint64_t now_ms) const { return Of(1 + hand, now_ms); }

private:
	static constexpr uint64_t SILENT_MS = 100;
	static constexpr double   PAUSE_S = 0.06, KNOWN_S = 0.8;
	struct When {
		uint64_t number = 0, came_ms = 0;
	};
	void Forget() { m_of = {}; }
	[[nodiscard]] VrMotion Of(size_t which, uint64_t now_ms) const { return now_ms <= m_last_ms + SILENT_MS ? m_of[which].Now() : VrMotion {}; }
	// How long one state takes: the middle one of all that is said by two that are half of those kept apart. A few that came late, or that waited somewhere and
	// came together, do not change it. 0: not known yet.
	[[nodiscard]] double Pace() const {
		const size_t count = std::min<uint64_t>(m_kept, m_when.size());
		const auto   at    = [&](size_t i) -> const When& { return m_when[(m_kept - count + i) % m_when.size()]; };
		if (count < 8 || static_cast<double>(at(count - 1).came_ms - at(0).came_ms) < KNOWN_S * 1000.0) {
			return 0.0;
		}
		std::array<double, 64> said;
		const size_t           half = count / 2;
		for (size_t i = 0; i < half; i++) {
			const auto &a = at(i), &b = at(i + count - half);
			said[i]       = static_cast<double>(b.came_ms - a.came_ms) / 1000.0 / static_cast<double>(b.number - a.number);
		}
		std::nth_element(said.begin(), said.begin() + static_cast<ptrdiff_t>(half / 2), said.begin() + static_cast<ptrdiff_t>(half));
		const double each_s = said[half / 2];
		return each_s >= 0.004 && each_s <= 0.04 ? each_s : 0.0;
	}
	// The place that all poses are seen from is another one: the player has recentred, or the headset has
	// put the room right. By less than this it counts as standing still.
	[[nodiscard]] bool Moved(const VrPose& origin) const {
		float way2 = 0.0f, turn2 = 0.0f;
		const auto turn = TurnBetween(m_origin, origin);
		for (size_t i = 0; i < 3; i++) {
			const float way = origin.position[i] - m_origin.position[i];
			way2 += way * way;
			turn2 += turn[i] * turn[i];
		}
		return origin.valid != m_origin.valid || way2 > 0.005f * 0.005f || turn2 > 0.005f * 0.005f;
	}

	std::array<PoseMotion, 3> m_of;
	VrPose                    m_origin;
	std::array<When, 128>     m_when; // the last ones
	uint64_t                  m_kept = 0, m_last_ms = 0;
	double                    m_at_s = 0.0, m_each_s = 0.0;
};

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_VRMOTION_H_
