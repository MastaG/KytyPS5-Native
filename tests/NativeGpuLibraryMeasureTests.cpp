// The parts of KYTY_QSSR_MEASURE that need no library (libraryMeasure.h), and where the translator puts the clocks (nativePm4.cpp). All words and
// addresses are made up.
#include "graphics/native_gpu/libraryMeasure.h"
#include "graphics/native_gpu/nativePassCapture.h"
#include "graphics/native_gpu/nativePm4.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

// What nativePm4.cpp calls in the emulator and these tests have no use for (as tests/NativeGpuPm4TranslatorTests.cpp).
namespace NativePassCapture {
bool Active() { return false; }
void Submit(const Pass&) {}
} // namespace NativePassCapture
namespace Libs::Graphics::NativeGpu {
bool CmdTrapOn() { return false; }
void CmdTrapNote(uint64_t /*va*/, uint64_t /*bytes*/) {}
bool WwatchOn() { return false; }
bool WwatchArmed() { return false; }
void WwatchArm(uint64_t /*x*/) {}
void WwatchGpuWrite(uint64_t /*addr*/, uint64_t /*bytes*/, uint64_t /*value*/, bool /*compute*/, bool /*gpu*/) {}
} // namespace Libs::Graphics::NativeGpu

using namespace Libs::Graphics::NativeGpu;

namespace {

using Words = std::vector<uint32_t>;
using Put   = LibraryWalk::Put;

constexpr uint64_t kStamps = 0x400000001000ull, kFence = 0x2000001000ull, kShadow = 0x400000800000ull;

void Check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "NativeGpuLibraryMeasureTests: failed: %s\n", message);
		std::abort();
	}
}

uint32_t Pkt(uint32_t op, uint32_t body) { return (3u << 30u) | ((body - 1u) << 16u) | (op << 8u); }
Words    Cat(std::initializer_list<Words> parts) {
	Words all;
	for (const Words& p: parts) all.insert(all.end(), p.begin(), p.end());
	return all;
}
Words Sh(uint32_t reg, uint32_t value) { return {Pkt(0x76, 2), reg, value}; }
Words Nop(uint32_t body) {
	Words w(body + 1u, 0u);
	w[0] = Pkt(0x10, body);
	return w;
}
Words DispatchDirect() { return {Pkt(0x15, 4), 8, 8, 1, 0x41}; }

void TestKinds() {
	static const uint32_t table[] = {0x20c, 1, 0x20d, 2, 0x9000, 3};
	const auto            at      = reinterpret_cast<uint64_t>(table);
	const Words           words   = Cat({Nop(3), Sh(0x240, 7), {Pkt(0x76, 3), 0x240, 8, 9}, {Pkt(0x69, 2), 0x10, 1}, {Pkt(0x79, 2), 0x242, 4},
	                                     {Pkt(0x63, 4), static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32u), 0x80000000u, 3}, DispatchDirect(),
	                                     {Pkt(0x10, 1) | (0x18u << 2u), 0}, {0x80000000u}, Nop(9)});
	CommandKinds         k;
	const CommandStretch s = ScanCommands(words, &k);
	Check(s.ok && s.first == 4 && s.last == words.size() - 11, "the stretch goes from the first command to the last, without the NOPs around");
	Check(k.ops[0x76] == 2 && k.ops[0x63] == 1 && k.ops[0x15] == 1 && k.ops[0x10] == 2 && k.markers[0x18] == 1, "each packet is counted under its kind");
	Check(RegisterList(k.sh) == " 0x20c-0x20d 0x240-0x241" && RegisterList(k.context) == " 0x10" && RegisterList(k.uconfig) == " 0x242" && k.other == 1,
	      "the registers of packets and tables, once each");
	Check(!ScanCommands({words.data(), 6}).ok, "words that end inside a packet");
	Check(!ScanCommands(Words {0u, 0u}).ok, "words that are no commands");
	const Words held = {Pkt(0x22, 4), 0, 0, 0, 3};
	Check(!ScanCommands(held).ok && ScanCommands(Cat({held, Sh(1, 2)})).ok, "a COND_EXEC whose range goes on behind the words");
	const Words tail = Cat({{Pkt(0x22, 4), 0, 0, 0, 6}, Sh(1, 2), Nop(2)});
	Check(ScanCommands(tail).last == tail.size(), "the end of a COND_EXEC's range belongs to the commands");
	Check(ScanCommands({}).ok && ScanCommands({}).last == 0, "nothing");
}

