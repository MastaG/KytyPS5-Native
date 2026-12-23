// The frame ledger: which frame a flip shows, for the ways a game draws and presents. And its comparison
// beside the running code (frameLedgerShadow.h).
#include "graphics/picture/ledger/frameLedger.h"
#include "graphics/picture/ledger/frameLedgerShadow.h"
#include "picture/check.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace Picture;

#define Check(CONDITION, WHAT) ((CONDITION) ? void() : PictureTests::Fail(__FILE__, __LINE__, WHAT))

namespace {
constexpr uint64_t A = 0x1000000, B = 0x2000000, C = 0x3000000, kBytes = 0x100000;
FlipId F(uint64_t i) { return static_cast<FlipId>(i); }
bool   Is(const Shown& s, FrameId f, bool again = false) {
	const auto* p = std::get_if<FrameId>(&s.frame);
	return p != nullptr && *p == f && s.again == again;
}
bool Is(const Shown& s, NoFrame why) {
	const auto* p = std::get_if<NoFrame>(&s.frame);
	return p != nullptr && *p == why;
}
struct Ledger: FrameLedger {
	Ledger() { AddSurface(A, kBytes), AddSurface(B, kBytes), AddSurface(C, kBytes); }
};

// The shadow as the emulator's hooks drive it. A flip's packet knows only the low byte of its request.
constexpr uint32_t Ctx(uint64_t request) { return 0x08000000u | static_cast<uint32_t>(request & 0xffu); }
struct Beside {
	std::unique_ptr<FrameLedgerShadow> s = std::make_unique<FrameLedgerShadow>();
	char                               line[1536] = "";
	Beside() { s->AddSurface(A, kBytes), s->AddSurface(B, kBytes), s->AddSurface(C, kBytes); }
	void Draw(uint64_t target) {
		const uint64_t targets[8] = {target};
		s->Draw(targets);
	}
	// One frame of a game: today's code numbers its call `id` (0: not at all).
	void Frame(uint64_t request, uint64_t buffer, uint64_t id) {
		s->Reserve(Ctx(request), request, buffer);
		s->Call(true);
		if (id != 0) s->Named(id);
		Draw(buffer), s->Flip(Ctx(request)), s->End(true);
	}
	bool Show(uint64_t request, uint64_t buffer, uint64_t today, bool passed = true) {
		s->Take(Ctx(request), request, passed);
		return s->Compare(request, buffer, today, line, sizeof(line));
	}
	// The next line of the regular kind, after flips that nobody recorded and that say nothing: where the counts are read.
	std::string Counts(uint64_t so_far) {
		for (uint64_t i = so_far; i < FrameLedgerShadow::kEvery; i++) {
			if (s->Compare(1000000 + i, 0, 0, line, sizeof(line))) return line;
		}
		return "";
	}
	bool Has(const char* what) const { return std::string(line).find(what) != std::string::npos; }
};
} // namespace

PICTURE_TEST(LedgerShadowAgrees) { // Agreement is silent; every 600th flip tells the counts.
	Beside b;
	bool   told = false;
	for (uint64_t i = 1; i < FrameLedgerShadow::kEvery; i++) {
		b.Frame(i, i % 2 != 0 ? A : B, 500 + i);
		told = told || b.Show(i, A, 500 + i);
	}
	Check(!told, "nothing to tell while both agree");
	b.Frame(600, A, 1100);
	Check(b.Show(600, A, 1100) && b.Has("\"flips\":600,\"agree\":600,\"differ\":0"), "the counts at the 600th flip");
	Check(b.Has("\"refused\":0") && !b.Has("difference"), "also past the low byte of the request");
}

PICTURE_TEST(LedgerShadowDiffers) { // The numbers are of one kind: the ledger's frame is compared as the number today's code gave that call.
	Beside b;
	b.Frame(1, A, 70), b.Frame(2, B, 71);
	Check(b.Show(1, A, 71) && b.Has("\"difference\":{\"flip\":1,\"buffer\":\"0x1000000\",\"today\":71,\"ledger\":70,\"frame\":1,\"again\":0}"), "a difference is told");
	Check(!b.Show(2, B, 71) && b.Counts(2).find("\"agree\":1,\"differ\":1,\"unnumbered\":0") != std::string::npos, "and counted");
}

