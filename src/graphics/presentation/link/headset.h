#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HEADSET_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HEADSET_H_

#include "graphics/presentation/vrInput.h"
#include "session/hostPads.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace Libs::Link {

// An app's headset controllers as the title's side has them. They are one pad, described by their OpenXR interaction profile; where the hands are is said by
// the headset. Plain data, tested alone.
class Hands {
public:
	// `now_ms`: any clock. False: these are no controllers of a headset, but a pad like others.
	bool Step(uint64_t now_ms, const KytyLink::HostPad& pad, const KytyLink::HeadsetState& headset, Vr::VrControllerInput (&out)[2]);
	// For no pad at all.
	void Gone() { *this = {}; }

private:
	uint32_t                m_plugged = 0;
	KytyLink::PadState      m_before;
	std::array<uint64_t, 2> m_seen_ms {}; // 0: not since they were plugged in
};

// What Vr has of a pose, a gaze, lenses.
[[nodiscard]] Vr::VrPose  PoseOf(const std::optional<KytyLink::Pose>& pose);
[[nodiscard]] std::string ProfileName(const KytyLink::HostPad& pad); // the last part of its path

// An app's headset, for as long as the app is there: gives what it says to Vr (headsetShared.h) and sends back how the controllers shake. A thread of its own,
// which sleeps until something came, or a title's haptics changed.
class Headset {
public:
	explicit Headset(KytyLink::HostPads& pads);
	~Headset(); // afterwards the title has no headset
	Headset(const Headset&)            = delete;
	Headset& operator=(const Headset&) = delete;

	// Any thread; does not wait.
	void News();

private:
	void Main();
	void Look();

	KytyLink::HostPads&     m_pads;
	Hands                   m_hands;
	uint32_t                m_described = 0; // HostPad::described of the controllers, for the log
	uint32_t                m_recentred = 0;
	bool                    m_first     = true;
	std::mutex              m_mutex; // for these
	std::condition_variable m_wake;
	bool                    m_news = false;
	bool                    m_run  = true;
	std::thread             m_thread; // last: it uses what stands above
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HEADSET_H_