void TestNames() {
	Check(ExportOf("AbCdEfGhIjK[PsmlMfsr2b_v1][PsmlMfsr2b_v1.1][Func]", "PsmlMfsr2b") == "AbCdEfGhIjK", "an export of the module");
	Check(ExportOf("AbCdEfGhIjK[PsmlMfsr2b_internal_v1][PsmlMfsr2b_v1.1][Func]", "PsmlMfsr2b") == "AbCdEfGhIjK", "one of its other library");
	Check(ExportOf("AbCdEfGhIjK[PsmlMfsr2b_v1][PsmlMfsr2bx_v1.1][Func]", "PsmlMfsr2b").empty() && ExportOf("AbCdEfGhIjK[Psml_v1][Psml_v1.1][Func]", "PsmlMfsr2b").empty() &&
	          ExportOf("", "PsmlMfsr2b").empty() && ExportOf("AbCdEfGhIjK", "PsmlMfsr2b").empty(),
	      "another module's, and no name");
}

void TestCallWords() {
	static uint32_t       memory[64];
	const uint32_t* const m  = memory;
	const auto            is = [](std::span<const uint32_t> w, const uint32_t* from, size_t n) { return w.size() == n && (n == 0 || w.data() == from); };
	Check(is(CallWords(m, m + 4, m + 20, 16), m + 4, 16) && is(CallWords(m, m, m + 20, 16), m, 20), "from the cursor before the call");
	Check(is(CallWords(m + 32, m + 4, m + 52, 16), m + 36, 16), "in another piece of memory: what a call fills");
	Check(is(CallWords(m + 32, m + 4, m + 40, 16), nullptr, 0), "less than that in it: not to be told");
	Check(is(CallWords(m, m + 20, m + 20, 16), m + 4, 16) && is(CallWords(m, m + 8, m + 8, 16), nullptr, 0), "a cursor that did not move");
	Check(is(CallWords(nullptr, nullptr, nullptr, 16), nullptr, 0) && is(CallWords(m, nullptr, nullptr, 16), nullptr, 0), "no memory");
}

void TestWindow() {
	static TimeWindow w;
	Check(w.Take().n == 0, "an empty window");
	for (uint32_t i = 100; i > 0; i--) w.Add(static_cast<float>(i));
	const auto f = w.Take();
	Check(f.n == 100 && f.p5 == 5 && f.median == 50 && f.p95 == 95 && f.max == 100 && f.left_out == 0, "the nearest ranks");
	w.Add(3);
	const auto one = w.Take();
	Check(one.n == 1 && one.p5 == 3 && one.median == 3 && one.p95 == 3 && one.max == 3, "Take empties the window; one time is every rank");
	for (uint32_t i = 0; i < TimeWindow::kRoom + 5; i++) w.Add(i < TimeWindow::kRoom ? 1.0f : 9.0f);
	const auto full = w.Take();
	Check(full.n == TimeWindow::kRoom + 5 && full.left_out == 5 && full.p95 == 1 && full.max == 9, "a full window says what it left out");
}

uint32_t Reads(LibraryRanges& r, volatile uint64_t* clocks, double now, float* last = nullptr) {
	uint32_t n = 0;
	r.Read(clocks, now, [&](float ms) {
		n++;
		if (last != nullptr) *last = ms;
	});
	return n;
}

