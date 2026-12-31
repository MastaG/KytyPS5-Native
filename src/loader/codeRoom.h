#pragma once

// The room behind a title's code: the zeros between its end and that of its last page. Nothing of the title's uses them, and they are near enough for a jump. Two want
// them: Kyty, for the code it generates and what that works with (loader/fadePattern.h, loader/taaJitterOrder.h, loader/noiseOrder.h, loader/drsGrid.h), and a patch of the player's
// (loader/gamePatch.h). That such bytes are zero does not say that nobody has them: a patch may keep there what is zero at first.
//
// Kyty's fixes come first (the owner, 31 December 2026: "fixes are more important than any patches"): they take their pieces before a patch of the player's is
// applied, and one that needs the same bytes is left out, which the player is told. A patch that writes one byte there may use any other beside it, so it is left
// out too, unless it says that it uses only what it writes (CodeRoom="written", loader/gamePatch.cpp) and that lies behind Kyty's pieces. For such a one Kyty leaves
// the last page free where there are two whole ones. Without a piece of Kyty's the room is the patch's, and what comes later leaves it alone.
//
// With patches of the player's Kyty takes a block of its own behind the executable instead (GiveOwn, the runtime linker): then the room is the patches', and both
// are there. Where that block cannot be had, it is as above.
//
// Kyty's changes share theirs: code from the front, data from the back, and never both in one page of 4 KiB, since a write beside code that runs costs the
// processor the code it has decoded. For the same reason no data comes into the page in which the title's code ends.
//
// It is used while the title is loaded, by one thread.

#include "loader/bytePatch.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>

namespace Loader {

class CodeRoom {
public:
	static constexpr uint32_t kLine = 64, kPage = 4096;

	// Where the two pieces of one change lie, from the executable's start; each begins a line.
	struct Pieces {
		uint32_t code = 0, data = 0;
	};

	// A patch of the player's writes there. False: Kyty has pieces there, and the patch must not be written.
	bool TakeForPlayer() {
		players_ = players_ || !Kytys();
		return players_;
	}
	// One that uses nothing there before `first`, from the executable's start.
	bool TakeForPlayer(uint64_t first) {
		if (Kytys()) return first >= kytys_end_;
		end_ = std::min(end_, first / kPage * kPage);
		return true;
	}
	[[nodiscard]] bool Players() const { return players_; }
	[[nodiscard]] bool Kytys() const { return code_end_ != 0 && own_end_ == 0; }
	// Whether a place behind the title's code is in Kyty's part. It held zeros.
	[[nodiscard]] bool KytysAt(uint64_t at) const { return Kytys() && at < kytys_end_; }

	// Zeros for Kyty alone, from `first` to `end` as seen from the executable's start and near enough for a jump. Before the first Take.
	void GiveOwn(uint64_t first, uint64_t end) {
		if (code_end_ == 0 && first < end && end <= INT32_MAX) own_ = first, own_end_ = end;
	}

	// Both pieces or nothing, for one of Kyty's changes. `data` may be 0.
	std::optional<Pieces> Take(const LoadedCode& title, uint32_t code, uint32_t data) {
		const bool     own   = own_end_ != 0;
		const uint64_t begin = own ? own_ : title.bytes;
		uint64_t       end   = own ? own_end_ : std::min(title.bytes + title.spare, end_);
		if (!own && end_ == UINT64_MAX && end >= Up(title.bytes, kPage) + 2 * kPage) end = end / kPage * kPage - kPage; // (the last one is a patch's)
		const uint64_t from = Up(std::max(begin, code_end_), kLine), back = data_at_ != 0 ? data_at_ : end;
		if ((players_ && !own) || title.text == nullptr || end > INT32_MAX || back < data) return std::nullopt;
		const uint64_t work = data != 0 ? (back - data) / kLine * kLine : back;
		const uint64_t to   = work != end ? work / kPage * kPage : end; // so far code may go
		if (from + code > to) return std::nullopt;
		const auto zero = [](uint8_t b) { return b == 0; };
		if (!std::all_of(title.text + std::max(begin, code_end_), title.text + back, zero)) return std::nullopt;
		code_end_ = from + code, kytys_end_ = own ? 0 : end;
		if (data != 0) data_at_ = work;
		return Pieces {.code = static_cast<uint32_t>(from), .data = static_cast<uint32_t>(data != 0 ? work : 0)};
	}
	// Why Take has given nothing.
	[[nodiscard]] const char* WhyNot() const { return own_end_ == 0 && (players_ || end_ != UINT64_MAX) ? "a patch of the player's uses the room behind its code" : "there is no room behind its code"; }

private:
	static constexpr uint64_t Up(uint64_t at, uint64_t to) { return (at + to - 1) / to * to; }

	bool     players_  = false;
	uint64_t end_     = UINT64_MAX;       // where a patch of the player's begins that says what it uses
	uint64_t code_end_ = 0, data_at_ = 0; // of what Kyty has; 0: nothing
	uint64_t kytys_end_ = 0;              // up to where the room is Kyty's
	uint64_t own_ = 0, own_end_ = 0;      // Kyty's block; 0: none
};

// `patch` with a jump to `to` in the place of its bytes, and nops up to its length, which is five at least.
inline BytePatch WithJump(BytePatch patch, uint32_t to) {
	constexpr uint32_t kJump = 5;
	const auto         way   = static_cast<int32_t>(static_cast<int64_t>(to) - (int64_t {patch.rva} + kJump));
	std::fill(std::begin(patch.to), std::end(patch.to), uint8_t {0x90});
	patch.to[0] = 0xe9;
	std::memcpy(patch.to + 1, &way, sizeof(way));
	return patch;
}

} // namespace Loader