PICTURE_TEST(LedgerShadowNumbers) { // A call today's code did not number (refused, or nothing is on), and one whose number came late (the composite's).
	Beside b;
	b.Frame(1, A, 0), b.Frame(2, B, 0);
	Check(b.Show(1, A, 9) && b.Has("\"today\":9,\"ledger\":0"), "today's code answers with another call's number");
	Check(!b.Show(2, B, 0), "today's code has no answer: no difference");
	b.s->Reserve(Ctx(3), 3, C);
	b.s->Call(true), b.s->Named(5), b.s->Named(44);
	b.Draw(C), b.s->Flip(Ctx(3)), b.s->End(true);
	Check(!b.Show(3, C, 44), "the last number of the call counts");
	const std::string c = b.Counts(3);
	Check(c.find("\"agree\":1,\"differ\":0,\"unnumbered\":1,\"today_none\":1") != std::string::npos, "each in its count");
}

PICTURE_TEST(LedgerShadowTellsSix) { // Only the first six differences are told one by one.
	Beside b;
	int    told = 0;
	for (uint64_t i = 1; i <= 20; i++) b.Frame(i, A, i), told += b.Show(i, A, i + 1) ? 1 : 0;
	Check(told == 6, "six, then the counts alone");
}

PICTURE_TEST(LedgerShadowReasons) { // The ledger has no answer: before any call, from the CPU, unproved; each reason in its count. Neither has one: said apart.
	Beside b;
	b.s->Reserve(Ctx(1), 1, A);
	b.Draw(A), b.s->Flip(Ctx(1)), b.s->End(true);
	b.Show(1, A, 3);
	b.s->Compare(2, B, 3, b.line, sizeof(b.line));
	b.Frame(4, B, 7), b.Show(4, B, 7, false);
	b.s->Compare(5, B, 0, b.line, sizeof(b.line));
	const std::string c = b.Counts(4);
	Check(c.find("\"agree\":0,\"differ\":0,\"unnumbered\":0,\"today_none\":0") != std::string::npos, "none of them compared");
	Check(c.find("\"ledger_none\":{\"no_call\":1,\"unseen_writer\":0,\"from_cpu\":1,\"from_compute\":0,\"lost\":0,\"not_finished\":1}") != std::string::npos, "the reasons");
}

PICTURE_TEST(LedgerAnswersEachFlip) { // Whose guides a flip has, or why none: every flip is counted once, whatever today's code says of it.
	Beside     b;
	const auto answer = [&](uint64_t request, uint64_t buffer, uint64_t today, bool passed = true) {
		FlipFrame f;
		f.id = 99;
		b.s->Take(Ctx(request), request, passed);
		b.line[0] = 0;
		(void)b.s->Compare(request, buffer, today, b.line, sizeof(b.line), &f);
		return f;
	};
	b.s->Reserve(Ctx(1), 1, A);
	b.Draw(A), b.s->Flip(Ctx(1)), b.s->End(true);
	auto f = answer(1, A, 0);
	Check(Is(f.shown, NoFrame::NoCall) && f.id == 0, "before any call");
	b.Frame(2, B, 70);
	f = answer(2, B, 0);
	Check(std::holds_alternative<FrameId>(f.shown.frame) && f.id == 70, "its frame, though today's code knows none");
	b.s->Reserve(Ctx(3), 3, B);
	b.s->Flip(Ctx(3)), b.s->End(true);
	f = answer(3, B, 70);
	Check(f.shown.again && f.id == 70, "nothing drawn since: the same frame, which is not taken twice");
	b.Frame(4, A, 0);
	f = answer(4, A, 70);
	Check(std::holds_alternative<FrameId>(f.shown.frame) && f.id == 0 && b.Has("\"none\":\"no_guides\""), "a frame that got no boundary");
	b.Frame(5, B, 72);
	f = answer(5, B, 72, false);
	Check(Is(f.shown, NoFrame::NotFinished) && f.id == 0 && b.Has("\"none\":\"not_finished\""), "not proved");
	Check(b.s->Compare(6, A, 72, b.line, sizeof(b.line), &f) && f.id == 0 && b.Has("\"none\":\"from_cpu\""), "from the CPU");
	const std::string c = b.Counts(6);
	const char* const get = "\"flips_get\":{\"guides\":1,\"again\":1,\"no_guides\":1,\"no_call\":1,\"unseen_writer\":0,\"from_cpu\":595,\"from_compute\":0,\"lost\":0,\"not_finished\":1}";
	Check(c.find(get) != std::string::npos, c.c_str());
}

