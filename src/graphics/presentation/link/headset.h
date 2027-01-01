#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HEADSET_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HEADSET_H_

#include "graphics/presentation/handPose.h"
#include "graphics/presentation/headsetSource.h"
#include "graphics/presentation/vrInput.h"
#include "session/hostPads.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace Libs::Link {

// An app's headset controllers as the title's side has them. They are one pad, described by their OpenXR interaction profile; where the hands are is said by
// the headset. Plain data, tested alone.
class Hands {
public:
	// `now_ms`: any clock. False: these are no controllers of a headset, but a pad like others.
	// `up`: the player's turn of where they point, in degrees.
	bool Step(uint64_t now_ms, const KytyLink::HostPad& pad, const KytyLink::HeadsetState& headset, Vr::VrControllerInput (&out)[2], const Vr::HandPoseRule& rule = {}, float up = 0.0f);
	// For no pad at all.
	void Gone() { *this = {}; }

private:
	uint32_t                m_plugged    = 0;
	uint64_t                m_plugged_ms = 0;
	KytyLink::PadState      m_before;
	std::array<uint64_t, 2> m_seen_ms {}; // 0: not since they were plugged in
	bool                    m_says = false; // the app tells whether they are there (HeadsetState::hands_are),
	std::array<bool, 2>     m_there {};     // and this was its last word
	Vr::VrPose              m_last[2];    // where each was seen last, as its grip is held,
	std::array<uint64_t, 2> m_last_ms {}; // and when
	uint32_t                m_described    = 0; // HostPad::described: another number may be other controllers
	uint64_t                m_described_ms = 0;
	Vr::VrPose              m_aim[2]; // where each points, as its grip sees it: the same for as long as they are these controllers
};

// What Vr has of a pose, a gaze, lenses.
[[nodiscard]] Vr::VrPose  PoseOf(const std::optional<KytyLink::Pose>& pose);
[[nodiscard]] std::string ProfileName(const KytyLink::HostPad& pad); // the last part of its path

// An app's headset, for as long as the app is there: gives what it says to Vr (headsetShared.h) and sends back how the controllers shake.
class Headset {
public:
	// `source`: KytyLink as a source of headsets. `name`: for the menu. `controllers`: false: they are left out.
	Headset(Vr::HeadsetSource& source, KytyLink::HostPads& pads, const std::string& name, bool controllers);
	~Headset(); // afterwards the title does not have it
	Headset(const Headset&)            = delete;
	Headset& operator=(const Headset&) = delete;

	// When something came from it, or a title's haptics changed, and some times a second.
	void Look();

private:
	Vr::HeadsetSource&  m_source;
	KytyLink::HostPads& m_pads;
	Vr::HeadsetFacts    m_facts;
	const bool          m_with_controllers;
	Hands               m_hands;
	uint32_t            m_described = 0; // HostPad::described of the controllers, for the log
	uint32_t            m_recentred = 0;
	uint32_t            m_read      = 0; // HeadsetShared::read, as the session was told
	bool                m_first     = true;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HEADSET_H_
