#include "graphics/picture/control/upscalerPick.h"

#include <algorithm>
#include <limits>

namespace Picture::Control {

namespace {
bool LacksMemory(const Cause& why) {
	return why.code == Because::Memory;
}
} // namespace

void UpscalerPick::Choose(UpscalerKind by_player) {
	chosen_ = by_player;
	held_   = {};
}
void UpscalerPick::OtherSize() {
	for (auto& held: held_) {
		if (LacksMemory(held.why)) held = {};
	}
}

void UpscalerPick::Runs(UpscalerKind which) {
	Of(which).why = {};
	Of(which).back.Runs();
}
void UpscalerPick::Failed(UpscalerKind which, const Cause& why, bool passes, long need) {
	auto& held = Of(which);
	if (held.why.code == Because::None) held.back.Lost(LacksMemory(why) ? std::max(0L, need) : 0);
	held.why    = why;
	held.passes = passes;
}

UpscalerKind UpscalerPick::Next(const Facts& facts, UpscalerKind runs, const Memory::SystemMemory& now, long given_back) {
	auto waits        = UpscalerKind::Game;
	long least_lacked = std::numeric_limits<long>::max(); // what there was no room for, among those before
	for (const auto which: Order()) {
		if (which == UpscalerKind::Game || facts.against[static_cast<size_t>(which)].code != Because::None) continue;
		auto&      held   = Of(which);
		const long need   = facts.need[static_cast<size_t>(which)];
		const bool memory = LacksMemory(held.why);
		// (the one that is tried, or waits, is brought back by its own session: memory/returnRule.h)
		if (held.why.code != Because::None && held.passes && which != runs &&
		    held.back.StillWaits(memory ? now : Memory::SystemMemory {}, memory ? std::max(0L, need) : 0, given_back) == Memory::ReturnRule::Wait::None) {
			held.why = {};
		}
		if (held.why.code == Because::None) {
			if (need < 0 || need < least_lacked) return which;
			continue; // (it would find no room either)
		}
		if (held.passes && waits == UpscalerKind::Game) waits = which;
		if (memory && need >= 0) least_lacked = std::min(least_lacked, need);
	}
	return waits != UpscalerKind::Game ? waits : UpscalerKind::Fsr3; // (nothing else is left: its own failure is told then)
}
bool UpscalerPick::WaitsForMemory() const {
	return std::any_of(held_.begin(), held_.end(), [](const Held& held) { return held.passes && LacksMemory(held.why); });
}

// A pick of Kyty's is not worth a word where there is no QSSR for this game: the player has asked for nothing. It is where it has run, or would have, and failed.
UpscalerPick::Told UpscalerPick::ToTell(const Facts& facts, UpscalerKind runs) const {
	const auto asked = chosen_ != UpscalerKind::Game ? chosen_ : UpscalerKind::Qssr;
	if (asked == runs) return {};
	const auto& against = facts.against[static_cast<size_t>(asked)];
	const auto& why     = against.code != Because::None ? against : Of(asked).why;
	if (chosen_ == UpscalerKind::Game && against.code != Because::None && against.code != Because::BadEnd) return {};
	return why.code != Because::None ? Told {asked, why} : Told {};
}

} // namespace Picture::Control
