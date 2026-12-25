#include "graphics/picture/control/ledgerSwitch.h"

#include <cstdio>
#include <cstdlib>

namespace Picture::Control {

LedgerMode ReadLedgerMode() {
	const char* const v    = std::getenv("KYTY_FRAME_LEDGER");
	const auto        mode = LedgerModeOf(v);
	if (!mode) std::fprintf(stderr, "KYTY_FRAME_LEDGER=%s is not known (0, 1, 2, stamp): the frame ledger stays off\n", v);
	return mode.value_or(LedgerMode::Off);
}

} // namespace Picture::Control