void TestRanges() {
	static LibraryRanges r;
	uint64_t             clocks[2 * LibraryRanges::kSlots] {};
	Check(!r.On(), "off until it has its memory");
	r.Start(kStamps);
	r.Note(0x1000, 0x2000, 1.0);
	Check(r.On() && r.In(0x1ff0, 0x100) && !r.In(0x2000, 0x100) && !r.In(0xf00, 0x100), "the memory it is in");
	{
		LibraryWalk w(r);
		auto        s = w.At(0x800, 0x3000, 1);
		Check(s.put == Put::Nothing && s.stop == 0x1000, "up to its first command");
		s = w.At(0x1000, 0x3000, 1);
		Check(s.put == Put::Start && s.stamp == kStamps, "the first clock");
		s = w.At(0x1000, 0x1800, 1);
		Check(s.put == Put::Nothing && s.stop == 0x1800, "its commands");
		Check(w.At(0x9000, 0x9100, 1).put == Put::Nothing && w.Open(), "a buffer it calls does not end it");
		Check(w.At(0x1800, 0x3000, 1).stop == 0x2000, "up to its last command");
		s = w.At(0x2000, 0x3000, 1);
		Check(s.put == Put::End && s.stamp == kStamps + 8, "the second clock");
		Check(w.At(0x2000, 0x3000, 1).stop == 0x3000 && !w.Open(), "and on");
	} // (refused: not accepted)
	const auto through = [&](size_t part_at_end) {
		LibraryWalk w(r);
		Check(w.At(0x1000, 0x2000, 1).put == Put::Start, "met again after a refusal");
		(void)w.At(0x1000, 0x2000, 1);
		const Put put = w.At(~0ull, ~0ull, part_at_end).put;
		w.Accept();
		return put;
	};
	Check(through(1) == Put::End && !r.In(0x1000, 0x1000), "taken once");
	Check(Reads(r, clocks, 1.1) == 0, "the GPU is not there yet");
	clocks[0] = 1000;
	clocks[1] = 251000;
	float ms  = 0;
	Check(Reads(r, clocks, 1.2, &ms) == 1 && ms == 2.5f && clocks[1] == 0, "2.5 ms of a 100 MHz clock");
	r.Note(0x1000, 0x2000, 2.0);
	Check(through(2) == Put::Nothing && r.TakeLost(LibraryRanges::Split) == 1, "its commands in two parts of a submission: no time");
	r.Note(0x1000, 0x2000, 3.0);
	{
		LibraryWalk w(r);
		Check(w.At(0x1800, 0x3000, 1).put == Put::Nothing, "begun in another buffer");
		w.Accept();
		Check(r.TakeLost(LibraryRanges::Split) == 1 && !r.In(0x1000, 0x1000), "no time either");
	}
	r.Note(0x1000, 0x2000, 4.0);
	{
		LibraryWalk w(r);
		w.Leave(0x1000, LibraryRanges::Conditional);
		Check(w.At(0x1000, 0x2000, 1).put == Put::Nothing, "left out");
		w.Accept();
		Check(r.TakeLost(LibraryRanges::Conditional) == 1, "with its reason");
	}
	r.Note(0x1000, 0x2000, 5.0);
	r.Note(0x1800, 0x2800, 5.0);
	Check(r.TakeLost(LibraryRanges::Unseen) == 1 && r.In(0x2400, 8), "memory that is written again");
	Check(Reads(r, clocks, 5.0 + LibraryRanges::kLife + 0.1) == 0 && r.TakeLost(LibraryRanges::Unseen) == 1 && !r.In(0x1000, 0x2000), "one that nobody runs is given up");
	for (uint64_t i = 0; i <= LibraryRanges::kSlots; i++) r.Note(0x10000 * (i + 1), 0x10000 * (i + 1) + 0x100, 9.0);
	Check(r.TakeLost(LibraryRanges::NoRoom) == 1, "bounded");
}

// One whose clocks come after it was given up: its place is not used again before that, and the others go on.
void TestLate() {
	constexpr uint32_t   n = LibraryRanges::kSlots;
	static LibraryRanges r;
	uint64_t             clocks[2 * n] {};
	r.Start(kStamps);
	const auto take = [&](uint64_t at, double now) { // the place it got, n: none
		r.Note(at, at + 0x100, now);
		LibraryWalk w(r);
		const auto  s = w.At(at, at + 0x100, 1);
		if (s.put != Put::Start) return n;
		(void)w.At(at, at + 0x100, 1);
		Check(w.At(at + 0x100, at + 0x200, 1).put == Put::End, "ended");
		w.Accept();
		return static_cast<uint32_t>((s.stamp - kStamps) / 16u);
	};
	Check(take(0x1000, 1.0) == 0, "the first place");
	double now = 1.0 + LibraryRanges::kLife + 0.1;
	Check(Reads(r, clocks, now) == 0 && r.TakeLost(LibraryRanges::Unfinished) == 1, "given up");
	for (uint32_t i = 0; i < 2 * n; i++) { // twice round
		const uint32_t place = take(0x1000, now);
		Check(place != 0 && place < n, "the others are used, that one is passed over");
		clocks[2 * place]     = 1000;
		clocks[2 * place + 1] = 2000;
		Check(Reads(r, clocks, now) == 1, "and give their times");
	}
	clocks[0] = 5000;
	clocks[1] = 900000;
	Check(Reads(r, clocks, now) == 0 && clocks[0] == 0 && clocks[1] == 0 && r.TakeLost(LibraryRanges::Unfinished) == 0, "the late clocks are nobody's time");
	bool again = false;
	for (uint32_t i = 0; i < n; i++) again |= take(0x1000 * (i + 1), now) == 0;
	Check(again, "then the place is used again");
	Check(r.TakeLost(LibraryRanges::NoRoom) == 0, "none was without a place");
	now += LibraryRanges::kLife + 0.1;
	Check(Reads(r, clocks, now) == 0 && r.TakeLost(LibraryRanges::Unfinished) == n && take(0x1000, now) == n && r.TakeLost(LibraryRanges::NoRoom) == 1, "all of them wait");
	(void)Reads(r, clocks, now + LibraryRanges::kLate);
	Check(take(0x1000, now + LibraryRanges::kLate) < n, "but not for ever");
}

