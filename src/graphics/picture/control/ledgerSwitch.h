// KYTY_FRAME_LEDGER, read once at the start: what the frame ledger (graphics/picture/ledger) is there for in this run.
//   unset, 0  nothing: it is not asked and hears of nothing.
//   1         Watch: it runs beside today's code, and the log says where the answers differ. No picture depends on it.
//   2         Decide: it says whose guides a flip has.
//   stamp     Stamp: as 1, and each frame's number is drawn into its picture and read back. For a test run only: the blocks are to be seen.
#pragma once
#include <cstdint>
#include <optional>
#include <string_view>

namespace Picture::Control {

enum class LedgerMode : uint8_t { Off, Watch, Decide, Stamp };

// Nothing: no value it has. `v`: null when the variable is not set.
constexpr std::optional<LedgerMode> LedgerModeOf(const char* v) {
	const std::string_view s = v != nullptr ? v : "";
	if (s.empty() || s == "0") return LedgerMode::Off;
	if (s == "1") return LedgerMode::Watch;
	if (s == "2") return LedgerMode::Decide;
	if (s == "stamp") return LedgerMode::Stamp;
	return std::nullopt;
}
// This process's. A value nobody knows is Off, with a line on stderr.
LedgerMode ReadLedgerMode();

} // namespace Picture::Control
