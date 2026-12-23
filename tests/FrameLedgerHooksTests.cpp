// The frame ledger's switch and hooks (graphics/native_gpu/frameLedgerHooks.h): what a part records, with the switch off and on. The switch is
// read once at start, so the program runs itself again for each of its values.
#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/picture/base/base.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unistd.h>

using namespace Picture;

namespace {
void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "FrameLedgerHooksTests: failed: %s (switch %s)\n", what, LedgerOn() ? "on" : "off");
		std::exit(1);
	}
}
constexpr uint64_t A = 0x1000000, kBytes = 0x100000;
constexpr uint32_t Ctx(uint64_t request) { return 0x08000000u | static_cast<uint32_t>(request & 0xffu); }
} // namespace

void StampTests();      // FrameLedgerStampTests.cpp
void LedgerCostTests(); // FrameLedgerCostTests.cpp
void LedgerWritersTests(); // FrameLedgerWritersTests.cpp
void LedgerTranslatorTests(); // FrameLedgerTranslatorTests.cpp

int main(int, char** argv) {
	const char* const      v    = std::getenv("KYTY_FRAME_LEDGER");
	const std::string_view mode = v != nullptr ? v : "";
	Check(LedgerOn() == (mode == "1" || mode == "2" || mode == "stamp") && LedgerStampOn() == (mode == "stamp"), "off unless asked for");
	Check(Control::LedgerModeOf(nullptr) == LedgerMode::Off && Control::LedgerModeOf("") == LedgerMode::Off && Control::LedgerModeOf("0") == LedgerMode::Off &&
	          Control::LedgerModeOf("1") == LedgerMode::Watch && Control::LedgerModeOf("2") == LedgerMode::Decide && Control::LedgerModeOf("stamp") == LedgerMode::Stamp,
	      "its values");
	for (const char* v: {"3", "on", "Stamp", "1 "}) Check(!Control::LedgerModeOf(v), "a value nobody knows");
	{ // Whose guides a flip has: today's answer, and only with 2 the ledger's, which is never "not known".
		const FlipFrame frame {.shown = {FrameId {9}}, .id = 7}, unnumbered {.shown = {FrameId {9}}}, none;
		Check(LedgerDecides() == (mode == "2"), "decides when asked to");
		if (LedgerDecides()) {
			Check(LedgerGuides(frame, 5) == 7 && LedgerGuides(frame, 0) == 7, "the ledger's frame");
			for (const uint64_t today: {0, 5}) {
				Check(LedgerGuides(unnumbered, today) == FrameGen::kNoGuides && LedgerGuides(none, today) == FrameGen::kNoGuides, "none is not a guess");
			}
		} else {
			Check(LedgerGuides(frame, 5) == 5 && LedgerGuides(none, 5) == 5 && LedgerGuides(frame, 0) == 0, "today's answer as it is");
		}
	}
	{ // The switch: a part of the graphics ring records while it is translated, and only with the switch on.
		Check(!LedgerSees(), "outside a part");
		{
			LedgerPart other(false);
			Check(!LedgerRecords() && LedgerSees() == LedgerOn(), "another ring's part does not record");
		}
		LedgerPart part(true);
		Check(LedgerRecords() == LedgerOn() && LedgerSees() == LedgerOn(), "with the switch alone");
		part.Translated();
		Check(!LedgerRecords() && !LedgerSees(), "what is translated for a diagnostic does not count");
	}
	if (LedgerOn()) { // A part counts when it is accepted and leaves nothing when it is not.
		FlipLedger& s          = TheFlipLedger();
		const uint64_t     targets[8] = {A};
		s.AddSurface(A, kBytes);
		s.Reserve(Ctx(1), 1, A);
		for (const bool accept: {false, true}) {
			LedgerPart part(true);
			s.Call(true), s.Named(accept ? 4 : 3), s.Draw(targets), s.Flip(Ctx(1));
			part.Translated();
			if (accept) part.Accept();
		}
		s.Take(Ctx(1), 1, true);
		char        line[1536];
		std::string counts;
		s.Compare(1, A, 4, line, sizeof(line));
		for (uint64_t i = 2; i <= FlipLedger::kEvery; i++) {
			if (s.Compare(1000 + i, 0, 0, line, sizeof(line))) counts = line;
		}
		Check(counts.find("\"agree\":1,\"differ\":0") != std::string::npos && counts.find("\"opened\":1,") != std::string::npos, "the accepted part alone");
	}
	if (LedgerOn()) { // The cost: every 600 flips one line, with the calls of each thread; RECORD's are counted from the timed ones.
		static std::string cost;
		LogSetSink([](const char* line) {
			if (std::string_view(line).find("frame_ledger_cost") != std::string_view::npos) cost = line;
		});
		const uint64_t targets[8] = {A};
		for (uint64_t i = 1; i <= 2 * FlipLedger::kEvery; i++) {
			for (uint32_t k = 0; k < kLedgerEach; k++) LedgerRecord(LedgerCall::Draw)->Draw(targets);
			if (i > FlipLedger::kEvery) LedgerTake(Ctx(i), i);
			(void)LedgerCompare(100000 + i, 0, 0);
		}
		Check(cost.find("\"flips\":600,\"record\":{\"calls\":36600,") != std::string::npos, "RECORD's calls");
		Check(cost.find("\"mark\":{\"calls\":600,") != std::string::npos && cost.find("\"present\":{\"calls\":600,") != std::string::npos, "the others'");
		LogSetSink(nullptr);
		std::printf("%s\n", cost.c_str());
	}
	if (LedgerOn()) { // Flips without a frame: the player hears of them with 2 alone, and only while frame generation takes guides.
		LogSetSink([](const char*) {});
		for (uint32_t i = 0; i < MissingGuides::kFlips; i++) (void)LedgerCompare(900000 + i, 0, 0); // (from the CPU)
		LogSetSink(nullptr);
	}
	Check(LedgerMissing(true) == (LedgerDecides() ? NoGuides::FromCpu : NoGuides::None) && LedgerMissing(false) == NoGuides::None, "why there are no guides");
	StampTests();
	LedgerWritersTests();
	LedgerTranslatorTests(); // (before the cost: a part that runs as written leaves the translator's copy of the registers incomplete)
	LedgerCostTests();
	std::printf("FrameLedgerHooksTests: ok, KYTY_FRAME_LEDGER=%s\n", v != nullptr ? v : "(unset)");
	std::fflush(stdout);
	if (const char* next = v == nullptr ? "0" : mode == "0" ? "1" : mode == "1" ? "2" : mode == "2" ? "stamp" : mode == "stamp" ? "watch" : nullptr; next != nullptr) {
		setenv("KYTY_FRAME_LEDGER", next, 1);
		execv("/proc/self/exe", argv);
		Check(false, "to run again");
	}
	return 0;
}