struct Oracle: LabelOracle {
	bool GpuWritable(uint64_t) override { return true; }
	Plan PlanWait(const WaitCond&) override { return Plan::Split; }
};

// Where the clock that goes to `stamp` is in the translated words, ib.size() without one.
size_t ClockAt(const Words& ib, uint64_t stamp) {
	for (size_t i = 0; i + 8 <= ib.size(); i++) {
		if (ib[i] == Pkt(0x49, 7) && (ib[i + 2] >> 29u) == 3u && ib[i + 3] == static_cast<uint32_t>(stamp) && ib[i + 4] == static_cast<uint32_t>(stamp >> 32u)) return i;
	}
	return ib.size();
}
size_t Find(const Words& ib, const Words& what, size_t from = 0) {
	return static_cast<size_t>(std::search(ib.begin() + static_cast<std::ptrdiff_t>(from), ib.end(), what.begin(), what.end()) - ib.begin());
}
// (the head of an IB2 with the cache policy of a passthrough's span)
Words Ib2(uint64_t va, size_t dwords) {
	return {Pkt(0x3F, 3), static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32u), static_cast<uint32_t>(dwords) | (1u << 23u) | (3u << 28u)};
}

// The title's commands, the library's, the title's again; `direct` runs them from the title's memory, else the translator walks them.
Words Translate(const Words& before, bool direct, uint32_t* slot) {
	static uint32_t next = 0;
	const Words     lib = Cat({Sh(0x240, 0x1111), DispatchDirect()}), after = Sh(0x241, 0x2222);
	static Words    all;
	all            = Cat({before, lib, Nop(6), after});
	const auto va  = reinterpret_cast<uint64_t>(all.data());
	const auto lib_at = va + 4ull * before.size();
	g_library_ranges.Note(lib_at, lib_at + 4ull * lib.size(), 1.0);
	*slot = next++ % LibraryRanges::kSlots;
	Pm4Translator t;
	Oracle        o;
	t.SetNativeLabels(&o, 0x400000fff410ull);
	t.SetFenceAddress(kFence);
	if (direct) { // (as on the board: registers shadowed, off round every wait)
		t.SetCpShadow(kShadow, CpShadowMode::Load);
		t.SetCpShadowWaitOff(true);
		SetCpShadowValidation(kShadow);
		t.SetDirectSpans({{0u, static_cast<uint32_t>(all.size()), va}}, {}, {}, {});
	} else {
		t.SetSource({SourcePiece {0, static_cast<uint32_t>(all.size()), va}});
	}
	const auto r = t.Translate(direct ? Words {} : all);
	Check(r.ok && r.direct_refused == DirectRefusal::None, "translated");
	Check(ValidateNativeIb(r.ib, false, nullptr, NativeIbKind::Gfx), "every packet is in a form that runs on the board");
	SetCpShadowValidation(0);
	if (const size_t start = ClockAt(r.ib, kStamps + 16ull * *slot); direct && start < r.ib.size()) {
		const size_t end = ClockAt(r.ib, kStamps + 16ull * *slot + 8u);
		Check(Find(r.ib, Ib2(va, before.size())) < start && Find(r.ib, Ib2(lib_at, lib.size()), start) < end &&
		          Find(r.ib, Ib2(lib_at + 4ull * lib.size(), all.size() - before.size() - lib.size()), end) < r.ib.size(),
		      "the span runs in three parts, the library's between the clocks");
	} else if (direct) {
		Check(Find(r.ib, Ib2(va, all.size())) < r.ib.size(), "a span without clocks runs whole");
	}
	return r.ib;
}

