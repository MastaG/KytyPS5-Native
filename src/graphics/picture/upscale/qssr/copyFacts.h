// What stands in the way of QSSR for a game before anything of it is loaded: Kyty's copy, its checks, and how the last run with it ended. A value; the store
// makes it (library.h), once at the start of a game and once more when Kyty's own look at the copy is over.
#pragma once
#include <cstdint>
#include <string>

namespace Picture::Upscale::Qssr {

enum class Copy : uint8_t {
	NotKnownYet, // the store has not been asked, or is still busy with the file of this game
	None,
	UnknownBuild, // there is none, and a game has brought a build that this Kyty does not know and may not try (Untested::Refuse): `detail` is what it calls itself
	Damaged,
	Encrypted,
	Unusable,     // there is one, or there should be, and it cannot be read: `detail`
	BeingChecked, // Kyty looks at it now
	Unchecked,    // nobody has: there was too little memory for it, or `detail` says why a look at this start of a game has left no answer
	Refused,      // the look has said no: `detail` says why, where that is known
	LookFailed,   // it has come to a bad end of its own every time, and is not made again: `detail` says to which
	Ready
};
struct CopyFacts {
	Copy        copy = Copy::NotKnownYet;
	std::string detail {};
	bool        in_game = false; // the game that runs brings the library itself
	std::string untested {};     // the copy is of a build that nobody has tested with Kyty: what it calls itself. "": it is of a tested one, or there is none
	std::string bad_end {};      // when the last run with it began, if that one did not end in order (library.h, RunMark). "": it did
	bool        operator==(const CopyFacts&) const = default;
};

constexpr const char* Name(Copy copy) { // for the log
	constexpr const char* kNames[] = {"not known yet", "none", "unknown build", "damaged", "encrypted", "unusable", "being checked", "unchecked", "refused", "look failed", "ready"};
	return kNames[static_cast<uint8_t>(copy)];
}

} // namespace Picture::Upscale::Qssr