PICTURE_TEST(LedgerFlipOfAnotherQueue) { // Not recorded, for a reason of its own; and a flip whose interrupt says nothing about its packet is still the compute queue's.
	Beside    b;
	FlipFrame f;
	for (const bool passed: {true, false}) {
		const uint64_t request = passed ? 1 : 2;
		b.s->Reserve(Ctx(request), request, A);
		b.s->Take(Ctx(request), request, passed, FlipFrom::Compute);
		(void)b.s->Compare(request, A, 0, b.line, sizeof(b.line), &f);
		Check(Is(f.shown, NoFrame::FromCompute), "a compute queue's");
	}
	b.s->Reserve(Ctx(3), 3, A);
	b.s->Take(Ctx(3), 3, true);
	(void)b.s->Compare(3, A, 0, b.line, sizeof(b.line), &f);
	Check(Is(f.shown, NoFrame::Lost), "the graphics ring's, which nobody recorded");
}

PICTURE_TEST(LedgerUnseenWriterAfterADraw) { // What a wrong answer looks like: the buffer is cleared by a draw, and what puts the frame into it is not seen. The ledger answers
  // with the frame before; it cannot know better, and counts it.
	Beside b;
	b.Frame(1, B, 10), b.Show(1, B, 10);
	b.s->Reserve(Ctx(2), 2, A);
	b.Draw(A), b.s->Call(true), b.s->Named(11), b.s->Flip(Ctx(2)), b.s->End(true);
	FlipFrame f;
	b.s->Take(Ctx(2), 2, true), (void)b.s->Compare(2, A, 11, b.line, sizeof(b.line), &f);
	Check(f.id == 10 && b.Has("\"before_call\":1,"), "the frame before the newest call");
	b.Frame(3, B, 12), b.Show(3, B, 12);
	Check(b.Counts(3).find("\"before_call\":1,") != std::string::npos, "not the flip of the newest frame");
}

PICTURE_TEST(LedgerScanCopies) { // What the CP copies in a stretch that runs as written: in its place between the calls, into every buffer it touches.
	Beside b;
	b.s->ScanBegins();
	b.s->ScanCopy(0x104, 0, A - 0x10, A + 0x10), b.s->ScanCopy(0x204, 0, B, B + 4), b.s->ScanCopy(0x208, 0, 0x7000000, 0x7000100);
	b.s->RunsAsWritten();
	b.s->Reserve(Ctx(1), 1, A), b.s->Reserve(Ctx(2), 2, B);
	b.s->Call(true), b.s->Named(1), b.s->Span(0x100, 0x100), b.s->Flip(Ctx(1));
	b.s->Call(true), b.s->Named(2);
	b.s->Cut(0x204), b.s->Draw(nullptr); // (the translator walks this one)
	b.s->Flip(Ctx(2)), b.s->End(true);
	Check(!b.Show(1, A, 1) && !b.Show(2, B, 2), "each to its call");
	const std::string c = b.Counts(2);
	Check(c.find("\"agree\":2") != std::string::npos && c.find("\"scan_unplaced\":0") != std::string::npos, "all placed");
}

PICTURE_TEST(LedgerPartTwice) { // A part that is refused and translated again: once. A command buffer submitted a second time: not another flip.
	Beside b;
	b.s->Reserve(Ctx(1), 1, A);
	b.s->Call(true), b.s->Named(10), b.Draw(A), b.s->Flip(Ctx(1)), b.s->End(false);
	b.s->Call(true), b.s->Named(11), b.Draw(A), b.s->Flip(Ctx(1)), b.s->End(true);
	Check(!b.Show(1, A, 11), "the second translation counts");
	b.Frame(2, B, 12);
	b.s->Flip(Ctx(1)), b.s->End(true); // (its label and interrupt come again; VideoOut ignores them)
	Check(!b.Show(2, B, 12), "the flip that is pending keeps its frame");
	b.Frame(257, A, 13);
	Check(!b.Show(257, A, 13), "the same low byte 256 flips later is another flip");
	const std::string c = b.Counts(3);
	Check(c.find("\"agree\":3") != std::string::npos && c.find("\"opened\":3") != std::string::npos, "three flips, three calls");
}

