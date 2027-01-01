// Whether a packet of the game's older PSSR library is what its title's route file says (guest_gpu/pssr.h, PacketForm).
//
// The newer library's packets hold nothing that Kyty has to be told of. The older one's do: which way depth runs, whether its motion vectors hold the camera's jitter
// and an offset takes it out, a mask and a depth of the frame before. A file says it, from the title's code; a packet that is otherwise is refused, and in words.
#pragma once
#include <algorithm>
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
// What goes with a cut in a packet whose motion offset does not fit: something that a mismatch of the title's arithmetic would not bring along. Null: nothing. Each of
// the 15 that four runs of PPSA21564 had is one of these (journal 2026-12-31): the packet after the game's own reset, whose offset counts from a frame that nothing was
// drawn of (9); another camera, by its near and far plane (5); a scene without jitter after one with it (5, 4 of them with another camera as well).
// `after_reset`, `range`: of the packet before.
inline const char* CutMark(const Libs::Graphics::Pssr::Request& r, const Libs::Graphics::Pssr::Extension& e, bool after_reset, const float (&range)[2]) {
	const auto same = [](float a, float b) { // (the game works its planes out anew for each frame: 1000 and 1000.00006)
		return a == b || (std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= 1e-3f * std::max(std::abs(a), std::abs(b)));
	};
	if (after_reset) return "reset";
	if (!same(e.depth_range[0], range[0]) || !same(e.depth_range[1], range[1])) return "depth range";
	if (r.jitter[0] == 0 && r.jitter[1] == 0 && e.motion_offset[0] == 0 && e.motion_offset[1] == 0) return "no jitter";
	return nullptr;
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
		if (!OffsetIsTheChange(r, e)) return "the game's motion offset is not the change of its jitter"; // (and it is no cut: PacketRoute::BeginsAtCut)
	}
	if ((e.present & Packet::kHasParticleMask) != 0 && !form.mask_left_out) return "the game gives a mask whose meaning is not known";
	if ((e.present & Packet::kHasPreviousDepth) != 0 && !form.previous_depth_left_out) return "the game gives a previous depth, and its route file does not say so";
	return nullptr;
}

} // namespace Picture::Adapters::Pssr
