// An upscaler's own commands in the title's frame (Boundary::call): the check of the buffer (native_gpu/libraryCall.h), and what the translator makes of it at the
// place of a PSSR packet and in front of a draw (nativePm4.cpp), run on a made-up command processor. All words, addresses and programs are made up; the rest of the upscaler's side is
// FrameLedgerStampTests.cpp's.
#include "FrameLedgerUpscaler.h"
#include "graphics/native_gpu/hostCallTimes.h"
#include "graphics/native_gpu/libraryCall.h"
#include "graphics/native_gpu/nativePm4.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

using namespace Libs::Graphics::NativeGpu;
using Picture::Gpu::Call;
using Picture::Gpu::CallAnswer;

namespace {

using Words = std::vector<uint32_t>;

constexpr uint64_t kTracker = 0x400000fff410ull, kFence = 0x2000001000ull, kShadow = 0x400000800000ull, kStamps = 0x400000001000ull;
constexpr uint64_t kTitleProgram = 0x7654300, kInstead = 0x999900, kBehind = 0x777700, kGuides = 0x888800, kRetire = 77;
constexpr uint64_t kLastPassTable = 0x7'0000'1230ull, kImagesDone = 0x5550000;
constexpr uint32_t kFlipMarker = 0x68750777u; // in a NOP of the title's it is a flip

void Check(bool ok, const std::string& what) {
	if (!ok) {
		std::fprintf(stderr, "NativeGpuLibraryCallTests: failed: %s\n", what.c_str());
		std::exit(1);
	}
}
uint32_t Pkt(uint32_t op, uint32_t body) { return (3u << 30u) | ((body - 1u) << 16u) | (op << 8u); }
uint32_t Lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t Hi(uint64_t v) { return static_cast<uint32_t>(v >> 32u); }
void     Add(Words& to, const Words& w) { to.insert(to.end(), w.begin(), w.end()); }
Words    Cat(std::initializer_list<Words> parts) {
	Words all;
	for (const Words& p: parts) Add(all, p);
	return all;
}
Words Sh(uint32_t reg, const Words& v) { return Cat({{Pkt(0x76, 1u + static_cast<uint32_t>(v.size())), reg}, v}); }
Words Nop(uint32_t body, uint32_t first = 0) {
	Words w(body + 1u, 0u);
	w[0] = Pkt(0x10, body);
	w[1] = first;
	return w;
}
const Words kPssr = {Pkt(0x10, 4) | (0x1Bu << 2u), 1, 2, 3, 4};
const Words kDraw = {Pkt(0x2D, 2), 3, 2}; // three vertices

// ---- The library's side

struct {
	alignas(256) uint32_t buffer[12288];  // the command buffer: labels lie in it
	alignas(256) uint32_t context[1024];  // what the upscaler keeps
	uint32_t              others[64];     // nobody's
	alignas(256) uint32_t library[1024];  // its register tables at the front, its programs behind
} g_memory;
auto& g_buffer  = g_memory.buffer;
auto& g_context = g_memory.context;
auto& g_library = g_memory.library;
uint64_t Va(const uint32_t* p) { return reinterpret_cast<uint64_t>(p); }

uint64_t Program(uint32_t i) { return Va(g_library) + 1024u + 256u * i; }
Words    Load(const uint32_t* table, uint32_t pairs) { return {Pkt(0x63, 4), Lo(Va(table)), Hi(Va(table)), 0x80000000u, pairs}; }
Words    Program0() { return Load(g_library, 9); }
Words    Dispatch(uint32_t x = 8) { return {Pkt(0x15, 4), x, 4, 1, 0x8041u}; }
Words    Release(uint64_t at, uint64_t value) { return {Pkt(0x49, 7), 0x0620'0514u, (2u << 29u) | (1u << 16u), Lo(at), Hi(at), Lo(value), Hi(value), 0}; }
Words    Wait(uint64_t at, uint64_t ref) { return {Pkt(0x93, 8), 0x0600'0013u, Lo(at), Hi(at), Lo(ref), Hi(ref), ~0u, ~0u, 0x19}; }
Words    Tag(uint32_t v) { return {Pkt(0x79, 2) | 4u, 0x342, v}; }
Words    Marker() { return {Pkt(0x79, 3) | 4u, 0x342, 0xC1000000u, 0x74786574u, Pkt(0x37, 5) | 4u, 0x6010000u, 0xc343u, 0, 0x726f6d20u, 0x65u}; } // a tag, and the rest of its text
Words    BeginTag() { return {Pkt(0x79, 3) | 4u, 0x342, 0xC5000000u, 1}; }
Words    Write(uint64_t at, const Words& v) { return Cat({{Pkt(0x37, 3u + static_cast<uint32_t>(v.size())), (2u << 8u) | (1u << 20u), Lo(at), Hi(at)}, v}); }
Words    Fill(uint64_t at, uint32_t bytes) { return {Pkt(0x50, 6), (1u << 31u) | (2u << 29u) | (3u << 20u), 0, 0, Lo(at), Hi(at), bytes}; }
Words    Ahead(Words copy) { copy[1] |= 1u; return copy; } // the same by the prefetcher
Words    Event(uint32_t e) { return {Pkt(0x46, 1), e}; }
Words    Acquire() { return {Pkt(0x58, 7), 0, 0xffffffffu, 0xffffffu, 0, 0, 10, 0x280u}; }

void MakeLibrary() {
	const Words table = {0x207, 8, 0x208, 8, 0x209, 1, 0x20c, Lo(Program(0) >> 8u), 0x20d, Lo(Program(0) >> 40u), 0x212, 0xc0041u, 0x213, 0x90u, 0x228, 3, 0x22a, 0xabcd};
	std::memset(g_library, 0, sizeof(g_library));
	std::copy(table.begin(), table.end(), g_library);
}
uint64_t Label() { return Va(g_buffer) + 8u; } // in the first NOP

// As the real ones: every allowed kind, a label in the buffer itself that is set back first, work and waits in turn, one NOP to the end.
constexpr uint32_t kDispatches = 126, kWaits = 114;
Words Whole() {
	Words w = Cat({Nop(4), Marker(), Write(Label(), {0, 0}), Fill(Va(g_context), 4096), Event(0x407), Event(0x410), Event(0x2c), Event(0x2e), Acquire()});
	for (uint32_t i = 0; i < kDispatches; i++) {
		if (i % 6 == 0) Add(w, Program0());
		Add(w, Cat({Sh(0x240, {i, 2, 3, 4, 5}), i == 1 ? Sh(0x245, {6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}) : Words {}, Dispatch(i + 1)}));
		if (i < kWaits) Add(w, Cat({Release(Label(), i + 1), BeginTag(), Wait(Label(), i + 1), Tag(0xC6000000u)}));
	}
	Add(w, Nop(static_cast<uint32_t>(std::size(g_buffer) - w.size() - 1u), kFlipMarker));
	return w;
}
std::shared_ptr<Call> MakeCall(const Words& w) {
	std::copy(w.begin(), w.end(), g_buffer);
	auto call     = std::make_shared<Call>();
	call->va      = Va(g_buffer);
	call->dwords  = static_cast<uint32_t>(w.size());
	call->writes  = {{Va(g_context), sizeof(g_context)}};
	call->library = {{Va(g_library), sizeof(g_library)}};
	call->instead = Cat({Sh(0x20c, {Lo(kInstead >> 8u), 0}), Dispatch(50)});
	call->behind  = Cat({Sh(0x20c, {Lo(kBehind >> 8u), 0}), Sh(0x240, {7, 7, 7, 7, 7}), Dispatch(70)});
	return call;
}

// ---- The check alone

void TestAllowed() {
	const Words ready = Cat({Program0(), Dispatch()});
	const struct {
		const char* name;
		Words       words;
	} good[] = {
	    {"registers from a table, a dispatch", ready},
	    {"registers one by one", Cat({Sh(0x207, {8, 8, 1}), Sh(0x20c, {Lo(Program(1) >> 8u), Lo(Program(1) >> 40u)}), Sh(0x212, {1, 2}), Dispatch()})},
	    {"NOPs of any content, one of a word", Cat({ready, Nop(5, kFlipMarker), {0xffff1000u}})},
	    {"a label written, then waited for", Cat({ready, Release(Label(), 3), Wait(Label(), 3)})},
	    {"the later of two values", Cat({ready, Write(Label(), {0, 0}), Release(Label(), 3), Release(Label(), 4), Wait(Label(), 4)})},
	    {"a label in a longer write", Cat({ready, Write(Label(), {1, 2, 3, 4}), Wait(Label() + 8, 3 | (4ull << 32u))})},
	    {"an end mark without a number", Cat({ready, {Pkt(0x49, 7), 0x528u, 0, 0, 0, 0, 0, 0}})},
	    {"tags", Cat({ready, BeginTag(), Tag(1)})},
	    {"a debug marker with a text", Cat({ready, Marker()})},
	    {"events and a cache command", Cat({ready, Event(0x407), Event(0x410), Event(0x2c), Event(0x2e), Acquire()})},
	    {"a fill", Cat({ready, Fill(Va(g_context), 4096)})},
	    {"a copy of nothing, a wait for the copies before it", Cat({ready, Fill(0, 0)})},
	    {"a fill by the prefetcher", Cat({ready, Ahead(Fill(Va(g_context), 4096))})},
	    {"a copy of nothing by the prefetcher", Cat({ready, Ahead(Fill(0, 0))})},
	    {"a fill by the prefetcher beside a label", Cat({ready, Release(Label(), 1), Ahead(Fill(Label() + 8, 4)), Wait(Label(), 1)})},
	    {"a label written over what the prefetcher filled", Cat({ready, Ahead(Fill(Label(), 8)), Release(Label(), 1), Wait(Label(), 1)})},
	    {"all of it", Whole()},
	};
	for (const auto& g: good) {
		const auto      call = MakeCall(g.words);
		const CallCheck r    = CheckCall(g.words, *call);
		Check(r.answer.kind == CallAnswer::Kind::Taken && r.answer.Text() == "taken", std::string(g.name) + ": " + r.answer.Text());
	}
	const Words     all = Whole();
	const CallCheck r   = CheckCall(all, *MakeCall(all));
	Check(all.size() == 12288 && RegisterList(r.sh) == " 0x207-0x209 0x20c-0x20d 0x212-0x213 0x228 0x22a 0x240-0x24f", "the registers it sets, those of tables too");
}

void TestRefused() {
	const Words    ready   = Cat({Program0(), Dispatch()});
	const uint64_t outside = Va(g_context) + sizeof(g_context);
	const auto     with    = [](Words w, size_t at, uint32_t v) {
        w[at] = v;
        return w;
	};
	static uint32_t context_table[] = {0x215, 1}, high_table[] = {0x20007, 1}, elsewhere[] = {0x240, 1};
	std::copy_n(context_table, 2, g_library + 100), std::copy_n(high_table, 2, g_library + 102);
	const struct {
		const char* name;
		Words       words; // behind `ready`, so at packet 2 and dword 10, unless `alone`
		const char* reason;
		bool        alone = false;
	} bad[] = {
	    {"a draw", {Pkt(0x2D, 2), 3, 2}, "a kind of command that is not allowed"},
	    {"a buffer called", {Pkt(0x3F, 3), 0x1000, 0, 16}, "a kind of command that is not allowed"},
	    {"context registers", {Pkt(0x69, 2), 0x10, 1}, "a kind of command that is not allowed"},
	    {"a wait for 32 bits", {Pkt(0x3C, 6), 0x13, Lo(Label()), Hi(Label()), 1, ~0u, 4}, "a kind of command that is not allowed"},
	    {"no command", {0x12345678}, "these words are no command"},
	    {"a filler of type 2", {0x80000000u}, "these words are no command"},
	    {"cut short", {Pkt(0x15, 4), 1}, "a command goes past the end of the buffer"},
	    {"predicated", with(Dispatch(), 0, Pkt(0x15, 4) | 1u), "a command under a condition"},
	    {"a marker of Kyty's", with(Nop(4), 0, Pkt(0x10, 4) | (0x17u << 2u)), "a command under a condition"},
	    {"an end mark for a compute queue", with(Release(Label(), 1), 0, Pkt(0x49, 7) | 2u), "a command under a condition"},
	    {"a compute register", Sh(0x215, {0}), "it sets a register that is not allowed"},
	    {"a graphics register", Sh(0x00c, {0}), "it sets a register that is not allowed"},
	    {"one past the user data", Sh(0x24f, {0, 0}), "it sets a register that is not allowed"},
	    {"another UCONFIG register", {Pkt(0x79, 2), 0x242, 1}, "it sets a register that is not allowed"},
	    {"three tags", {Pkt(0x79, 4), 0x342, 1, 2, 3}, "it sets a register that is not allowed"},
	    {"a table with another register", Load(g_library + 100, 1), "it loads a register that is not allowed"},
	    {"a table with a number past them", Load(g_library + 102, 1), "it loads a register that is not allowed"},
	    {"a table elsewhere", Load(elsewhere, 1), "it loads registers from outside of the library"},
	    {"a table past its end", Load(g_library + 1020, 3), "it loads registers from outside of the library"},
	    {"an empty table", Load(g_library, 0), "a table of registers in a form"},
	    {"a table by an offset", with(Program0(), 3, 0), "a table of registers in a form"},
	    {"a program elsewhere", Cat({Sh(0x20c, {Lo(kTitleProgram >> 8u), 0}), Dispatch()}), "a dispatch of a program outside of the library"},
	    {"no program", Dispatch(), "a dispatch before its program", true},
	    {"a dispatch from the arguments of another", with(Dispatch(), 4, 0x41u | (1u << 8u)), "a dispatch in a form"},
	    {"too many groups", Dispatch(0x10000), "a dispatch of more groups"},
	    {"an end mark elsewhere", Release(outside, 1), "it writes outside of its memory"},
	    {"over the end", Release(outside - 4, 1), "it writes outside of its memory"},
	    {"at no address", Release(0, 1), "it writes outside of its memory"},
	    {"an interrupt", with(Release(Label(), 1), 2, (2u << 29u) | (2u << 24u)), "it raises an interrupt"},
	    {"an interrupt's number", with(Release(Label(), 1), 7, 0x08000001u), "it raises an interrupt"},
	    {"a clock", with(Release(Label(), 1), 2, 3u << 29u), "an end mark that writes something other"},
	    {"an unknown event at the end", with(Release(Label(), 1), 1, 0x505u), "an end mark of a kind"},
	    {"a write elsewhere", Write(outside, {1}), "it writes outside of its memory"},
	    {"a write over the end", Write(outside - 4, {1, 2}), "it writes outside of its memory"},
	    {"a write into a register", with(Write(Label(), {1}), 1, 0), "a write in a form"},
	    {"a marker's text into another register", {Pkt(0x37, 4), 0x6010000u, 0xc342u, 0, 1}, "a write in a form"},
	    {"a marker's text into one register after the other", {Pkt(0x37, 5), 0x6000000u, 0xc343u, 0, 1, 2}, "a write in a form"},
	    {"a marker's text without a word", {Pkt(0x37, 3), 0x6010000u, 0xc343u, 0}, "a write in a form"},
	    {"a write into memory with a tag's header", with(Write(Label(), {1}), 0, Pkt(0x37, 4) | 4u), "a command under a condition"},
	    {"a marker's text under a condition", {Pkt(0x37, 4) | 5u, 0x6010000u, 0xc343u, 0, 1}, "a command under a condition"},
	    {"a write by another engine", with(Write(Label(), {1}), 1, (2u << 8u) | (1u << 30u)), "a write in a form"},
	    {"a fill elsewhere", Fill(outside - 64, 128), "it writes outside of its memory"},
	    {"a fill of a register", with(Fill(Va(g_context), 4), 6, 4u | (1u << 27u)), "a copy from or to registers"},
	    {"a fill by the prefetcher elsewhere", Ahead(Fill(outside, 4)), "it writes outside of its memory"},
	    {"a fill of the GDS", with(Fill(Va(g_context), 4), 1, (1u << 31u) | (2u << 29u) | (1u << 20u)), "a copy to a kind of place"},
	    {"a copy from the GDS", with(Fill(Va(g_context), 4), 1, (1u << 31u) | (1u << 29u) | (3u << 20u)), "a copy from a kind of place"},
	    {"a copy of nothing without the wait", with(Fill(0, 0), 1, (2u << 29u) | (3u << 20u)), "a copy of nothing"},
	    {"a copy from elsewhere", Cat({with(with(with(Fill(Va(g_context), 64), 1, (3u << 29u) | (3u << 20u)), 2, 0x1000), 3, 0)}), "it copies from memory that is not its own"},
	    {"an event with an address", {Pkt(0x46, 3), 0x115, 0x1000, 0}, "an event that is not known"},
	    {"another event", Event(0x16), "an event that is not known"},
	    {"a short cache command", {Pkt(0x58, 6), 0, 0, 0, 0, 0, 0}, "a cache command in a form"},
	    {"a wait elsewhere", Wait(outside, 1), "it waits for memory that is not its own"},
	    {"a wait for a register", with(Wait(Label(), 1), 1, 3), "a wait in a form"},
	    {"no work", Nop(8), "no work is in it", true},
	};
	for (const auto& b: bad) {
		const Words w = b.alone ? b.words : Cat({ready, b.words});
		const auto  r = CheckCall(w, *MakeCall(w));
		Check(r.answer.kind == CallAnswer::Kind::Refused && std::string(r.answer.reason).starts_with(b.reason), std::string(b.name) + ": " + r.answer.Text());
		if (!b.alone && std::string(b.name) != "a program elsewhere") Check(r.answer.at_packet && r.answer.packet == 2 && r.answer.dword == 10, std::string(b.name) + ": which packet");
	}
	for (const Words& w: {Sh(0x24e, {1, 2, 3}), Load(g_library + 100, 1)}) { // which register
		const Words       all  = Cat({ready, w});
		const std::string text = CheckCall(all, *MakeCall(all)).answer.Text();
		Check(text.ends_with(w[1] == 0x24eu ? ", register 0x250)" : ", register 0x215)"), "the register's number: " + text);
	}
	// Waits for what is not there: nothing written, another value, written only behind it, half of it, something nobody knows over it.
	const Words mark = Release(Label(), 1);
	for (const Words& w: {Wait(Label(), 1), Cat({mark, Wait(Label(), 2)}), Cat({Wait(Label(), 1), mark}), Cat({Write(Label(), {1}), Wait(Label(), 1)}),
	                      Cat({mark, Release(Label(), 2), Wait(Label(), 1)}), Cat({mark, Fill(Label(), 8), Wait(Label(), 1)})}) {
		const Words all = Cat({ready, w});
		const auto  r   = CheckCall(all, *MakeCall(all));
		Check(std::string(r.answer.reason) == "it waits for something that no command before it writes", "a wait for what does not come: " + r.answer.Text());
	}
	// The prefetcher runs ahead: over a label that a command before it writes, also one in the middle of a longer write.
	for (const Words& mark: {Release(Label(), 1), Write(Label() - 8, {0, 0, 1, 0})}) {
		const Words all = Cat({ready, mark, Wait(Label(), 1), Ahead(Fill(Label(), 8))});
		const auto  r   = CheckCall(all, *MakeCall(all));
		Check(std::string(r.answer.reason) == "a copy by the prefetcher over what a command before it writes", "the prefetcher over a label: " + r.answer.Text());
		Check(r.answer.Text().ends_with(", control 0xc0300001, command 0x00000008)"), "a copy's form: " + r.answer.Text());
	}
	{ // and a copy in order over the middle of a longer write: nobody knows what is there
		const Words all = Cat({ready, Write(Label() - 8, {0, 0, 0, 0, 1, 0}), Fill(Label() + 8, 8), Wait(Label() + 8, 1)});
		const auto  r   = CheckCall(all, *MakeCall(all));
		Check(std::string(r.answer.reason) == "it waits for something that no command before it writes", "a copy over a longer write: " + r.answer.Text());
	}
	const Words w = Cat({ready, Release(outside, 1)});
	Check(CheckCall(w, *MakeCall(w)).answer.Text() == "refused: it writes outside of its memory (packet 2, kind 0x49, at dword 10)", "how it reads");
}

// What the commands write, for who has to know what the GPU leaves (WalkCall).
void TestWrites() {
	const uint64_t kept = Va(g_context), table = Va(g_library);
	const auto     copy = [&](uint64_t from) { return Words {Pkt(0x50, 6), (1u << 31u) | (3u << 29u) | (3u << 20u), Lo(from), Hi(from), Lo(kept), Hi(kept), 64}; };
	Words          fill = Fill(kept, 4096);
	fill[2]             = 7;
	const Words w = Cat({Program0(), Dispatch(), Release(Label(), 3), {Pkt(0x49, 7), 0x528u, 0, 0, 0, 0, 0, 0}, Write(kept + 8, {1, 2, 3}), fill, copy(table), copy(kept + 64)});
	std::vector<Picture::Gpu::CallWrite> writes;
	const auto                           answer = WalkCall(w, *MakeCall(w), &writes);
	Check(answer.kind == CallAnswer::Kind::Taken && writes.size() == 5, "five writes, and the end mark without a number is none: " + answer.Text());
	const auto is = [&](size_t i, uint64_t va, uint64_t bytes, uint64_t each, const Words& from) {
		const auto& got = writes[i];
		return got.va == va && got.bytes == bytes && got.each == each && got.from != nullptr && std::memcmp(got.from, from.data(), 4 * from.size()) == 0;
	};
	Check(is(0, Label(), 8, 8, {3, 0}), "a label");
	Check(is(1, kept + 8, 12, 12, {1, 2, 3}), "a write of three words");
	Check(is(2, kept, 4096, 4, {7}), "a fill: one word again and again");
	Check(is(3, kept, 64, 64, {0x207, 8}), "a copy of the library's");
	Check(writes[4].va == kept && writes[4].bytes == 64 && writes[4].from == nullptr, "a copy of its own memory: nobody knows");
}

// ---- In the title's frame

constexpr uint32_t kRegs[] = {0x00c, 0x00d, 0x204, 0x205, 0x206, 0x207, 0x208, 0x209, 0x20c, 0x20d, 0x212, 0x213, 0x215, 0x228, 0x22a, 0x240, 0x241, 0x242, 0x243, 0x244, 0x245, 0x246, 0x24f};
uint32_t           TitleValue(uint32_t reg) { return reg == 0x20c ? Lo(kTitleProgram >> 8u) : (reg == 0x20d ? 0u : 0x1000u + reg); }

// A command processor of the packets that count here, with CP shadowing: a register written while it is on goes to S as well.
struct Machine {
	enum Kind { Group, Drain, Barrier, Clock, Draw, Passed /* the tracker's word */, ImagesDone };
	struct Step {
		Kind     kind;
		uint64_t at = 0; // the program; the clock's address
		uint32_t groups = 0;
		std::array<uint32_t, 0x400> regs {};
	};
	std::array<uint32_t, 0x400> regs {}, s {};
	bool                        shadowing = false;
	std::vector<Step>           steps;

	void Set(uint32_t reg, uint32_t v) {
		regs[reg & 0x3ffu] = v;
		if (shadowing) s[reg & 0x3ffu] = v;
	}
	void Run(const uint32_t* w, size_t n) {
		for (size_t i = 0; i < n;) {
			const uint32_t size = CommandSize(w[i]), op = (w[i] >> 8u) & 0xffu;
			Check((w[i] >> 30u) == 3u && size <= n - i, "whole packets");
			const uint32_t* const b = w + i + 1;
			switch (op) {
				case 0x76:
					for (uint32_t k = 1; k + 1 < size; k++) Set(b[0] + k - 1u, b[k]);
					break;
				case 0x63: {
					const auto* const t = reinterpret_cast<const uint32_t*>(b[0] | (static_cast<uint64_t>(b[1]) << 32u));
					for (uint32_t k = 0; k < b[3]; k++) Set(t[2 * k], t[2 * k + 1]);
					break;
				}
				case 0x5F: // LOAD_SH_REG
					Check((b[0] | (static_cast<uint64_t>(b[1]) << 32u)) == kShadow + 4ull * kCpShadowShDw, "from S");
					for (uint32_t k = 2; k + 2 < size; k += 2) std::copy_n(s.begin() + b[k], b[k + 1], regs.begin() + b[k]);
					break;
				case 0x28: shadowing = (b[1] & 0x01010000u) == 0x01010000u; break;
				case 0x3F: // (not the chain of an exit guard, which the COND_EXEC before it skips)
					if ((b[2] & (1u << 20u)) == 0) Run(reinterpret_cast<const uint32_t*>(b[0] | (static_cast<uint64_t>(b[1]) << 32u)), b[2] & 0xfffffu);
					break;
				case 0x15: steps.push_back({Group, (static_cast<uint64_t>(regs[0x20c]) << 8u) | (static_cast<uint64_t>(regs[0x20d] & 0xffu) << 40u), b[0], regs}); break;
				case 0x2D: steps.push_back({Draw, regs[0x00c] | static_cast<uint64_t>(regs[0x00d]) << 32u, 0, regs}); break;
				case 0x46:
					if (b[0] == 0x407u) steps.push_back({Drain});
					break;
				case 0x49: {
					const uint64_t at = b[2] | (static_cast<uint64_t>(b[3]) << 32u);
					if (at == kFence) steps.push_back({Barrier});
					if ((b[1] >> 29u) == 3u) steps.push_back({Clock, at});
					if (at == kTracker) steps.push_back({Passed});
					if (at == kImagesDone) steps.push_back({ImagesDone, b[4]});
					break;
				}
				default: break;
			}
			i += size;
		}
	}
};

struct Oracle: LabelOracle {
	bool     writable = true;
	uint64_t gone     = 0; // one address that is not
	bool     GpuWritable(uint64_t va) override { return writable && va != gone; }
	Plan PlanWait(const WaitCond&) override { return Plan::Split; }
};

// Packet by packet; the same with what stays as written called in the title's memory (direct runs); both with the registers shadowed; the title's stretches called
// whole (a direct session).
enum class Way { Walk, Runs, Shadowed, Session };
constexpr Way         kWays[]     = {Way::Walk, Way::Runs, Way::Shadowed, Way::Session};
constexpr const char* kWayNames[] = {"walk", "direct runs", "shadowed", "direct session"};

struct Title {
	Oracle        oracle;
	Pm4Translator t;
	Machine       cp;
	const Way     way;
	Title(Way w, bool fast, bool split, bool fence = true): way(w) {
		t.SetTranslateFast(fast);
		t.SetTranslateSplit(split);
		t.SetNativeLabels(&oracle, kTracker);
		t.SetCollectRefs(true);
		if (fence) t.SetFenceAddress(kFence);
		t.SetExitGuard(0x400000fff800ull, 0, 0x400000fff900ull);
		if (way == Way::Runs || way == Way::Shadowed) t.SetDirectRuns(4);
		if (Shadowed()) {
			t.SetCpShadow(kShadow, CpShadowMode::Load);
			t.SetCpShadowWaitOff(true);
			t.SetDirectSession(way == Way::Session);
		}
		SetCpShadowValidation(Shadowed() ? kShadow : 0);
	}
	~Title() { SetCpShadowValidation(0); }
	[[nodiscard]] bool Shadowed() const { return way == Way::Shadowed || way == Way::Session; }

	// `front`, the packet that asks (or none), `back`: words that have to stay where they are until the machine has run them.
	Pm4TranslateResult Translate(Pm4Translator& with, const Words& all, size_t front, const Words& asks) const {
		const uint64_t va = Va(all.data());
		if (way != Way::Session) {
			with.SetSource({SourcePiece {0, static_cast<uint32_t>(all.size()), va}});
			return with.Translate(all);
		}
		const auto              packet = static_cast<uint32_t>(asks.size()), before = static_cast<uint32_t>(front);
		std::vector<DirectSpan> spans;
		std::vector<DirectReg>  regs; // the scan tells of these alone: the copy knows no other of the title's
		if (before != 0) {
			for (const uint32_t reg: Picture::Gpu::kTouchedSh) regs.push_back({1, reg, TitleValue(reg)});
			for (const uint32_t reg: {0x00cu, 0x00du}) regs.push_back({1, reg, TitleValue(reg)}); // (what the draw reads its table by)
			spans.push_back({0, before, va, 0, 0, 0, static_cast<uint32_t>(regs.size())});
		}
		if (all.size() > front + packet) spans.push_back({packet, static_cast<uint32_t>(all.size()) - before - packet, va + 4ull * (front + packet)});
		with.SetDirectSpans(spans, {}, {}, regs);
		return with.Translate(asks);
	}
	Pm4TranslateResult Frame(const Words& front, const Words& asks, const Words& back) {
		static Words all; // (its memory is what the machine reads)
		all = Cat({front, asks, back});
		if (!asks.empty() && !g_library_ranges.On()) { // One that is thrown away: the next asks for the same call again, and gets the same words.
			const auto thrown = t.Clone(), again = t.Clone();
			const auto a = Translate(*thrown, all, front.size(), asks), b = Translate(*again, all, front.size(), asks);
			Check(a.ok && a.ib == b.ib, "the same buffer once more");
		}
		auto r = Translate(t, all, front.size(), asks);
		Check(r.ok && r.direct_refused == DirectRefusal::None, "translated");
		Check(ValidateNativeIb(r.ib, false, nullptr, NativeIbKind::Gfx), "every packet is in a form that runs on the board");
		Check(r.segments.size() == 1 && r.cpu_tail.empty(), "one piece, nothing for the processor");
		cp.steps.clear();
		cp.Run(r.ib.data(), r.ib.size());
		return r;
	}
};

Words TitleSets() {
	Words w;
	for (const uint32_t reg: kRegs) Add(w, Sh(reg, {TitleValue(reg)}));
	return w;
}
bool TitleRegisters(const std::array<uint32_t, 0x400>& regs) {
	return std::ranges::all_of(kRegs, [&](uint32_t reg) { return regs[reg] == TitleValue(reg); });
}
bool OfLibrary(const Machine::Step& s) { return s.kind == Machine::Group && s.at >= Va(g_library) && s.at < Va(g_library) + sizeof(g_library); }
// The last pass that ran. (Behind it comes the tracker's word.)
const Machine::Step& LastGroup(const Machine& m) {
	const auto last = std::find_if(m.steps.rbegin(), m.steps.rend(), [](const Machine::Step& s) { return s.kind == Machine::Group; });
	Check(last != m.steps.rend(), "a pass ran");
	return *last;
}
size_t Count(const Machine& m, uint64_t program) {
	return static_cast<size_t>(std::ranges::count_if(m.steps, [&](const Machine::Step& s) { return s.kind == Machine::Group && s.at == program; }));
}
void Ask(std::shared_ptr<Call> call, const Words& before = {}) {
	g_up                    = {};
	g_up.hit                = true;
	g_up.boundary.before    = before;
	g_up.boundary.call      = std::move(call);
	g_up.boundary.retire_id = kRetire;
}

// Its work is there, drained and visible before and behind, with registers of its own.
void Goes(const Machine& m, const std::string& name) {
	size_t first = m.steps.size(), last = 0, n = 0;
	for (size_t i = 0; i < m.steps.size(); i++) {
		const auto& s = m.steps[i];
		if (!OfLibrary(s)) continue;
		first = std::min(first, i), last = i;
		Check(s.groups == n + 1 && s.regs[0x240] == n && s.regs[0x244] == 5 && s.regs[0x207] == 8 && s.regs[0x22a] == 0xabcd, name + ": each dispatch in its place");
		Check(s.regs[0x204] == 0 && s.regs[0x205] == 0 && s.regs[0x206] == 0, name + ": from the first group on");
		n++;
	}
	Check(n == kDispatches && last - first == n - 1, name + ": all of its work, and nothing amid it");
	const size_t marks = first >= 2 && m.steps[first - 2].kind == Machine::Passed ? 1 : 0; // (of a boundary with a frame's number)
	Check(first >= 3 + marks && m.steps[first - 3 - marks].kind == Machine::Drain && m.steps[first - 2 - marks].kind == Machine::Barrier && m.steps[first - 1].kind == Machine::Drain, // (its own)
	      name + ": the title's work is done and visible before it");
	Check(last + 2 < m.steps.size() && m.steps[last + 1].kind == Machine::Drain && m.steps[last + 2].kind == Machine::Barrier, name + ": it is done and visible behind it");
	const auto behind = static_cast<size_t>(std::ranges::find_if(m.steps, [](const Machine::Step& s) { return s.kind == Machine::Group && s.at == kBehind; }) - m.steps.begin());
	Check(Count(m, kBehind) == 1 && behind > last + 2 && behind + 2 < m.steps.size() && m.steps[behind + 1].kind == Machine::Drain && m.steps[behind + 2].kind == Machine::Barrier,
	      name + ": what follows it comes then, once, and is done and visible before the title goes on");
}

void TestPlaces(Way way, bool fast, bool split) {
	const std::string how   = std::string(kWayNames[static_cast<int>(way)]) + (fast ? ", fast" : "") + (split ? ", split" : "");
	const Words       front = Cat({TitleSets(), Dispatch(7)}), back = Dispatch(9), whole = Whole();
	const struct {
		const char* name;
		bool        front, back;
	} places[] = {{"start", false, true}, {"middle", true, true}, {"end", true, false}, {"alone", false, false}};
	for (const auto& p: places) {
		for (const bool guides: {false, true}) {
			const std::string name = how + ", at the " + p.name + (guides ? " behind guide copies" : "");
			Title             title(way, fast, split);
			title.cp.regs.fill(0xdead), title.cp.s.fill(0);
			title.Frame(front, {}, {}); // the registers come from an earlier buffer, too
			const auto call = MakeCall(whole);
			Ask(call, guides ? Cat({Sh(0x20c, {Lo(kGuides >> 8u), 0}), Sh(0x204, {5, 5, 5, 8, 8, 1}), Sh(0x240, {9, 9, 9, 9, 9, 9}), Dispatch(60)}) : Words {});
			const auto r = title.Frame(p.front ? front : Words {}, kPssr, p.back ? back : Words {});
			Check(call->answer.kind == CallAnswer::Kind::Taken, name + ": " + call->answer.Text());
			Goes(title.cp, name);
			Check(Count(title.cp, kGuides) == (guides ? 1u : 0u) && Count(title.cp, kInstead) == 0, name + ": the copies, and nothing instead of it");
			Check(TitleRegisters(title.cp.regs), name + ": the title's registers are back");
			if (p.back) {
				const auto& s = LastGroup(title.cp);
				Check(s.at == kTitleProgram && s.groups == 9 && TitleRegisters(s.regs), name + ": the title's next pass has them");
			}
			Check(!title.Shadowed() || (title.cp.shadowing && TitleRegisters(title.cp.s)), name + ": S has them, and shadowing is on again");
			const auto& points = r.segments[0].points;
			Check(std::ranges::count_if(points, [](const TrackerPoint& t) { return t.kind == TrackerPoint::Kind::UpscalerOutput && t.addr == kRetire; }) == 1 &&
			          std::ranges::none_of(points, [](const TrackerPoint& t) { return t.kind == TrackerPoint::Kind::Wake || t.kind == TrackerPoint::Kind::CpuWrite; }),
			      name + ": its end is told once, its labels to nobody");
			Check(r.stats.waits_native == kWaits && r.stats.waits_split == 0, name + ": its waits are the GPU's");
			const auto has = [&](const uint32_t* at, uint64_t bytes) { return std::ranges::any_of(r.refs, [&](const GpuRef& ref) { return ref.addr == Va(at) && ref.size == bytes; }); };
			Check(has(g_buffer, sizeof(g_buffer)) && has(g_context, sizeof(g_context)) && has(g_library, sizeof(g_library)), name + ": its memory is there for the GPU");
			Check(std::ranges::none_of(r.shader_addrs, [](uint64_t at) { return at >= Va(g_library) && at < Va(g_library) + sizeof(g_library); }) &&
			          (!p.front || way == Way::Session || std::ranges::find(r.shader_addrs, kTitleProgram) != r.shader_addrs.end()),
			      name + ": its programs are not among those that are logged and dumped, the title's are");
			title.Frame({}, {}, back); // and the next buffer begins with them
			Check(LastGroup(title.cp).at == kTitleProgram && TitleRegisters(LastGroup(title.cp).regs), name + ": the next buffer has them");
		}
	}
}

// A refused one: none of its commands is there, what stands in for it is, and the answer says why.
void TestRefusedInFrame() {
	const Words front = Cat({TitleSets(), Dispatch(7)}), back = Dispatch(9);
	const auto  goes  = [&](const std::shared_ptr<Call>& call, const char* reason, Title& title) {
        Ask(call);
        title.Frame(front, kPssr, back);
        Check(call->answer.kind == CallAnswer::Kind::Refused && std::string(call->answer.reason) == reason, call->answer.Text());
        Check(std::ranges::none_of(title.cp.steps, OfLibrary) && Count(title.cp, kInstead) == 1 && Count(title.cp, kBehind) == 0, std::string(reason) + ": the other commands in its place, and nothing behind it");
        Check(TitleRegisters(title.cp.regs) && LastGroup(title.cp).groups == 9, std::string(reason) + ": the title goes on");
	};
	for (const Way way: kWays) {
		Title title(way, true, false);
		title.cp.s.fill(0);
		Words last = Whole(); // whose last command is a wrong one
		const Words draw = {Pkt(0x2D, 2), 3, 2};
		last.resize(last.size() - 3), last.resize(last.size() - 9000), Add(last, draw);
		const size_t filler = last.size() - 3; // (the filler NOP has to end there)
		for (size_t i = 0; i < filler;) {
			if (last[i] >> 30u == 3u && i + CommandSize(last[i]) > filler) last[i] = Pkt(0x10, static_cast<uint32_t>(filler - i - 1));
			i += CommandSize(last[i]);
		}
		const auto call = MakeCall(last);
		goes(call, "a kind of command that is not allowed", title);
		Check(call->answer.op == 0x2D && call->answer.dword == filler, "the packet is named");
		goes(MakeCall({}), "it has no words, or too many", title);
		title.oracle.writable = false;
		goes(MakeCall(Whole()), "the GPU cannot write the memory it was given", title);
		title.oracle.writable = true;
		for (const bool amid: {false, true}) { // (the check asks for the ends of the memory alone: this comes up behind it, before the first of its work or amid it)
			const uint64_t at = Label() + 8;
			title.oracle.gone = at;
			const auto stopped = MakeCall(Cat({Program0(), amid ? Dispatch(1) : Words {}, Release(at, 1), Wait(at, 1), Dispatch(2)}));
			const std::string name = std::string(kWayNames[static_cast<int>(way)]) + (amid ? ", stopped amid it" : ", stopped at once");
			Ask(stopped);
			const auto r = title.Frame(front, kPssr, back);
			Check(stopped->answer.Text() == "refused: the GPU can no longer write the memory it was given", name + ": " + stopped->answer.Text());
			const auto& steps = title.cp.steps;
			const auto  work = std::ranges::find_if(steps, OfLibrary), instead = std::ranges::find_if(steps, [](const Machine::Step& s) { return s.kind == Machine::Group && s.at == kInstead; });
			Check(std::ranges::count_if(steps, OfLibrary) == (amid ? 1 : 0) && Count(title.cp, kInstead) == 1 && Count(title.cp, kBehind) == 0, name + ": the other commands stand in for it");
			Check(!amid || (work < instead && std::any_of(work, instead, [](const Machine::Step& s) { return s.kind == Machine::Barrier; })), name + ": behind what there is of it");
			Check(instead + 2 < steps.end() && instead[1].kind == Machine::Drain && instead[2].kind == Machine::Barrier, name + ": and are done before the title goes on");
			Check(TitleRegisters(title.cp.regs) && TitleRegisters(LastGroup(title.cp).regs) && LastGroup(title.cp).groups == 9, name + ": the title goes on");
			const auto& points = r.segments[0].points;
			Check(r.stats.waits_split == 0 && std::ranges::none_of(points, [](const TrackerPoint& t) { return t.kind == TrackerPoint::Kind::CpuWrite; }) &&
			          std::ranges::count_if(points, [](const TrackerPoint& t) { return t.kind == TrackerPoint::Kind::UpscalerOutput && t.addr == kRetire; }) == 1,
			      name + ": nothing of it is left to the processor");
		}
		title.oracle.gone = 0;
		const auto good = MakeCall(Whole());
		Ask(good);
		title.Frame(front, kPssr, back);
		Check(good->answer.kind == CallAnswer::Kind::Taken, "the next one goes in");
		Goes(title.cp, "after refusals");
	}
	// Where no call can go in: the packet in a COND_EXEC, a compute queue, no fence address.
	const auto asked = [&](const std::function<void(Pm4Translator&)>& set, const Words& dcb, const char* reason) {
		Title title(Way::Walk, true, false);
		set(title.t);
		const auto call = MakeCall(Whole());
		Ask(call);
		(void)title.t.Translate(dcb);
		Check(std::string(call->answer.reason) == reason && !call->answer.at_packet && call->answer.Text() == std::string("refused: ") + reason, std::string(reason) + ": " + call->answer.Text());
	};
	asked([](Pm4Translator& t) { t.SetComputeQueue(true); }, kPssr, "the packet is on a compute queue");
	asked([](Pm4Translator& t) { t.SetFenceAddress(0); }, kPssr, "nothing could wait for the work before it (no fence address)");
	static uint32_t flag = 1;
	asked([](Pm4Translator& t) { t.SetCondExec(true); }, Cat({{Pkt(0x22, 4), Lo(Va(&flag)), Hi(Va(&flag)), 0, static_cast<uint32_t>(kPssr.size())}, kPssr}),
	      "the packet is in a range that the GPU may skip");
}

// The first picture, the second and the later ones have other commands: each is looked at anew. A wrong command in one of them leaves out that one alone.
void TestFrameByFrame() {
	const Words front = Cat({TitleSets(), Dispatch(7)}), back = Dispatch(9), draw = {Pkt(0x2D, 2), 3, 2};
	const Words frames[] = {Cat({Program0(), Fill(Va(g_context), 4096), Dispatch(1)}),
	                        Cat({Program0(), Dispatch(2), Release(Label(), 1), Wait(Label(), 1), Dispatch(2)}),
	                        Cat({Program0(), Dispatch(3)}),
	                        Cat({Program0(), Dispatch(3)})};
	for (int wrong = -1; wrong < static_cast<int>(std::size(frames)); wrong++) {
		for (const Way way: kWays) {
			Title title(way, true, false);
			title.cp.s.fill(0);
			for (int i = 0; i < static_cast<int>(std::size(frames)); i++) {
				const std::string name = std::string(kWayNames[static_cast<int>(way)]) + ", picture " + std::to_string(i) + " with a wrong command in " + std::to_string(wrong);
				const auto        call = MakeCall(i == wrong ? Cat({frames[i], draw}) : frames[i]);
				Ask(call);
				title.Frame(front, kPssr, back);
				Check((call->answer.kind == CallAnswer::Kind::Refused) == (i == wrong), name + ": " + call->answer.Text());
				const auto work = std::ranges::count_if(title.cp.steps, OfLibrary);
				Check(work == (i == wrong ? 0 : i == 1 ? 2 : 1) && Count(title.cp, kInstead) == (i == wrong ? 1u : 0u) && Count(title.cp, kBehind) == (i == wrong ? 0u : 1u), name + ": its work, or what stands in for it");
				Check(TitleRegisters(title.cp.regs) && TitleRegisters(LastGroup(title.cp).regs) && LastGroup(title.cp).groups == 9, name + ": the title goes on");
			}
		}
	}
}

// In front of the title's last pass, a draw that reads the picture: the call, what follows it, and the draw, once, with the table that it is given. Behind the draw
// the title's registers and the mark that lets go of the images it has read; the one that lets go of the commands comes before it. A refused call: what stands in
// for it, and the same draw.
void TestBeforeADraw(Way way, bool fast, bool split) {
	const Words front = Cat({TitleSets(), Dispatch(7)}), back = Dispatch(9), whole = Whole();
	Words       wrong = whole;
	std::copy(kDraw.begin(), kDraw.end(), wrong.begin()); // (a kind of command that it may not have)
	uint32_t commands = 0;
	for (size_t i = 0; i < whole.size(); i += CommandSize(whole[i])) commands++;
	const auto at = [](const Machine& m, const auto& is) { return static_cast<size_t>(std::ranges::find_if(m.steps, is) - m.steps.begin()); };
	for (const bool taken: {true, false}) {
		for (const auto& [name, before, behind]: {std::tuple {"middle", true, true}, std::tuple {"end", true, false}, std::tuple {"alone", false, false}}) {
			const std::string what = std::string(kWayNames[static_cast<int>(way)]) + (fast ? ", fast" : "") + (split ? ", split" : "") + ", before a draw at the " + name + (taken ? "" : ", refused");
			Title             title(way, fast, split);
			title.cp.regs.fill(0xdead), title.cp.s.fill(0);
			g_up             = {};
			const auto plain = title.Frame(front, {}, {}).stats.packets; // (the registers come from an earlier buffer, too)
			const auto call  = MakeCall(taken ? whole : wrong);
			Ask(call);
			g_up.last_pass = kLastPassTable, g_up.images_done = kImagesDone;
			g_up.boundary.id = 5, g_up.boundary.reads_later = true;
			const auto  r = title.Frame(before ? front : Words {}, kDraw, behind ? back : Words {});
			const auto& m = title.cp;
			Check((call->answer.kind == CallAnswer::Kind::Taken) == taken, what + ": " + call->answer.Text());
			Check(g_up.asked == 3, what + ": asked once in each of the three translations");
			if (taken) Goes(m, what);
			Check(Count(m, kInstead) == (taken ? 0u : 1u) && Count(m, kBehind) == (taken ? 1u : 0u) && (taken || std::ranges::none_of(m.steps, OfLibrary)), what + ": it, or what stands in for it");
			const auto   is_draw = [](const Machine::Step& s) { return s.kind == Machine::Draw; };
			const size_t draw = at(m, is_draw), work = at(m, [&](const Machine::Step& s) { return s.kind == Machine::Group && s.at == (taken ? kBehind : kInstead); });
			Check(std::ranges::count_if(m.steps, is_draw) == 1 && r.stats.draws == 1 && r.stats.ops[0x2D] == 1, what + ": the draw is there once");
			Check(draw > work + 2 && m.steps[work + 1].kind == Machine::Drain && m.steps[work + 2].kind == Machine::Barrier, what + ": behind the picture, which is done and visible");
			auto regs = m.steps[draw].regs;
			Check(m.steps[draw].at == kLastPassTable, what + ": it reads the table that it was given");
			regs[0x00c] = TitleValue(0x00c), regs[0x00d] = TitleValue(0x00d);
			Check(TitleRegisters(regs) && TitleRegisters(m.regs), what + ": everything else is the title's, and behind it that too");
			const auto   is_mark = [](const Machine::Step& s) { return s.kind == Machine::Passed; };
			const size_t passed = static_cast<size_t>(std::find_if(m.steps.begin() + static_cast<ptrdiff_t>(work), m.steps.end(), is_mark) - m.steps.begin()), done = at(m, [](const Machine::Step& s) { return s.kind == Machine::ImagesDone; });
			Check(done < m.steps.size() && done > draw && m.steps[done].at == 5, what + ": the images are let go behind the draw");
			const auto& points = r.segments[0].points;
			Check(std::ranges::count_if(points, [](const TrackerPoint& t) { return t.kind == TrackerPoint::Kind::UpscalerOutput && t.addr == kRetire; }) == 1 && passed < draw, what + ": and the commands before it");
			if (behind) Check(LastGroup(m).at == kTitleProgram && LastGroup(m).groups == 9 && TitleRegisters(LastGroup(m).regs), what + ": the title goes on");
			if (way == Way::Walk) {
				const uint32_t title_packets = (before ? plain : 0u) + 1u + (behind ? 1u : 0u);
				Check(r.stats.packets == title_packets + (taken ? commands : 0u), what + ": each packet counts once: " + std::to_string(r.stats.packets));
			}
			Check(!title.Shadowed() || TitleRegisters(m.s), what + ": S has the title's registers");
			g_up = {};
			title.Frame({}, {}, back);
			Check(LastGroup(m).at == kTitleProgram && TitleRegisters(LastGroup(m).regs), what + ": the next buffer has them");
		}
	}
}

// At a pass that runs behind what the boundary puts in, and whose step cannot be taken up again, a call has no place.
void TestOtherPlace() {
	Title       title(Way::Walk, true, false);
	const auto  call = MakeCall(Whole());
	const Words taa  = Cat({Sh(0x20c, {0x12345u, 0}), Dispatch(3)}); // (the stand-in's TAA)
	Ask(call);
	Check(title.t.Translate(taa).ok && std::string(call->answer.reason) == "the title's packet at this place runs after it", call->answer.Text());
}

// KYTY_QSSR_MEASURE: a GPU clock before its first command and one behind its last, also when a buffer was refused before.
void TestClocks() {
	g_library_ranges.Start(kStamps);
	for (const Way way: kWays) {
		Title title(way, true, false);
		title.cp.s.fill(0);
		const auto call = MakeCall(Whole());
		Ask(call);
		if (way == Way::Walk) { // a buffer that is refused behind the call, and comes again
			const Words wrong = Cat({kPssr, {0x12345678u}});
			Check(!title.Translate(title.t, wrong, 0, kPssr).ok, "no buffer for the GPU");
		}
		title.Frame(Cat({TitleSets(), Dispatch(7)}), kPssr, Dispatch(9));
		std::vector<size_t> clocks, work;
		for (size_t i = 0; i < title.cp.steps.size(); i++) {
			if (title.cp.steps[i].kind == Machine::Clock) clocks.push_back(i);
			if (OfLibrary(title.cp.steps[i])) work.push_back(i);
		}
		Check(work.size() == kDispatches && clocks.size() == 2 && clocks[0] + 2 == work.front() && clocks[1] == work.back() + 2 &&
		          title.cp.steps[clocks[1] - 1].kind == Machine::Drain && title.cp.steps[clocks[1]].at == title.cp.steps[clocks[0]].at + 8,
		      std::string(kWayNames[static_cast<int>(way)]) + ": the clocks are around its work");
		Check(TitleRegisters(title.cp.regs), "the registers with clocks");
		std::array<uint64_t, 2 * LibraryRanges::kSlots> read {};
		const size_t                                    slot = (title.cp.steps[clocks[0]].at - kStamps) / 16u;
		read[2 * slot] = 1000, read[2 * slot + 1] = 201000;
		float ms = 0;
		g_library_ranges.Read(read.data(), HostCallNow(), [&](float t) { ms = t; });
		Check(ms == 2.0f, "its time is read");
	}
	for (uint32_t why = 0; why < LibraryRanges::LostCount; why++) Check(g_library_ranges.TakeLost(static_cast<LibraryRanges::Lost>(why)) == 0, "none is lost");
}

// KYTY_NATIVE_GPU_WAIT_FUNCTIONS=345, which is read once in a process: this one was started for it. The GPU gets no wait for more or for less then, and one that the
// processor holds would cut the call in two.
int HeldWaits() {
	Words more = Wait(Label(), 2);
	more[1]    = (more[1] & ~7u) | 6u;
	for (const bool as_written: {false, true}) {
		for (const Way way: kWays) {
			Title title(way, true, false);
			title.cp.s.fill(0);
			title.t.SetWaitsVerbatim(as_written);
			const auto call = MakeCall(Cat({Program0(), Dispatch(1), Release(Label(), 3), more, Dispatch(2)}));
			Ask(call);
			title.Frame(Cat({TitleSets(), Dispatch(7)}), kPssr, Dispatch(9));
			Check(call->answer.Text() == (as_written ? "taken" : "refused: a diagnostic switch holds its waits on the processor"), "waits that are held: " + call->answer.Text());
			Check(Count(title.cp, kInstead) == (as_written ? 0u : 1u) && TitleRegisters(title.cp.regs), "waits that are held: the title goes on");
		}
	}
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	MakeLibrary();
	if (argc > 1) return HeldWaits();
	Check(std::system(("KYTY_NATIVE_GPU_WAIT_FUNCTIONS=345 '" + std::string(argv[0]) + "' held-waits").c_str()) == 0, "waits that are held");
	TestAllowed();
	TestRefused();
	TestWrites();
	for (const Way way: kWays) {
		for (const bool fast: {false, true}) {
			for (const bool split: {false, true}) TestPlaces(way, fast, split), TestBeforeADraw(way, fast, split);
		}
	}
	TestRefusedInFrame();
	TestFrameByFrame();
	TestOtherPlace();
	TestClocks();
	std::printf("NativeGpuLibraryCallTests: all passed\n");
	return 0;
}