PICTURE_TEST(LedgerFlipSubmittedAgain) { // A command buffer comes a second time after its flip was shown: its flip packet is no flip, and does not end the next one's picture.
	Beside    b;
	FlipFrame f;
	b.Frame(1, A, 5), b.Show(1, A, 5);
	b.s->Reserve(Ctx(2), 2, A);
	b.s->Call(true), b.s->Named(6), b.Draw(A);
	b.s->Flip(Ctx(1)), b.s->Flip(Ctx(2)), b.s->End(true);
	b.s->Take(Ctx(2), 2, true), (void)b.s->Compare(2, A, 6, b.line, sizeof(b.line), &f);
	Check(f.id == 6 && !f.shown.again, "the next flip has its own frame");
}

PICTURE_TEST(LedgerNumberOfAnotherFrame) { // The numbers are kept for the last 256 frames: one that got none has not that of the frame 256 before it.
	Beside    b;
	FlipFrame f;
	for (uint64_t i = 1; i <= 257; i++) {
		b.Frame(i, A, i == 1 ? 77 : 0);
		b.s->Take(Ctx(i), i, true), (void)b.s->Compare(i, A, 0, b.line, sizeof(b.line), &f);
		Check(f.id == (i == 1 ? 77u : 0u), "its own or none");
	}
}

PICTURE_TEST(LedgerOtherOutput) { // A flip of another output, a flip that shows no buffer, a kernel context that is no flip, a call on another ring.
	Beside b;
	b.Frame(1, A, 5);
	b.s->Reserve(Ctx(2), 0, B);
	b.s->Flip(Ctx(2)), b.s->Flip(0x08100001u), b.s->Call(false), b.s->End(true);
	b.s->Take(Ctx(2), 2, true);
	Check(!b.Show(1, A, 5), "the main output's flip is not disturbed");
	b.s->Reserve(Ctx(3), 3, 0);
	b.s->Flip(Ctx(3)), b.s->End(true);
	b.s->Take(Ctx(3), 3, true);
	const std::string c = b.Counts(1);
	Check(c.find("\"opened\":1,") != std::string::npos, "one call");
	Check(c.find("\"calls_off_ring\":1") != std::string::npos, "the other ring's call is counted");
}

PICTURE_TEST(LedgerCallElsewhere) { // A game whose upscale call moves to another ring: the last call on this ring is not the game's last any more. Its consumer here still
  // puts numbers into this ring's commands: they are not that old call's.
	Beside b;
	b.Frame(1, A, 5);
	Check(!b.Show(1, A, 5), "on this ring");
	b.s->Call(false);
	b.s->Reserve(Ctx(2), 2, B);
	b.s->Named(6), b.Draw(B), b.s->Flip(Ctx(2)), b.s->End(true);
	Check(b.Show(2, B, 6) && b.Has("\"none\":\"lost\""), "no answer, and why");
	b.Frame(3, C, 7);
	Check(!b.Show(3, C, 7), "back on this ring");
	const std::string c = b.Counts(3);
	Check(c.find("\"agree\":2,\"differ\":0") != std::string::npos && c.find("\"ledger_none\":{\"no_call\":0,\"unseen_writer\":0,\"from_cpu\":0,\"from_compute\":0,\"lost\":1") != std::string::npos &&
	          c.find("\"lost\":1") != std::string::npos && c.find("\"renumbered\":0") != std::string::npos,
	      "not known in between");
}

PICTURE_TEST(LedgerCallKnownByPacket) { // An FSR 3 call is recognised at its first job only until its last job is taken: in a part that is translated again it is known by the
  // packet, with its number. Not in the part after that.
	Beside b;
	b.Frame(1, A, 10);
	b.s->Reserve(Ctx(2), 2, B);
	b.s->Dispatch(true, 0x900, true), b.s->Dispatch(true, 0x940, false), b.s->Named(11);
	b.Draw(B), b.s->Flip(Ctx(2)), b.s->End(false);
	b.s->Dispatch(true, 0x900, false), b.s->Dispatch(true, 0x940, false);
	b.Draw(B), b.s->Flip(Ctx(2)), b.s->End(true);
	Check(!b.Show(1, A, 10) && !b.Show(2, B, 11), "the second translation has the same call");
	b.s->Dispatch(true, 0x900, false), b.s->End(true);
	const std::string c = b.Counts(2);
	Check(c.find("\"agree\":2") != std::string::npos && c.find("\"opened\":2,") != std::string::npos, "two calls");
}

