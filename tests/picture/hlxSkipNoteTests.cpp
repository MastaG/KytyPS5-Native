// HLX FSR 4's running tier and its skip list from HelixSR's HLX_FSR.log (picture/upscale/hlxSkipNote.h), for the Home menu's
// status line. The log lines are HelixSR 3.4.1's, as the BC-250 wrote them on 2026-12-12 (12:52 with HLX_FSR_skip.txt
// holding tiers 0, 8 and 2; 13:22 with the file moved aside). Pure text, so it runs everywhere.
#include "graphics/picture/upscale/hlxSkipNote.h"
#include "picture/check.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using Picture::Upscale::HlxSkip::LogFacts;
using Picture::Upscale::HlxSkip::Note;
using Picture::Upscale::HlxSkip::Parse;
using Picture::Upscale::HlxSkip::ReadTail;

namespace {

const char* const kHead = "[13:22:08.424000] [I] HLX-FSR-4 loaded (build Nov 15 2026 19:28:31)\n"
                          "[13:22:08.424000] [I] HLX-FSR-4 AMD's original (<name>.amd.dll or <name>.original.dll) not next to this file: HLX FSR 4 only\n"
                          "[13:22:08.424000] [I] HLX-FSR-4 GPU: AMD BC-250 (RADV GFX1013) (PCI 1002:13fe)\n"
                          "[13:22:08.580000] [I] HLX-FSR-4 GPU caps: shader model 6.8, native 16-bit ops yes, wave lanes 32-64, VRS yes\n"
                          "[13:22:08.580000] [I] HLX-FSR-4 RADV: yes, no hardware int8 dot product (INT8 set skipped)\n";
const char* const kTier0 = "[13:22:08.707000] [I] HLX-FSR-4 own runtime active: fast-m-std-k03 (tier 0), output 3840x2160, max render 2560x1440, flags 0x79\n";
std::string Skip(int tier) {
	return "[12:52:47.829000] [I] HLX-FSR-4 own runtime: tier " + std::to_string(tier) +
	       " skipped, the game ended while it was being built on this Proton or driver (delete HLX_FSR_skip.txt to try it again)\n";
}
const char* const kTier1 = "[12:52:48.101000] [I] HLX-FSR-4 own runtime active: pascal-m-std-k03 (tier 1), output 3840x2160, max render 2560x1440, flags 0x79\n";

} // namespace

PICTURE_TEST(SkipNoteTier0NoSkip) {
	const LogFacts f = Parse(std::string(kHead) + kTier0);
	CHECK(f.active_tier == 0); // tier 0 read
	CHECK(f.active_set == "fast-m-std-k03"); // set name read
	CHECK(f.skipped.empty()); // nothing skipped
	CHECK(Note(f).empty()); // no note at tier 0
}

PICTURE_TEST(SkipNoteSkipListForcesTier1) {
	const LogFacts f = Parse(std::string(kHead) + Skip(0) + Skip(8) + Skip(2) + kTier1);
	CHECK(f.active_tier == 1); // tier 1 read
	CHECK(f.active_set == "pascal-m-std-k03"); // set name read
	CHECK(f.skipped.size() == 3 && f.skipped[0] == 0 && f.skipped[1] == 8 && f.skipped[2] == 2); // skipped tiers in order
	CHECK(Note(f) == "tier 1 (skip list)"); // note names the tier
}

PICTURE_TEST(SkipNoteOtherSkipReasonsNotCounted) {
	// Tiers left out for other reasons (the INT8 set, SM 6.9 on this vkd3d-proton, a build that failed on this GPU) are
	// not the skip list: no note.
	const std::string log = std::string(kHead) +
	                        "[..] [I] HLX-FSR-4 own runtime: tier 7 skipped, this vkd3d-proton cannot build shader model 6.9 shaders (Proton Hotfix and "
	                        "Proton Experimental can)\n"
	                        "[..] [I] HLX-FSR-4 own runtime: tier 0 shader set fast-m-std-k03 could not be built on this GPU\n" +
	                        kTier1;
	const LogFacts f = Parse(log);
	CHECK(f.active_tier == 1); // tier 1 read
	CHECK(f.skipped.empty()); // other reasons are not the skip list
	CHECK(Note(f).empty()); // no note
}

PICTURE_TEST(SkipNoteNotYetActive) {
	const LogFacts f = Parse(std::string(kHead) + Skip(0));
	CHECK(f.active_tier == -1); // no running tier yet
	CHECK(f.skipped.size() == 1); // skip line read
	CHECK(Note(f).empty()); // no note before a tier runs
	CHECK(Parse("").active_tier == -1 && Note(Parse("")).empty()); // empty log
}

PICTURE_TEST(SkipNoteOnlyTheLastLoadCounts) {
	// An appended log: the earlier load ran tier 1 by the skip list, the last one tier 0.
	const LogFacts f = Parse(std::string(kHead) + Skip(0) + kTier1 + kHead + kTier0);
	CHECK(f.active_tier == 0 && f.skipped.empty()); // the last load's facts
	CHECK(Note(f).empty()); // no note
	// And the other way round.
	const LogFacts g = Parse(std::string(kHead) + kTier0 + kHead + Skip(0) + kTier1);
	CHECK(Note(g) == "tier 1 (skip list)"); // the last load's skip list
}

PICTURE_TEST(SkipNoteSkipAfterActiveIgnored) {
	// Lines after the running tier (a later message mentioning a tier) do not count.
	const LogFacts f = Parse(std::string(kHead) + kTier0 + Skip(0));
	CHECK(f.active_tier == 0 && f.skipped.empty()); // skip line after the running tier ignored
}

PICTURE_TEST(SkipNoteCrLfAndGarbage) {
	std::string log = std::string(kHead) + Skip(0) + kTier1;
	for (size_t at = log.find('\n'); at != std::string::npos; at = log.find('\n', at + 2)) log.insert(at, "\r");
	CHECK(Note(Parse(log)) == "tier 1 (skip list)"); // CRLF lines
	CHECK(Parse("own runtime active: x (tier ), y\n").active_tier == -1); // tier without digits
	CHECK(Parse("own runtime active: no tier here\n").active_tier == -1); // no tier field
	CHECK(Parse("own runtime: tier x skipped, the game ended while it was being built\n").skipped.empty()); // skip line without digits
}

PICTURE_TEST(SkipNoteReadTail) {
	char path[] = "/tmp/hlx-skip-note-XXXXXX";
	const int fd = mkstemp(path);
	CHECK(fd >= 0); // temp file
	FILE* f = fdopen(fd, "wb");
	// More than the tail's 64 KB: an old load first, the last load at the end.
	std::string old = std::string(kHead) + kTier0;
	while (old.size() < 80 * 1024) old += "[..] [I] HLX-FSR-4 filler line\n";
	const std::string last = std::string(kHead) + Skip(0) + Skip(8) + kTier1;
	std::fwrite(old.data(), 1, old.size(), f);
	std::fwrite(last.data(), 1, last.size(), f);
	std::fclose(f);
	const std::string tail = ReadTail(path);
	CHECK(tail.size() == Picture::Upscale::HlxSkip::kMaxBytes); // tail bounded
	CHECK(Note(Parse(tail)) == "tier 1 (skip list)"); // tail holds the last load
	std::remove(path);
	CHECK(ReadTail("/nonexistent/HLX_FSR.log").empty()); // missing file
}
