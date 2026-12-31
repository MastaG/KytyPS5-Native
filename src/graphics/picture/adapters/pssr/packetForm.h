// Whether a packet of the game's older PSSR library is what its title's route file says (guest_gpu/pssr.h, PacketForm).
//
// The newer library's packets hold nothing that Kyty has to be told of. The older one's do: which way depth runs, whether its motion vectors hold the camera's jitter
// and an offset takes it out, a mask and a depth of the frame before. A file says it, from the title's code; a packet that is otherwise is refused, and in words.
#pragma once
#include <cmath>
#include <cstdint>

#include "graphics/guest_gpu/pssr.h"

namespace Picture::Adapters::Pssr {

// The bits of the game's flags that are known, as Libs::Graphics::Pssr::Flags: the older library has them 15 higher.
inline constexpr uint32_t kOlderFlagsShift = 15;
inline uint32_t           GamesFlags(const Libs::Graphics::Pssr::Extension& e) {
	return e.source == static_cast<uint32_t>(Libs::Graphics::Pssr::Source::Mfsr2) ? e.title_flags : e.title_flags >> kOlderFlagsShift;
}
// How far the motion offset may lie from the change of the jitter, in pixels: both come out of the game's own arithmetic.
inline constexpr float kOffsetSlack = 0.01f;

// Whether the motion offset is this picture's jitter less that of the packet before. Of a packet that has both (jitter_in_motion).
inline bool OffsetIsTheChange(const Libs::Graphics::Pssr::Request& r, const Libs::Graphics::Pssr::Extension& e) {
	for (int i = 0; i < 2; i++) {
		if (!(std::abs(e.motion_offset[i] - (r.jitter[i] - e.previous_jitter[i])) <= kOffsetSlack)) return false;
	}
	return true;
}
// Null: it is of that form. For a packet of either library.
inline const char* FormTrouble(const Libs::Graphics::Pssr::Request& r, const Libs::Graphics::Pssr::Extension& e, const Libs::Graphics::Pssr::PacketForm& form) {
	namespace Packet = Libs::Graphics::Pssr;
	if (e.source != static_cast<uint32_t>(form.source)) return "the game calls another PSSR than the one that it stands in for";
	if (form.source == Packet::Source::Mfsr2) return nullptr;
	constexpr uint32_t kKnown = Packet::kReverseDepth | Packet::kAutoExposure;
	if ((e.title_flags & ~(kKnown << kOlderFlagsShift)) != 0 || (e.present & Packet::kHasVrLookup) != 0) return "the game asks for something that is not known here";
	if (((GamesFlags(e) & Packet::kReverseDepth) == 0) != form.standard_depth) return "the game's depth runs the other way than its route file says";
	if (e.motion_gamma != form.motion_gamma) return "the game's motion data has another curve than its route file says";
	const float* offset = e.motion_offset;
	if (!form.jitter_in_motion) {
		if (offset[0] != 0 || offset[1] != 0) return "the game moves its motion data, and its route file does not say by what";
	} else if ((r.flags & Packet::kReset) == 0) { // (a picture without a past has no use for motion)
		if ((e.present & Packet::kHasPreviousJitter) == 0) return "the jitter of the picture before is not known";
		if (!OffsetIsTheChange(r, e)) return "the game's motion offset is not the change of its jitter"; // (more than once: PacketRoute::BeginsAtCut)
	}
	if ((e.present & Packet::kHasParticleMask) != 0 && !form.mask_left_out) return "the game gives a mask whose meaning is not known";
	if ((e.present & Packet::kHasPreviousDepth) != 0 && !form.previous_depth_left_out) return "the game gives a previous depth, and its route file does not say so";
	return nullptr;
}

} // namespace Picture::Adapters::Pssr