PICTURE_TEST(LedgerRenumbered) { // A call that got a number twice: said, since a call that nobody opened looks like that.
	Beside b;
	b.s->Call(true), b.s->Named(1), b.s->Named(1), b.s->Named(2), b.s->End(true);
	Check(b.Counts(0).find("\"renumbered\":1") != std::string::npos, "renumbered");
}

PICTURE_TEST(LedgerRunByKyty) { // A buffer that Kyty's own command processor runs: not the same as one that never ran.
	Beside b;
	b.Frame(1, A, 5);
	b.s->Call(true), b.s->Named(6), b.Draw(B), b.s->End(false); // refused ...
	b.s->Lost();                                              // ... and run elsewhere
	b.s->Reserve(Ctx(3), 3, C);
	b.Draw(C), b.s->Flip(Ctx(3)), b.s->End(true);
	Check(!b.Show(1, A, 5), "the flip before it keeps its frame");
	Check(b.Show(3, C, 6) && b.Has("\"ledger\":0,\"frame\":0,\"again\":0,\"none\":\"lost\""), "what is drawn after it has none, which is told");
	Check(b.Counts(2).find("\"lost\":1,\"not_finished\":0},") != std::string::npos, "not the frame before it");
}

PICTURE_TEST(LedgerNativePath) { // The native path: the scan has seen every draw of the buffer before the translator walks what lies between the stretches.
	Beside         b;
	const uint64_t to_a[8] = {A}, to_b[8] = {B}, elsewhere[8] = {0x7000000};
	Check(b.s->CopySawAll(), "nothing ran as written yet");
	b.s->Reserve(Ctx(1), 1, A), b.s->Reserve(Ctx(2), 2, B);
	b.s->ScanBegins();
	b.s->ScanDraw(0x100, 0, to_a);
	b.s->ScanDraw(0x110, 0, elsewhere);
	b.s->ScanDraw(0x140, 0, to_a); // cut: the translator walks it
	b.s->ScanDraw(0x200, 0, to_b); // (behind the next call)
	b.s->ScanDraw(0x100, 1, to_a); // the first stretch called again
	b.s->RunsAsWritten();
	Check(b.s->FromScan() && !b.s->CopySawAll(), "the draws are the scan's");
	// The translator: call, stretch, the cut draw, flip, call, stretch, flip, the first stretch again.
	b.s->Call(true), b.s->Named(20);
	b.s->Span(0x100, 0x40);
	b.s->Cut(0x140), b.Draw(A);
	b.s->Cut(0x150), b.Draw(B); // (a draw the scan did not note: masked off, where the translator's copy does not know it)
	b.s->Flip(Ctx(1));
	b.s->Call(true), b.s->Named(21);
	b.s->Span(0x200, 0x100), b.s->Flip(Ctx(2));
	b.s->Span(0x100, 0x40);
	b.s->End(true);
	Check(!b.Show(1, A, 20) && !b.Show(2, B, 21), "each draw counts where it runs");
	const std::string c = b.Counts(2);
	Check(c.find("\"agree\":2") != std::string::npos && c.find("\"scan_missed\":0,\"scan_unplaced\":0") != std::string::npos, "all placed");
}

PICTURE_TEST(LedgerIbTwice) { // One IB with a single draw, called before and after a flip: a draw of its own each time.
	Beside         b;
	const uint64_t to_a[8] = {A};
	b.s->Reserve(Ctx(1), 1, A), b.s->Reserve(Ctx(2), 2, A);
	b.s->ScanBegins();
	b.s->ScanDraw(0x100, 7, to_a), b.s->ScanDraw(0x100, 8, to_a);
	b.s->RunsAsWritten();
	b.s->Call(true), b.s->Named(1), b.s->Span(0x100, 0x40), b.s->Flip(Ctx(1));
	b.s->Call(true), b.s->Named(2), b.s->Span(0x100, 0x40), b.s->Flip(Ctx(2));
	b.s->End(true);
	Check(!b.Show(1, A, 1) && !b.Show(2, A, 2) && b.Counts(2).find("\"agree\":2") != std::string::npos, "each run its own");
}