// The GPU finishes all that it was given, and their places are free again. How many gave a time.
uint32_t Finish() {
	uint64_t clocks[2 * LibraryRanges::kSlots];
	std::fill(std::begin(clocks), std::end(clocks), 1000u);
	return Reads(g_library_ranges, clocks, 1.0);
}

enum class Way { Span, Walk, WalkRuns }; // from the title's memory, packet by packet, and that with the stretches that stay as written called there

// Translates `parts`, of which those at `measured` are the library's. True: each of them has its two clocks, in order, a CS_PARTIAL_FLUSH before each.
bool Clocked(std::initializer_list<Words> parts, std::initializer_list<size_t> measured, Way way, bool fence = true, const uint64_t* label = nullptr, size_t wait_at = 0) {
	static Words all; // (its memory is what the clocks go by)
	all           = Cat(parts);
	const auto va = reinterpret_cast<uint64_t>(all.data());
	for (const size_t m: measured) {
		uint64_t from = va;
		for (size_t i = 0; i < m; i++) from += 4ull * parts.begin()[i].size();
		g_library_ranges.Note(from, from + 4ull * parts.begin()[m].size(), 1.0);
	}
	const auto    size = static_cast<uint32_t>(all.size());
	Pm4Translator t;
	Oracle        o;
	t.SetNativeLabels(&o, 0x400000fff410ull);
	if (fence) t.SetFenceAddress(kFence);
	if (way == Way::Span) {
		t.SetCpShadow(kShadow, CpShadowMode::Load);
		t.SetCpShadowWaitOff(true);
		SetCpShadowValidation(kShadow);
		std::vector<DirectWait> waits;
		if (label != nullptr) waits.push_back({va + 4ull * wait_at, 7u, true, false, WaitCond {reinterpret_cast<uint64_t>(label), 1, 0xffffffffull, 3, false, false}});
		t.SetDirectSpans({{0u, size, va, 0u, static_cast<uint32_t>(waits.size())}}, {}, waits, {});
	} else {
		t.SetSource({SourcePiece {0, size, va}});
		if (way == Way::WalkRuns) t.SetDirectRuns(4);
	}
	const auto r = t.Translate(way == Way::Span ? Words {} : all);
	Check(r.ok && r.direct_refused == DirectRefusal::None, "translated");
	Check(ValidateNativeIb(r.ib, false, nullptr, NativeIbKind::Gfx), "every packet is in a form that runs on the board");
	SetCpShadowValidation(0);
	const uint32_t times = Finish();
	const Words flush = {Pkt(0x46, 1), 0x407u};
	size_t      n = 0, at = 0;
	for (; n < 2 * measured.size(); n++) { // the clocks in the order of the stream: first and second of each
		size_t clock = r.ib.size();
		for (uint32_t s = 0; s < LibraryRanges::kSlots; s++) clock = std::min(clock, at + ClockAt({r.ib.begin() + static_cast<std::ptrdiff_t>(at), r.ib.end()}, kStamps + 16ull * s + 8u * (n % 2u)));
		if (clock >= r.ib.size()) return false;
		Check(Find(r.ib, flush, at) < clock, "compute work is waited for before each clock");
		at = clock + 8;
	}
	Check(times == measured.size(), "a time for each");
	return true;
}