PICTURE_TEST(LedgerNotesBound) { // More draws than the table holds, and draws the translator never came to: both are said. A buffer that went whole says nothing.
	Beside         b;
	const uint64_t to_a[8] = {A};
	b.s->ScanBegins();
	for (uint64_t i = 0; i < FrameLedgerShadow::kNotes + 5; i++) b.s->ScanDraw(0x1000 + 4 * i, 0, to_a);
	b.s->RunsAsWritten(), b.s->Span(0x1000, 4 * (FrameLedgerShadow::kNotes - 3)), b.s->End(true);
	b.s->ScanBegins();
	b.s->ScanDraw(0x100, 0, to_a), b.s->End(true);
	Check(b.Counts(0).find("\"scan_missed\":5,\"scan_unplaced\":3") != std::string::npos, "missed and unplaced");
}

PICTURE_TEST(LedgerWriteSpans) { // A copy that begins before a buffer and one that spans two; only an address in one is covered.
	Ledger        l;
	const FrameId f = l.Open();
	Check(l.Write(A - 16, 32) && !l.Write(A - 16, 16) && !l.Write(A, 0) && !l.Write(A + 16, 0) && l.Write(B + kBytes - 1, C - B), "every buffer it touches");
	Check(l.Covers(A) && !l.Covers(A + kBytes), "covered");
	l.Flip(F(1), A), l.Flip(F(2), B), l.Flip(F(3), C), l.Commit();
	Check(Is(l.Take(F(1), true), f) && Is(l.Take(F(2), true), f, true) && Is(l.Take(F(3), true), f, true), "written by it");
}

PICTURE_TEST(LedgerUsualOrder) { // The usual order: upscale, compose, flip; three buffers; the GPU's word comes later than the next frames' commands.
	Ledger        l;
	const FrameId f1 = l.Open();
	Check(l.Write(A + 64) && !l.Write(0x5000000), "a write is in a display buffer or not");
	l.Write(A), l.Flip(F(1), A), l.Commit();
	const FrameId f2 = l.Open();
	l.Write(B), l.Flip(F(2), B), l.Commit();
	const FrameId f3 = l.Open();
	l.Write(C), l.Flip(F(3), C), l.Commit();
	Check(Is(l.Take(F(1), true), f1) && Is(l.Take(F(2), true), f2) && Is(l.Take(F(3), true), f3), "each flip its own frame");
	const auto c = l.Count();
	Check(c.opened == 3 && c.shown == 3 && c.skipped == 0 && c.mixed == 0 && c.refused == 0, "counted");
}

PICTURE_TEST(LedgerFlipAfterNextCall) { // The flip follows the next frame's upscale call (the buffer was composed before it).
	Ledger        l;
	const FrameId f1 = l.Open();
	l.Write(A);
	const FrameId f2 = l.Open();
	l.Flip(F(1), A), l.Write(B);
	l.Open(), l.Flip(F(2), B), l.Commit();
	Check(Is(l.Take(F(1), true), f1) && Is(l.Take(F(2), true), f2), "the frame of the last write, not the last call");
}

PICTURE_TEST(LedgerSeveralCalls) { // Several calls before the write (a second view): the last one before it.
	Ledger l;
	l.Open();
	const FrameId f2 = l.Open();
	l.Write(A), l.Flip(F(1), A), l.Commit();
	Check(Is(l.Take(F(1), true), f2) && l.Count().skipped == 1, "the last call before the write");
}

PICTURE_TEST(LedgerMixed) { // Drawn under one frame, drawn over under the next (a HUD that comes late): the last write counts, and it is noted.
	Ledger l;
	l.Open(), l.Write(A);
	const FrameId f2 = l.Open();
	l.Write(A), l.Flip(F(1), A), l.Commit();
	Check(Is(l.Take(F(1), true), f2) && l.Count().mixed == 1, "two frames in one buffer are noted");
}

PICTURE_TEST(LedgerShownAgain) { // A buffer shown twice; a menu that draws without an upscale call; an old buffer shown again after another.
	Ledger        l;
	const FrameId f1 = l.Open();
	l.Write(A), l.Flip(F(1), A), l.Flip(F(2), A), l.Commit();
	Check(Is(l.Take(F(1), true), f1) && Is(l.Take(F(2), true), f1, true), "shown again");
	l.Write(B), l.Flip(F(3), B), l.Commit();
	Check(Is(l.Take(F(3), true), f1, true), "drawn anew without a new call: the same frame again");
	l.Flip(F(4), A), l.Commit();
	Check(Is(l.Take(F(4), true), NoFrame::UnseenWriter), "an old buffer that nobody was seen to write");
}

PICTURE_TEST(LedgerOverlappingBuffers) { // A large buffer over a small one: a flip shows the one it names, a write counts for each it touches.
	FrameLedger l;
	l.AddSurface(A, 32 * kBytes), l.AddSurface(A + 16 * kBytes, kBytes);
	const uint64_t small = A + 16 * kBytes;
	const auto     f1    = l.Open();
	l.Write(small), l.Flip(F(1), small);
	const auto f2 = l.Open();
	l.Write(A), l.Flip(F(2), small), l.Flip(F(3), A), l.Commit();
	Check(Is(l.Take(F(1), true), f1) && Is(l.Take(F(2), true), f1, true), "the small one keeps its frame");
	Check(Is(l.Take(F(3), true), f2), "the large one has the new");
}

PICTURE_TEST(LedgerBufferChanges) { // The newest size counts, a buffer registered again is a new one, and nobody has to record for the table to stay small.
	FrameLedger l;
	l.AddSurface(A, 4 * kBytes), l.AddSurface(A, kBytes), l.RemoveSurface(A);
	Check(l.Covers(A) && !l.Covers(A + kBytes), "smaller");
	l.AddSurface(A, 2 * kBytes), l.RemoveSurface(A);
	const auto f = l.Open();
	Check(l.Write(A + kBytes), "larger");
	l.Commit();
	for (int i = 0; i < 1000; i++) l.AddSurface(B, kBytes), l.RemoveSurface(B);
	l.Flip(F(1), A), l.Commit();
	Check(Is(l.Take(F(1), true), f), "another buffer's changes leave it its frame");
	l.Write(A), l.Commit();
	l.RemoveSurface(A), l.AddSurface(A, kBytes);
	l.Flip(F(2), A), l.Commit();
	Check(Is(l.Take(F(2), true), NoFrame::UnseenWriter), "the same base, and not the same buffer");
	l.AddSurface(0, kBytes), l.AddSurface(B, 0), l.RemoveSurface(C);
	Check(l.Count().refused == 3 && l.Surfaces().size() == 1, "calls that make no sense");
}

PICTURE_TEST(LedgerNoAnswer) { // Before the first call; a flip that did not come from the ring; no proof from the GPU.
	Ledger l;
	l.Write(A), l.Flip(F(1), A), l.Commit();
	Check(Is(l.Take(F(1), true), NoFrame::NoCall), "a picture before any upscale call");
	Check(Is(l.Take(F(9), true), NoFrame::Lost), "a flip that was not recorded");
	l.Open(), l.Write(B), l.Flip(F(2), B), l.Commit();
	Check(Is(l.Take(F(2), false), NoFrame::NotFinished), "no proof, no frame");
	Check(std::string(Name(NoFrame::NoCall)) == "no_call", "a name");
}

PICTURE_TEST(LedgerAbandon) { // A part that is thrown away and recorded anew leaves nothing behind but unused ids.
	Ledger        l;
	const FrameId f1 = l.Open();
	l.Write(A), l.Commit();
	l.Open(), l.Write(A), l.Flip(F(1), A), l.Abandon();
	Check(l.Current() == f1, "as before the part");
	Check(Is(l.Take(F(1), true), NoFrame::Lost), "its flip was never recorded");
	const FrameId f3 = l.Open();
	Check(static_cast<uint64_t>(f3) == 3, "an id is not given twice");
	l.Write(B), l.Flip(F(2), A), l.Flip(F(3), B), l.Commit();
	Check(Is(l.Take(F(2), true), f1) && Is(l.Take(F(3), true), f3), "the kept write counts");
	Check(l.Count().opened == 2, "an abandoned call is not counted");
}