void TestPlaces() {
	(void)Finish(); // (what the tests before left)
	const Words title = Cat({Sh(0x242, 0x3333), DispatchDirect()}), lib = Cat({Sh(0x240, 0x1111), DispatchDirect()});
	for (const Way way: {Way::Span, Way::Walk, Way::WalkRuns}) {
		Check(Clocked({lib, title}, {0}, way), "at the buffer's beginning");
		Check(Clocked({title, lib}, {1}, way), "at its end");
		Check(Clocked({lib}, {0}, way), "the whole of it");
		Check(Clocked({title, lib, title, lib, title}, {1, 3}, way), "two of them");
		Check(Clocked({lib, lib}, {0, 1}, way), "two without anything between them");
	}
	for (const auto why: {LibraryRanges::Split, LibraryRanges::NoRoom, LibraryRanges::Conditional, LibraryRanges::Unseen}) Check(g_library_ranges.TakeLost(why) == 0, "each has its time");
	Check(!Clocked({title, lib, title}, {1}, Way::Span, false) && !Clocked({title, lib, title}, {1}, Way::Walk, false) && g_library_ranges.TakeLost(LibraryRanges::NoBarrier) == 2,
	      "no fence address: no clocks, and the reason");
	// A wait among the library's commands: in a span it stays in the stream, first, amid and last.
	static const uint64_t label = 0;
	const auto            at    = reinterpret_cast<uint64_t>(&label);
	const Words           wait  = {Pkt(0x3C, 6), 0x13u, static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32u), 1u, 0xffffffffu, 4u};
	Check(Clocked({title, Cat({wait, lib}), title}, {1}, Way::Span, true, &label, title.size()), "a wait first");
	Check(Clocked({title, Cat({lib, wait, lib}), title}, {1}, Way::Span, true, &label, title.size() + lib.size()), "a wait amid");
	Check(Clocked({title, Cat({lib, wait}), title}, {1}, Way::Span, true, &label, title.size() + lib.size()), "a wait last");
	Check(Clocked({title, Cat({lib, wait})}, {1}, Way::Span, true, &label, title.size() + lib.size()), "a wait last in the buffer");
	// The walk cuts the submission at a wait that the CPU has to hold: no time.
	Check(!Clocked({title, Cat({lib, wait, lib}), title}, {1}, Way::Walk) && g_library_ranges.TakeLost(LibraryRanges::Split) == 1, "its commands in two parts of a submission");
}

void TestTranslator() {
	uint32_t    slot   = 0;
	const Words before = Cat({Sh(0x242, 0x3333), DispatchDirect()});
	g_library_ranges.Start(kStamps);
	for (const bool direct: {true, false}) {
		const Words  ib    = Translate(before, direct, &slot);
		const size_t start = ClockAt(ib, kStamps + 16ull * slot), end = ClockAt(ib, kStamps + 16ull * slot + 8u);
		const size_t wait  = Find(ib, {Pkt(0x3C, 6), 0x13u, static_cast<uint32_t>(kFence), static_cast<uint32_t>(kFence >> 32u)});
		Check(start < end && end < ib.size(), "a clock before the library's commands and one behind");
		Check(wait < start, "the barrier comes before the first clock");
		if (!direct) {
			Check(Find(ib, {Pkt(0x76, 2), 0x242, 0x3333}) < wait && Find(ib, {Pkt(0x76, 2), 0x240, 0x1111}, start) < end && Find(ib, {Pkt(0x76, 2), 0x241, 0x2222}, end) < ib.size(),
			      "the title's commands are outside, the library's inside");
		}
	}
	// A COND_EXEC of the title that holds the library's first command: its count is over the words as they are.
	const Words ib = Translate(Cat({{Pkt(0x22, 4), 0x1000, 0x20, 0, 4}, Sh(0x242, 0x3333)}), true, &slot);
	Check(ClockAt(ib, kStamps + 16ull * slot) == ib.size() && g_library_ranges.TakeLost(LibraryRanges::Conditional) == 1, "no clock into a COND_EXEC's range");
	// The same buffer with nothing noted in it is translated as ever.
	const Words plain = Cat({before, DispatchDirect()});
	Pm4Translator t;
	Oracle        o;
	t.SetNativeLabels(&o, 0x400000fff410ull);
	t.SetFenceAddress(kFence);
	t.SetSource({SourcePiece {0, static_cast<uint32_t>(plain.size()), 0x7000000ull}});
	const auto r = t.Translate(plain);
	Check(r.ok && Find(r.ib, {Pkt(0x3C, 6), 0x13u, static_cast<uint32_t>(kFence)}) == r.ib.size(), "a buffer without the library's commands gets no barrier");
}

} // namespace

int main() {
	TestNames();
	TestCallWords();
	TestKinds();
	TestWindow();
	TestRanges();
	TestLate();
	TestTranslator();
	TestPlaces();
	std::printf("NativeGpuLibraryMeasureTests: all passed\n");
	return 0;
}