PICTURE_TEST(LedgerLost) { // Commands that nobody recorded ran in between: nothing known before them is known after them, until the next call.
	Ledger        l;
	const FrameId f1 = l.Open();
	l.Write(A), l.Flip(F(1), A), l.Write(B), l.Commit();
	l.Lost();
	l.Flip(F(2), B), l.Flip(F(3), A);
	Check(l.Write(C), "a write is a write");
	l.Flip(F(4), C), l.Commit();
	const FrameId f2 = l.Open();
	l.Write(A), l.Flip(F(5), A), l.Flip(F(6), B), l.Commit();
	Check(Is(l.Take(F(1), true), f1), "what was recorded before stays");
	Check(Is(l.Take(F(2), true), NoFrame::Lost) && Is(l.Take(F(3), true), NoFrame::Lost), "written or shown before it");
	Check(Is(l.Take(F(4), true), NoFrame::Lost), "written after it: by which frame is not known");
	Check(Is(l.Take(F(5), true), f2) && Is(l.Take(F(6), true), NoFrame::UnseenWriter), "known again from the next call on");
	l.Open(), l.Write(B), l.Lost(), l.Abandon();
	l.Write(B), l.Flip(F(7), B), l.Commit();
	Check(Is(l.Take(F(7), true), NoFrame::Lost) && l.Count().lost == 2, "not taken back with a part");
}

PICTURE_TEST(LedgerFlipTable) { // Flips nobody took end with the next one taken; the table has a bound; a buffer submitted twice is one flip.
	Ledger l;
	for (uint64_t i = 1; i <= 40; i++) l.Open(), l.Write(A), l.Flip(F(i), A), l.Flip(F(i), A), l.Commit();
	Check(l.Count().refused == 8, "the oldest go when nobody takes them");
	Check(Is(l.Take(F(5), true), NoFrame::Lost) && Is(l.Take(F(39), true), static_cast<FrameId>(39)), "the newer are there");
	Check(Is(l.Take(F(38), true), NoFrame::Lost) && Is(l.Take(F(40), true), static_cast<FrameId>(40)), "in their order");
}

PICTURE_TEST(LedgerRegistration) { // Registration: one base under two indices; removed; registered anew it shows nothing old. Not taken back by Abandon.
	Ledger l;
	l.AddSurface(A, kBytes);
	l.RemoveSurface(A);
	l.Open();
	Check(l.Write(A), "the second index still has it");
	l.Commit();
	l.RemoveSurface(A);
	Check(!l.Write(A), "gone with the last");
	l.Abandon();
	Check(!l.Write(A), "also after a part that was thrown away");
	l.AddSurface(A, kBytes);
	l.Flip(F(1), A), l.Commit();
	Check(Is(l.Take(F(1), true), NoFrame::UnseenWriter), "a new buffer shows nothing of the old");
	l.RemoveSurface(0x7000000), l.AddSurface(0, kBytes);
	Check(l.Count().refused == 2, "a wrong call is counted and harms nothing");
}

PICTURE_TEST(LedgerThreads) { // The three threads at once: every flip gets the frame it was recorded with.
	Ledger            l;
	constexpr int     n = 20000;
	std::atomic<int>  recorded {0}, taken {0};
	std::vector<Shown> seen(n + 1);
	std::thread       record([&] {
            const uint64_t buffers[] = {A, B, C};
            for (int i = 1; i <= n; i++) {
                while (i - taken.load() > 16) std::this_thread::yield(); // (as VideoOut's queue holds the game back)
                l.Open(), l.Write(buffers[i % 3]);
                if (i % 7 == 0) l.Abandon(), l.Open(), l.Write(buffers[i % 3]);
                l.Flip(F(static_cast<uint64_t>(i)), buffers[i % 3]), l.Commit();
                recorded.store(i);
            }
        });
	std::thread       mark([&] {
            for (int i = 1; i <= n; i++) {
                while (recorded.load() < i) std::this_thread::yield();
                seen[static_cast<size_t>(i)] = l.Take(F(static_cast<uint64_t>(i)), true);
                taken.store(i);
            }
        });
	std::thread       game([&] {
            for (int i = 0; i < 2000; i++) l.AddSurface(0x9000000, kBytes), l.RemoveSurface(0x9000000);
        });
	record.join(), mark.join(), game.join();
	uint64_t last = 0, lost = 0;
	bool     rising = true;
	for (int i = 1; i <= n; i++) {
		const auto* p = std::get_if<FrameId>(&seen[static_cast<size_t>(i)].frame);
		if (p == nullptr) {
			lost++;
			continue;
		}
		rising = rising && static_cast<uint64_t>(*p) > last;
		last   = static_cast<uint64_t>(*p);
	}
	Check(rising, "rising frames");
	Check(lost == 0 && l.Count().refused == 0 && l.Count().shown == n, "none lost");
}
