#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESAFEFORMS_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESAFEFORMS_H_

// Which PM4 a stock BC-250 CP runs as written.
//
// A graphics buffer (DCB) the stock gfx ring would run straight from guest memory, as an IB1 with CP shadowing in load
// mode, must not hold a form the stock CP runs otherwise than the title means it or a wait that may never be released:
// a hang with load shadowing is a MODE1 reset, and the board does not come back from it. Such a buffer goes to the
// forwarder instead. This module only reads: it walks a buffer by its headers, follows its INDIRECT_BUFFERs and
// chains, and names every dangerous form it meets with the reason. It knows nothing of the rest of Kyty
// (standard library only), so it runs off the board on recorded buffers (tests/NativeGpuSafeForms*.cpp).
//
// Three verdicts per buffer:
//   strict   any wait or REWIND with CACHE_POLICY LRU or STREAM is dangerous;
//   relaxed  a wait whose word only the GPU writes, earlier in the same buffer, with a value that releases it, and the
//            SDK barrier (below) are safe: the stock CP releases them as amdgpu's own fence waits are (a RELEASE_MEM
//            and a WAIT_REG_MEM on the same ring, through GL2);
//   any GPU  relaxed, and a wait on a word some other buffer's GPU work writes is safe too (another ring or a buffer
//            not yet submitted: the scan cannot see that it will run).
// The writer of a word is what the walk saw: nothing proves the CPU does not write it as well.

#include <unordered_set>
#include <unordered_map>
#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Libs::Graphics::NativeGpu::SafeForms {

enum class Ring : uint8_t {
	Dcb, // the gfx ring (amdgpu CS)
	Acb, // a compute queue (KFD)
};

// Every form the scan names, dangerous or not. FormInfo says why and under which rule it is dangerous.
enum Form : uint8_t {
	// Opcodes the stock CP does not run as the title means them.
	kMemSemaphore,    // 0x39
	kMultiInst,       // 0x3A
	kLodStats,        // 0x8E
	kOp6b,            // 0x6b
	kUnknownOpcode,   // an opcode outside the list the stock CP is known to run
	kNotType3,        // a type-0 or type-1 header
	kMultiIndirect,   // 0x2C / 0x38
	kEventIndex6,     // RELEASE_MEM / EVENT_WRITE EVENT_INDEX 6 with DATA_SEL outside {1, 2, 5}, on the gfx ring
	kGraphicsOnAcb,   // a graphics-only opcode in a compute buffer
	kPacketTruncated, // a packet running past the end of its buffer
	// Waits and REWIND (0x3C / 0x93 / 0x59), by who writes the polled word.
	kWaitCpu,           // LRU/STREAM, no GPU writer seen: the CPU or unknown
	kWaitGpuOther,      // LRU/STREAM, the GPU writes it in another buffer (another ring or queue)
	kWaitGpuUnproven,   // LRU/STREAM, the GPU writes it earlier in this buffer, but not a value known to release it
	kWaitGpuSame,       // LRU/STREAM, the GPU writes it earlier in this buffer, a value that releases it
	kSdkBarrier,        // the SDK barrier: label in a NOP, zeroed, RELEASE_MEM 1, 0x342 tag, wait == 1, tag 0
	kRewind,            // REWIND read with LRU/STREAM (the CPU sets its valid bit)
	kWaitBypass,        // a wait with NOA/BYPASS (the CP sees the CPU's write)
	kRewindBypass,      // a REWIND inside an IB with NOA/BYPASS
	// Registers.
	kRegisterSource,    // a wait on a register, COPY_DATA from a register or performance counter
	kRegisterDest,      // COPY_DATA into a register or performance counter
	kRegisterWrite,     // WRITE_DATA into a register outside context / SH / allowed UCONFIG (or any, on MEC)
	kDmaRegister,       // DMA_DATA with a register source or destination (SAS / DAS)
	kDmaPreopAcb,       // DMA_DATA of the previous atomic's result (SAS pre-op) in a compute buffer
	kSetConfig,         // 0x68
	kUconfigOff,        // 0x79 / 0x7A outside the allowed list
	kUconfigMarker,     // 0x79 on SQ_THREAD_TRACE_USERDATA_0..7 (the 0x342 tags) in a graphics buffer
	kUconfigMarkerAcb,  // the same in a compute buffer (or a WRITE_DATA to them)
	kTableUconfigOff,   // a 0x64 table that loads a UCONFIG register outside the allowed list
	kTableUnreadable,   // a 0x64 table the scan could not read
	// INDIRECT_BUFFER (0x3F, and COND_INDIRECT_BUFFER, its 14-dword form).
	kIndirectTitleForm, // a graphics IB or chain with VMID != 0 (the title's form, VMID 0xF)
	kIndirectAcb,       // any IB or chain in a compute buffer
	kIndirectUnreadable,// a target the scan could not read, a malformed one, or past the walk's limits
	// The rest.
	kIntRelease,        // RELEASE_MEM INT_SEL != 0 in a graphics buffer
	kContextControl,    // 0x28
	kClearStatePushPop, // CLEAR_STATE push or pop not paired inside the buffer, or nested
	kDispatchTunnelAcb, // a compute DISPATCH with initiator bit 13 (TUNNEL_ENABLE)
	kClockRead,         // COPY_DATA SRC_SEL 9 / RELEASE_MEM DATA_SEL 3
	kTagStandIn,        // a NOP standing in for a tag packet (StandInForTag): safe, counted
	// An opcode the stock CP has a handler for, banned (Opcode(op).why says why), one form per class.
	kOpDriverOwned,     // state the kernel driver owns
	kOpNotUnderstood,   // the stock handler's effect could not be told
	kOpNotProbed,       // runs on stock; not probed
	kOpNotTracked,      // changes state or memory the scan does not track yet
	kOpReadsRegister,   // the stock handler reads a register
	kOpStoppedRing,     // stopped the gfx ring when probed
	kOpHangs,           // the stock handler spins on it
	kFormCount
};

enum class Rule : uint8_t {
	Strict,
	Relaxed,
	AnyGpu,
};

struct FormInfo {
	const char* name;    // short, stable (the scanner's tables)
	const char* reason;  // why
	bool        strict;  // dangerous under Rule::Strict
	bool        relaxed; // dangerous under Rule::Relaxed
	bool        any_gpu; // dangerous under Rule::AnyGpu
};

const FormInfo& Info(Form f);
bool            Dangerous(Form f, Rule r);

// ---- Type-3 opcodes, from the stock CP's handlers ----
//
// Every opcode with a handler in the stock PFP or ME image runs as written, unless the table bans it with a reason.
// What makes an opcode need work or a ban is ours, not the CP's: register state the copy keeps (Options::keep_ctx, the
// draw state, the UCONFIG list), memory the GPU writes (BufferResult::gpu_writes), state the kernel driver owns, and
// control flow (skipping or repeating what follows).
enum class OpClass : uint8_t {
	NoHandler,     // no stock graphics handler, nothing of ours: an unknown opcode
	Known,         // known before the table: the scan and the forwarder take it form by form
	AsWritten,     // runs as written and touches none of the above (with Opcode::form: in the forms PacketClass takes)
	Tracked,       // runs as written; the scan and the forwarder note what it sets or writes (likewise)
	DriverOwned,   // banned: state the kernel driver owns
	NotUnderstood, // banned: the stock handler's effect could not be told
	NotProbed,     // banned: runs on stock; not probed
	NotTracked,    // banned: changes state or memory not tracked yet
	ReadsRegister, // banned: the stock handler reads a register (a register read from a user IB stopped the ring)
	StoppedRing,   // banned: stopped the gfx ring when probed
	Hangs,         // banned: the stock handler spins on it
};
constexpr bool Banned(OpClass c) {
	return c >= OpClass::DriverOwned;
}
const char* OpClassName(OpClass c);

struct Opcode {
	bool        gfx   = false;              // the stock PFP or ME has a handler
	bool        mec   = false;              // the stock MEC has one
	OpClass     cls   = OpClass::NoHandler; // on the gfx ring
	OpClass     other = OpClass::NoHandler; // form: the class of the forms not run (why names them)
	bool        form  = false;              // runs in some forms only (PacketClass)
	bool        acb   = false;              // runs in a compute buffer (else: graphics-only, or a compute handler not probed)
	const char* why   = "";                 // a ban's reason; with form, the forms refused and why
};
// The table's entry for an opcode (0..255).
const Opcode& OpcodeInfo(uint32_t op);
// Graphics-only: not run in a compute buffer (OpcodeInfo(op).acb), for an opcode the scan runs at all.
bool GraphicsOnly(uint32_t op);
// The class a packet of the opcode falls into on the gfx ring: its form decides for those with Opcode::form.
// `b` holds its body, `n` dwords. AsWritten / Tracked: runs; Known / NoHandler: the caller's.
OpClass PacketClass(uint32_t op, const uint32_t* b, uint32_t n);
// The form a banned class is named with (kOpDriverOwned ...), kFormCount for a class that runs.
Form ClassForm(OpClass c);
// SET_SH_REG_INDEX INDEX 3: the SH offsets whose value the stock ME ANDs with the kernel's CU mask.
bool CuMaskedSh(uint32_t reg);

struct Finding {
	uint64_t va;     // the packet's header
	uint64_t addr;   // the polled word, the IB target or the table, if any
	uint32_t detail; // per form: the register, the opcode's first body dword, the IB control, a REWIND's valid bit...
	Form     form;
	uint8_t  op;     // the opcode (0 for a non-type-3 header)
	bool     title;  // false: dwords libSceAgc's builders wrote (Options::hle says so)
};

// What the GPU writes in memory, as the walk saw it: bytes [lo, hi), by the packet at `va`.
struct GpuWrite {
	uint64_t lo, hi;
	uint64_t va    = 0;
	bool     block = false; // a WRITE_DATA of more than two dwords: one write, however long (titles build their data with it)
	bool     known = false; // not a block: every dword of [lo, hi) gets `value` (false: a timestamp, a copy, a counter)
	uint32_t value = 0;
};

// ---- The plan of a graphics buffer run from guest memory ----
//
// The buffer is cut into segments, runs of dwords the stock CP executes as written (each an IB2 from guest memory), and
// cuts between them: a packet the passthrough replaces with what the forwarder gives for it today, a packet the passthrough drops
// (INDIRECT_BUFFER, REWIND: their targets and what follows come as segments of their own), a point after a wait, or a
// gate the worker opens. The passthrough is Kyty's small buffer calling the segments in order; the title's memory is never
// written. Items in walk order, with the dwords each puts into the stream: segments and replaced packets together give
// the dwords the CP runs for the buffer, in its order.
//
// For the passthrough (measured on the board): a gate has to hold the PFP, not only the ME (the PFP fetches the next IB2 ahead of the
// CPU's write): WAIT_REG_MEM with ENGINE PFP, or an ACQUIRE_MEM right after it. After a gate the CPU may have written
// the segments that follow: an ACQUIRE_MEM GL2_INV over the 256-byte blocks holding them comes before their first call
// (write-back not needed). Bytes of a segment the GPU wrote before (a label in a command buffer) keep the GPU's value
// whatever the CPU writes there later, write-back and invalidation included: such a segment is refused (Refuse::GpuWrote).
enum class Item : uint8_t {
	Segment,       // dw dwords from va, as written
	// Cuts that replace their packet (dw = the packet, or the COND_EXEC and its range when `cond`).
	Interrupt,     // RELEASE_MEM with INT_SEL != 0: the forwarder's release and a tracker point; a flip when IsFlip
	WaitUntilSafe, // WaitUntilSafeForRendering's WAIT_REG_MEM_64 (== 0, BYPASS, then the end tag and its NOP): the flip logic's
	Context,       // CONTEXT_CONTROL and/or CLEAR_STATE push (1) / pop (2): Kyty's emulation through S and P
	GateWait,      // a wait on a word the CPU writes or no GPU work was seen writing: a stream gate the worker opens
	GateLod,       // GET_LOD_STATS: a gate, the report made by the helper
	Table,         // a register table (0x9F, 0x63, 0x64) the CP may not load as written (TableAsWritten): the forwarder's
	Packet,        // a packet the passthrough emits in its own form: DRAW_(INDEX_)INDIRECT_MULTI after PFP_SYNC_ME, a marker NOP on MEC
	// A COND_EXEC whose range has no layout as written or as one cut (an IB call in it, a wait the passthrough cuts at): the range's
	// items lie between the two, and the count in the passthrough is what the passthrough has for them.
	CondBegin,     // the COND_EXEC
	CondEnd,       // the end of its range (packet_dw 0): one filler dword
	// Cuts that drop their packet (dw = 0, packet_dw its size).
	Call,          // INDIRECT_BUFFER call: not run; its target follows as segments, then the caller
	Chain,         // INDIRECT_BUFFER chain: not run; its target follows, the caller does not come back
	Rewind,        // REWIND already valid at the scan: dropped
	GateRewind,    // REWIND not valid yet: a gate; the plan ends here, the rest is planned once it is valid
	// A point (dw = 0): the segment before it ends with a wait another ring's GPU work releases; the passthrough puts
	// PFP_SYNC_ME, the exit guard and a quiet tracker point after it.
	AfterWait,
	// (ours, sk-native-poc; Options::kyty_features) A Kyty NOP one of our features acts on, replaced by that feature's own
	// dwords (dw = the NOP, standing in for what the feature puts there). R_PSSR (kKytyNopPssr): the PSSR route.
	Feature,
	Count
};
// Kyty's NOP type (header bits 7:2) of a PSSR dispatch (Pm4::R_PSSR; libScePssr's HLE writes it).
constexpr uint32_t kKytyNopPssr = 0x1Bu;

// The stage of the direct path that first lays out the item: 2, 3 or 4.
uint32_t ItemStage(Item k);
const char* ItemName(Item k);

struct PlanItem {
	uint64_t va        = 0; // the segment's or the cut packet's first dword (the COND_EXEC when cond)
	uint64_t addr      = 0; // a wait's polled word, an IB's target, a REWIND's control dword, a release's address
	uint32_t dw        = 0; // dwords it puts into the stream (see Item)
	uint32_t packet_dw = 0; // the packet(s) it stands for in guest memory (a segment: dw)
	uint32_t detail    = 0; // the packet's first body dword (a wait's or IB's control, RELEASE_MEM's dword 2, CLEAR_STATE's command)
	uint32_t ctx       = 0; // Interrupt: the context id (RELEASE_MEM dword 7); Context: kSlotEmpty for a pop with nothing pushed; WaitUntilSafe: the dwords of its group, itself included;
	                        // GateWait: kGateRuns when Options::gate_runs took it
	Item     kind      = Item::Segment;
	uint8_t  op        = 0; // the packet's opcode (the COND_EXEC's range: the packet that made the cut)
	bool     cond      = false; // the cut is a COND_EXEC with all of its range (the cut packet sits inside it)
};
constexpr uint32_t kSlotEmpty = 1u; // PlanItem::ctx of a Context pop: the slot was empty (the pop does nothing then)
constexpr uint32_t kGateRuns  = 1u; // PlanItem::ctx of a GateWait: the GPU runs the wait (Options::gate_runs)

// A flip: an interrupt whose context id has bit 27 (a kernel context) and category 0.
constexpr bool IsFlip(const PlanItem& i) {
	return i.kind == Item::Interrupt && ((i.ctx >> 27u) & 1u) != 0 && ((i.ctx >> 20u) & 0x7fu) == 0u;
}

// A wait the plan cuts at: released at exit by a GPU write (AfterWait), or checked on the CPU before the gate opens (GateWait).
struct PlanWait {
	uint64_t va;      // the packet
	uint64_t addr;    // the polled word
	uint64_t ref;
	uint64_t mask;
	uint32_t control; // function [2:0], space [5:4], engine [8] (1: PFP), cache policy [26:25]
	bool     wide;    // WAIT_REG_MEM_64
	Item     kind;    // AfterWait or GateWait (Plan::waits); Segment or AfterWait (Plan::segment_waits)
	uint32_t packet_dw = 0; // the packet's dwords
	uint32_t item      = 0; // Plan::segment_waits: the segment (index into Plan::items) the packet lies in
};

// A register or CP draw state write of a segment's packet (Options::keep_ctx, keep_sh), for the copy the heads set from.
struct PlanReg {
	enum Space : uint8_t { kContext, kSh, kUconfig, kDraw };
	// kDraw fields (PlanDrawState's, one dword each).
	enum : uint32_t { kNumInstances, kIndexBaseLo, kIndexBaseHi, kIndexSize, kDrawBaseLo, kDrawBaseHi, kDispatchBaseLo, kDispatchBaseHi };
	uint32_t item  = 0; // the segment (index into Plan::items)
	uint32_t reg   = 0; // context and SH: offset from their base; UCONFIG: from 0xC000; kDraw: the field
	uint32_t value = 0;
	Space    space = kContext;
};

// State the CP does not shadow, as the buffer leaves it (EmitPreambleState's list): the head of a job sets it.
struct PlanDrawState {
	enum : uint32_t { kNumInstances = 1, kIndexBase = 2, kIndexSize = 4, kDrawBase = 8, kDispatchBase = 16 };
	uint32_t set           = 0; // which fields the buffer wrote
	uint32_t num_instances = 0;
	uint64_t index_base    = 0;
	uint32_t index_size    = 0;
	uint64_t draw_base     = 0;
	uint64_t dispatch_base = 0;
};

// Why a buffer cannot run from guest memory: the session stops with the reason.
enum class Refuse : uint8_t {
	None,
	Form,         // a dangerous form no cut stands for (Plan::form)
	CondRange,    // a COND_EXEC range without a layout (Plan::refuse_cond)
	CondIndirect, // COND_INDIRECT_BUFFER (AgcCbBranch): decided by the CP at run time
	ChainLoop,    // a chain to a buffer the chain went through already
	NotGraphics,  // a compute buffer: not planned here
	GpuWrote,     // a segment's packet (not a NOP's body) lies on bytes GPU work submitted before wrote (Options::gpu_wrote)
};
const char* RefuseName(Refuse r);

// Refuse::CondRange: what the range has no layout for, and the packet it was found at.
enum class CondWhy : uint8_t {
	None,
	Chain,        // a chain or an always-taken branch: where the CP goes on depends on the flag
	Gate,         // a REWIND not valid yet, or GET_LOD_STATS: the CPU has to act, only where the CP runs the range
	Overlap,      // a COND_EXEC in it whose range ends past it, with packets the passthrough replaces
	InsidePacket, // it ends inside a packet
	PastBuffer,   // the buffer ends before the range
};
const char* CondWhyName(CondWhy w);
struct CondRefusal {
	CondWhy  why = CondWhy::None;
	uint64_t at  = 0; // the packet
	uint64_t end = 0; // the range's end
	uint64_t buffer_va = 0, buffer_end = 0; // the buffer the COND_EXEC is in
};

struct RegWrite {
	uint32_t reg; // offset from 0xC000
	uint32_t value;
};

struct Plan {
	bool                  built = false;
	std::vector<PlanItem> items;
	std::vector<RegWrite> uconfig;     // UCONFIG writes on the allowed list, in walk order: 0x79, 0x7A, 0x64 tables, WRITE_DATA
	PlanDrawState         draw;
	std::vector<PlanWait> waits;       // AfterWait and GateWait, in walk order
	// Options::keep_ctx set: the memory waits segments hold outside a COND_EXEC's range (Segment: the waits the scan
	// proved GPU work releases, AfterWait), and the register writes the copy keeps, both in walk order with their segment.
	std::vector<PlanWait> segment_waits;
	std::vector<PlanReg>  regs;
	Refuse                refuse      = Refuse::None;
	Form                  form        = kFormCount; // Refuse::Form: which
	uint64_t              refuse_va   = 0;
	uint8_t               refuse_op   = 0;  // Refuse::Form: the packet's opcode, where a packet refused it
	CondRefusal           refuse_cond;         // Refuse::CondRange
	bool                  slot_pushed = false; // the push/pop slot after the buffer (Options::slot_pushed before it)
	bool                  partial     = false; // ends at a GateRewind
	bool                  stop_valid  = false; // ... at Options::stop_va, which was valid at the scan
	std::array<uint32_t, static_cast<size_t>(Item::Count)> counts {};
	uint64_t              segment_dw  = 0;     // dwords run as written
	uint64_t              cut_dw      = 0;     // dwords the passthrough replaces

	uint32_t Count(Item k) const { return counts[static_cast<size_t>(k)]; }
	// Runs from guest memory once step `stage` (2..4) lays out all of its items.
	bool Direct(uint32_t stage) const;
	// The first item step `stage` does not lay out yet, Item::Count if none.
	Item FirstLater(uint32_t stage) const;
	// As new, the vectors' storage kept for the next scan.
	void Clear();
};

std::string Describe(const PlanItem& i);
// Refuse::Form's form by name; a banned opcode's with the opcode and the table's reason.
std::string RefusedForm(const Plan& p);

// libSceAgc's UCONFIG reset table (ResetQueue op 4/0x800, SET_UCONFIG_REG_INDIRECT) starts with two (0xa2, 0) pairs.
// 0xC0A2 has no name in the stock register list and no SET of it from an IB has been tried.
// The table HLE writes therefore repeats its first other pair in their place: same size, same
// count, the packet in the buffer as libSceAgc writes it. `pairs` holds count {register, value} pairs; returns how many
// were replaced (0 when the table has no other register).
constexpr uint32_t kUconfigUnnamed = 0xa2u;
uint32_t ReplaceUnnamedUconfig(uint32_t* pairs, uint32_t count);

// (ours, sk-native-poc) The values of the context and SH registers the copy keeps (Options::keep_ctx, keep_sh) as the
// walk has them, ring state carried from buffer to buffer (Options::hook_regs). Offsets from their bases.
struct HookRegs {
	std::array<uint32_t, 1024> ctx {};
	std::array<uint32_t, 1024> sh {};
	// Since the last kHookCut or PSSR NOP: a kHookOnce draw cut, and the display buffers a draw was cut into.
	uint32_t                once_done = 0; // kHookOnce* bits
	uint32_t                disp_n    = 0;
	std::array<uint64_t, 8> disp_seen {};
	uint32_t                hl_n      = 0; // the same for kHookDisplayHlShift
	std::array<uint64_t, 8> hl_seen {};
};
// (ours) A draw or dispatch of a graphics buffer, for Options::hook_cut: its address and opcode, the shader (PS for a
// draw, CS for a dispatch) and the colour targets' bases from HookRegs (0: unknown or none).
constexpr uint32_t kHookCut          = 1u;
constexpr uint32_t kHookOnce         = 2u; // cut the first such draw since the last kHookCut or PSSR NOP (per kHookOnce* bit)
constexpr uint32_t kHookOnceB        = 4u; // ... a second such class
constexpr uint32_t kHookOnceC        = 8u; // ... a third
// Bits kHookDisplayHlShift + i: CB_COLORi in a display buffer, for a class whose first draw into each display buffer
// per boundary is cut, apart from the plain display note (kHookDisplayShift).
constexpr uint32_t kHookDisplayHlShift = 16u;
constexpr uint32_t kHookDisplayShift = 8u;
struct HookQuery {
	uint64_t va       = 0;
	uint32_t op       = 0;
	bool     dispatch = false;
	uint64_t shader   = 0;
	uint64_t cb[8] {};
	// The kept registers as the walk has them at this packet (Options::hook_regs; null without it), for hooks that
	// only observe (the depth-target note).
	const HookRegs* regs = nullptr;
};

// (ours, KYTY_FRAME_LEDGER) An observer of the draws' colour targets, ring state carried from buffer to buffer (Options::watch). Apart from
// HookRegs, whose cuts it must not change: it follows the context's push, pop and clear as well, and CB_TARGET_MASK. It adds no cut and no
// kept register: the plan is the same with it and without. The walk's normal path hands it the values of these registers where it reads
// them anyway, and a draw costs a test of two words unless one of its targets lies in a display buffer.
struct TargetWatch {
	struct Targets {
		std::array<uint32_t, 8> base {}, ext {}, info {};
		uint32_t                mask = ~0u; // not set yet: every target counts as written
	};
	Targets  now, saved;
	bool     pushed = false;
	uint32_t run    = 0;    // rises where the walk enters an IB or a chain: tells two runs of the same packets apart
	uint64_t from = 0, to = 0; // all display buffers lie in [from, to); set at a scan's start
	uint32_t look   = 0xffu; // slots whose target changed, as bits (a scan's start: all, the display buffers may have)
	uint32_t slots  = 0;     // those in a display buffer
	// The packets that run as written between two others are one stretch, which nothing comes into: of its draws into the same targets the
	// first is told alone. fresh: a new stretch, or a new target.
	bool     fresh = true;
	uint32_t told  = 0;
	// Which of these targets lie in a display buffer, as bits; 0 for a slot without one in [from, to).
	std::function<uint32_t(const uint64_t (&targets)[8])> display;
	// A draw into one, in the ring's order; targets: those addresses, 0 for the other slots.
	std::function<void(uint64_t va, uint32_t run, const uint64_t (&targets)[8])> draw;
	// The CP itself writes [lo, hi) there (DMA_DATA, WRITE_DATA), some of it in [from, to).
	std::function<void(uint64_t va, uint32_t run, uint64_t lo, uint64_t hi)> copy;

	static constexpr uint32_t kMask = 0x08Eu, kBase = 0x318u, kStride = 0xFu, kInfo = 4u, kExt = 0x390u, kEnd = 0x398u;
	static constexpr bool     HasMask(uint32_t reg, uint32_t count) { return reg <= kMask && kMask < reg + count; }
	static constexpr bool     HasTarget(uint32_t reg, uint32_t count) { return reg < kEnd && kBase < reg + count; }
	static constexpr bool     Wants(uint32_t reg) { // one of the registers Set takes
		return reg == kMask || (reg >= kExt && reg < kEnd) || (reg >= kBase && reg < kExt && ((reg - kBase) % kStride == 0u || (reg - kBase) % kStride == kInfo));
	}
	void Begin(uint64_t lo, uint64_t hi) {
		from  = lo;
		to    = hi;
		look  = 0xffu;
		fresh = true;
	}
	void Set(uint32_t reg, uint32_t value) {
		if (reg == kMask) {
			now.mask = value;
		} else if (reg >= kExt && reg < kEnd) {
			Change(now.ext[reg - kExt], value, reg - kExt);
		} else if (reg >= kBase && reg < kExt) {
			const uint32_t slot = (reg - kBase) / kStride, field = (reg - kBase) % kStride;
			if (field == 0u) {
				Change(now.base[slot], value, slot);
			} else if (field == kInfo) {
				Change(now.info[slot], value, slot);
			}
		}
	}
	void Change(uint32_t& at, uint32_t value, uint32_t slot) {
		look |= at != value ? 1u << slot : 0u;
		at = value;
	}
	// CLEAR_STATE's command, as the translator's context_state_op: 0 clear, 1 push, 2 pop, 3 push then clear. (After a clear libSceAgc
	// loads its defaults from a table, which the walk sees like any other.)
	void State(uint32_t operation) {
		look = 0xffu;
		if (operation == 1u || operation == 3u) {
			saved  = now;
			pushed = true;
		}
		if (operation == 0u || operation == 3u) {
			now = {};
		} else if (operation == 2u && pushed) {
			now    = saved;
			pushed = false;
		}
	}
	// The ring goes on behind packets nobody walked: which targets are set is not known until the next that is. A draw before that is not told,
	// rather than told of a target that may be long gone.
	void Forget() {
		now    = {};
		pushed = false;
		look   = 0xffu;
		fresh  = true;
	}
	void Copy(uint64_t va, uint64_t lo, uint64_t bytes) {
		if (copy && lo < to && from < lo + bytes) {
			copy(va, run, lo, lo + bytes);
		}
	}
	[[nodiscard]] bool Idle() const { return (look | slots) == 0u; } // no draw is of interest as long as no target changes
	void               Draw(uint64_t va) {
		if (!Idle()) {
			DrawInto(va);
		}
	}
	void DrawInto(uint64_t va) {
		uint64_t targets[8] {};
		if (look != 0u) {
			bool near = false;
			for (uint32_t i = 0; i < 8; i++) {
				const uint64_t at = ((now.info[i] >> 2u) & 0x1fu) != 0u ? Address(i) : 0u;
				targets[i]        = at >= from && at < to ? at : 0u;
				near              = near || targets[i] != 0u;
			}
			look  = 0u;
			slots = near ? display(targets) : 0u;
			fresh = true;
			if (slots == 0u) {
				return;
			}
		}
		uint32_t written = 0;
		for (uint32_t i = 0; i < 8; i++) {
			const bool into = ((slots >> i) & 1u) != 0u && ((now.mask >> (4u * i)) & 0xfu) != 0u;
			targets[i]      = into ? Address(i) : 0u;
			written |= into ? 1u << i : 0u;
		}
		told = fresh ? 0u : told;
		if ((written & ~told) != 0u) {
			told |= written;
			fresh = false;
			draw(va, run, targets);
		}
	}
	[[nodiscard]] uint64_t Address(uint32_t slot) const {
		return (static_cast<uint64_t>(now.base[slot]) << 8u) | (static_cast<uint64_t>(now.ext[slot] & 0xffu) << 40u);
	}
};

struct Options {
	Ring ring = Ring::Dcb;
	// ScanBuffer also builds BufferResult::plan (graphics buffers). Off: the scan is as before, the plan stays empty.
	bool plan = false;
	// A compute buffer's plan as well (else Refuse::NotGraphics): its segments, the waits they hold and the SH writes
	// they keep, for a buffer that goes to a compute queue as written (AcbDirect).
	bool acb_plan = false;
	// Every packet walked by itself, none a batch at a time: the same plan, slower (the tests compare the two).
	bool one_by_one = false;
	// Whether a push left the slot full before this buffer (Plan::slot_pushed of the one before it on the ring).
	bool slot_pushed = false;
	// The plan: true when GPU work submitted before this buffer wrote any of the bytes [lo, hi). A segment's packets on
	// such bytes refuse the buffer (Refuse::GpuWrote); NOP bodies do not count. Unset: nothing did.
	std::function<bool(uint64_t lo, uint64_t hi)> gpu_wrote;
	// Reads guest memory: returns the bytes it could read from va, at most `bytes`. Needed for IB targets and tables.
	std::function<size_t(uint64_t va, void* dst, size_t bytes)> read;
	// A pointer through which the `dwords` dwords at va stay readable for the scan (no copy), or nullptr: `read` copies
	// them. Unset: always `read`.
	std::function<const uint32_t*(uint64_t va, uint64_t dwords)> view;
	// True when the dword at va is libSceAgc's (only for Finding::title; nothing else depends on it).
	std::function<bool(uint64_t va)> hle;
	// True when GPU work outside this buffer releases this wait: writes its word with a value that meets it
	// (kWaitGpuOther; GpuReleasedWords::Releases). Unset: nobody does. A word some GPU work writes is not enough: a wait
	// whose releasing value comes from a CPU store has to stay a wait on the CPU, which sees its own store at once, while
	// the CP may poll a GL2 line that missed it.
	std::function<bool(uint64_t addr, bool wide, uint32_t function, uint64_t ref, uint64_t mask)> gpu_elsewhere;
	// The UCONFIG registers a graphics buffer may set as written (register offset from 0xC000). Unset: DefaultUconfigAllowed.
	std::function<bool(uint32_t reg)> uconfig_allowed;
	// The plan also records (Plan::regs, Plan::segment_waits) the context and SH registers set here (offsets from 0x400
	// always), from SETs and from 0x9F and 0x63 tables, the allowed UCONFIG ones and the CP draw state. Unset: none.
	const std::bitset<1024>* keep_ctx = nullptr;
	const std::bitset<1024>* keep_sh  = nullptr;
	// The REWIND at this address ends the plan, valid or not (a GateRewind): the job was cut there, and what follows it is
	// the next job's. 0: none.
	uint64_t stop_va = 0;
	// BufferScan: asked where the CP enters or leaves an IB or a chain, whether what is planned so far goes to the GPU now,
	// ahead of the rest. Unset: the buffer is planned whole.
	std::function<bool()> part;
	// (ours, #47) Asked with `part` set, for a memory wait whose word no GPU write of this buffer touched (kWaitCpu; its
	// control dword, address and width): whether the translator gives it to the GPU, whatever memory holds. The buffer may
	// then still go on in parts behind it: nothing of it is held on the CPU. Unset, or false: no part after the gate.
	std::function<bool(uint32_t control, uint64_t addr, bool wide)> gate_runs;
	// (ours) BufferScan: the same, asked first, but what is planned so far is to end its job, and the rest begins another. The registers and the CP's draw state
	// are set anew there, a predicate is not: never inside a SET_PREDICATION's range. Asked behind a cut of the plan as well. Unset: never.
	std::function<bool()> turn;
	// (ours) `turn` is asked behind a gate too. What is planned there is checked again as the gate opens, like all that follows a gate in its own part:
	// BufferResult::behind_gate tells of such a part.
	bool turn_gated = false;
	// (ours) A part is taken only once it has something that runs, and a buffer's first only once it has a segment: its layout has no span without one, and
	// the translator then takes the whole buffer. A REWIND that is valid runs nothing. Off: any item but a call or a chain counted, that REWIND too.
	bool part_runs = false;
	// (ours, sk-native-poc) Kyty NOPs our features act on become Item::Feature cuts (now: R_PSSR). Off: they stay in
	// their segment (a plain NOP to the CP), as before.
	bool kyty_features = false;
	// (ours, G69) SH registers (offsets from 0x2c00) a fix of ours rewrites in the title's writes (the geometry CU mask on
	// SPI_SHADER_PGM_RSRC3_GS): a graphics buffer's SET_SH_REG / SET_SH_REG_INDEX that covers one is cut, so the
	// translator's walk rewrites it (Pm4Translator::PatchSh) instead of the CP running it as written. Null: none.
	const std::bitset<1024>* cut_sh = nullptr;
	// (ours) The same for context registers (offset from 0xA000): a graphics buffer's SET_CONTEXT_REG that covers one is
	// cut, and a 0x9F table holding one is the translator's to load (Item::Table). For PA_SC_SHADER_CONTROL when the
	// PS5's register override has to be put into each write (no kyty-lodhw helper programs the CP's CAM). Null: none.
	const std::bitset<1024>* cut_ctx = nullptr;
	// (ours) A graphics buffer's memory wait that GPU work earlier in the same buffer releases (kWaitGpuSame) is cut
	// instead of run inside its segment: the translator's walk then gives it what every GPU wait of a shadowing job
	// gets, CP shadowing off around it and an exit guard after it, so a job that hangs there can be stopped and
	// leaves the CP outside a shadow region for amdgpu's reset. Costs a span per wait.
	bool cut_inline_waits = false;
	// (ours, sk-native-poc) Plan::regs keeps one write per register in a segment, the last: the copy is set from them at
	// the segment's end, where that is its state. Off: every write, in order (the CP draw state is always one).
	bool kept_last = false;
	// (ours, sk-native-poc) A draw or dispatch of a graphics buffer the predicate names becomes an Item::Feature cut, so
	// the translator walks it in the stream and its hooks act on it (frame generation's HUD-less and HDR passes, the
	// upscalers' TAA and composite routes). hook_regs: the ring's register values before the buffer, read for the
	// predicate and left as the buffer leaves them (the registers kept, so keep_ctx / keep_sh must hold the ones the
	// predicate reads: SH 0x008/0x009 and 0x20C/0x20D, CB_COLORn_BASE and BASE_EXT). Unset: no such cuts.
	// The predicate's answer: kHookCut, or the colour targets (bit i: CB_COLORi) that lie in a display buffer, shifted by
	// kHookDisplayShift: of those, the walk cuts the first draw into each display buffer since the last other feature cut.
	const std::function<uint32_t(const HookQuery&)>* hook_cut  = nullptr;
	HookRegs*                                    hook_regs = nullptr;
	TargetWatch*                                 watch     = nullptr; // (ours) a graphics buffer's draws are told to it
	uint32_t max_depth  = 8;         // IB and COND_IB nesting
	uint64_t max_dwords = 1u << 26u; // dwords walked in all, before the walk gives up (kIndirectUnreadable)
};

struct BufferResult {
	std::vector<Finding>                findings;
	std::array<uint32_t, kFormCount>    counts {};
	std::vector<GpuWrite>               gpu_writes; // in walk order
	uint64_t                            dwords  = 0; // walked
	uint32_t                            targets = 0; // IB and chain targets entered
	// (ours, G69) The walk met a DMA_DATA without CP_SYNC: the copy can still be landing when a release or the job's
	// fence after it fires (Pm4Translator's cp_dma_idle; a segment run as written hides the packet from its walk).
	bool                                dma_unsynced = false;
	// The part begins behind a gate of a part before it (Options::turn_gated): the CPU may write its segments until that gate opens.
	bool                                behind_gate = false;
	// (ours, G69) Memory WRITE_DATAs the walk met that the translator's walk would rewrite: without WR_CONFIRM (it sets
	// the bit on the gfx ring) and with ENGINE_SEL the constant engine (it makes them the micro engine's). In a segment
	// they run as the title wrote them, as on the PS5; counted so a title that has them is known.
	uint32_t                            wd_unconfirmed = 0;
	uint32_t                            wd_ce          = 0;
	Plan                                plan;        // Options::plan

	bool Has(Form f) const { return counts[f] != 0; }
	bool Dangerous(Rule r) const;
	// The first dangerous finding under r, or nullptr.
	const Finding* FirstDangerous(Rule r) const;
	// As new, the vectors' storage kept for the next scan.
	void Clear();
};

// The UCONFIG registers Pm4Forwarder::UconfigAllowed passes on the gfx ring with its defaults (probes uconfig-w and
// AgcInit's reset defaults): what a graphics buffer may set as written.
bool DefaultUconfigAllowed(uint32_t reg);
// SQ_THREAD_TRACE_USERDATA_0..7: libSceAgc's 0x342 / 0x343 tags.
constexpr bool UconfigMarker(uint32_t reg) {
	return reg >= 0x340u && reg <= 0x347u;
}

// ---- libSceAgc's tags in a compute buffer ----
//
// libSceAgc writes profiler tags around its packets: a SET_UCONFIG_REG of SQ_THREAD_TRACE_USERDATA_2 (0x342; with a
// second value, USERDATA_3 too) and, for a longer payload, a WRITE_DATA to register 0xc343 (one address). A compute
// queue on the stock MEC stops on a write to those registers. In a compute buffer the builders therefore write a NOP of
// the same size in place of each such packet, with the packet's body unchanged: nothing reaches the registers (no
// thread trace runs, so the write did nothing either), the buffer keeps libSceAgc's size and layout, and whatever finds
// a packet by its body (the packet patchers, WaitUntilSafeForRendering's form) finds it in either form.
//
// The stand-in is a plain NOP (header bits 7:0 zero, as AgcCbNop's) told from any other by its first body dword: the
// tag register 0x342 (SET_UCONFIG_REG form), or WRITE_DATA's control 0x06010000 followed by register 0xc343. No other
// NOP libSceAgc or Kyty writes starts so: AgcCbNop leaves its body as it was, Kyty's own NOPs carry a type in bits 7:2.
constexpr uint32_t kTagRegister        = 0x342u;      // SQ_THREAD_TRACE_USERDATA_2
constexpr uint32_t kTagPayloadControl  = 0x06010000u; // WRITE_DATA: one address, to a register, WR_CONFIRM
constexpr uint32_t kTagPayloadRegister = 0xc343u;     // SQ_THREAD_TRACE_USERDATA_3, as WRITE_DATA addresses it

// The NOP header that stands in for a tag packet with header h: the same size.
constexpr uint32_t TagStandInHeader(uint32_t h) {
	return 0xc0001000u | (h & 0x3fff0000u);
}
constexpr bool PlainNop(uint32_t h) {
	return (h & ~0x3fff0000u) == 0xc0001000u;
}
// A tag packet as libSceAgc writes it: SET_UCONFIG_REG of 0x342 with one or two values (header bit 2 either way).
// `b` holds the body, `n` dwords of it readable.
constexpr bool TagAsWritten(uint32_t h, const uint32_t* b, size_t n) {
	const uint32_t len = ((h >> 16u) & 0x3fffu) + 1u;
	return (h & ~0x3fff0004u) == 0xc0007900u && (len == 2u || len == 3u) && n >= 1 && b[0] == kTagRegister;
}
// Its stand-in: a plain NOP of 3 or 4 dwords whose body starts with 0x342.
constexpr bool TagStandIn(uint32_t h, const uint32_t* b, size_t n) {
	const uint32_t len = ((h >> 16u) & 0x3fffu) + 1u;
	return PlainNop(h) && (len == 2u || len == 3u) && n >= 1 && b[0] == kTagRegister;
}
// Either form.
constexpr bool Tag(uint32_t h, const uint32_t* b, size_t n) {
	return TagAsWritten(h, b, n) || TagStandIn(h, b, n);
}
// The WRITE_DATA of a tag's payload to 0xc343, and its stand-in.
constexpr bool TagPayloadAsWritten(uint32_t h, const uint32_t* b, size_t n) {
	return (h & ~0x3fff0004u) == 0xc0003700u && n >= 3 && b[0] == kTagPayloadControl && b[1] == kTagPayloadRegister && b[2] == 0u;
}
constexpr bool TagPayloadStandIn(uint32_t h, const uint32_t* b, size_t n) {
	return PlainNop(h) && n >= 3 && b[0] == kTagPayloadControl && b[1] == kTagPayloadRegister && b[2] == 0u;
}

// The packet at p (`n` dwords readable from it) in its compute-buffer form: a SET_UCONFIG_REG of SQ_THREAD_TRACE_USERDATA_0..7
// or a WRITE_DATA to registers 0xc340..0xc347 becomes its stand-in, in place. Returns whether it did.
inline bool StandInForTag(uint32_t* p, size_t n) {
	if (n < 3 || (p[0] >> 30u) != 3u) {
		return false;
	}
	const uint32_t h   = p[0];
	const uint32_t op  = (h >> 8u) & 0xffu;
	const uint32_t len = ((h >> 16u) & 0x3fffu) + 2u;
	if (len > n) {
		return false;
	}
	bool tag = false;
	if (op == 0x79u && len >= 3u) {
		const uint32_t reg = p[1] & 0xffffu;
		tag                = (p[1] >> 16u) == 0u && UconfigMarker(reg) && UconfigMarker(reg + (len - 3u));
	} else if (op == 0x37u && len >= 5u) {
		const uint32_t dst  = (p[1] >> 8u) & 0xfu;
		const uint32_t span = ((p[1] >> 16u) & 1u) != 0 ? 1u : len - 4u;
		tag                 = dst == 0u && p[3] == 0u && p[2] >= 0xc340u && p[2] + span <= 0xc348u;
	}
	if (tag) {
		p[0] = TagStandInHeader(h);
	}
	return tag;
}

// DISPATCH_INITIATOR bit 13: TUNNEL_ENABLE to the stock MEC, while the MEC a title is built for ignores it. A dispatch in
// a compute buffer gets its initiator without it.
constexpr uint32_t kDispatchTunnel = 1u << 13u;
constexpr uint32_t ComputeInitiator(uint32_t initiator) {
	return initiator & ~kDispatchTunnel;
}

// A compute buffer runs on its queue as written once step `stage` is in: 1, the builders' forms above (the tags and
// bit 13); waits whose word the GPU writes, in the buffer or elsewhere, go as written (a stuck compute queue is
// destroyed at exit without harm). 2, also the ring-level forms: an IB or chain laid out as ring entries, a gate
// before a wait on a word the CPU writes and at a REWIND.
bool AcbDirect(const BufferResult& r, uint32_t stage);

// A whole buffer from va, `dwords` long, with what it calls and chains to.
BufferResult ScanBuffer(uint64_t va, uint32_t dwords, const Options& opt);
// The same into `res` (cleared first): a scan per buffer reuses its storage, a fresh one faults its pages in every time.
void ScanBuffer(uint64_t va, uint32_t dwords, const Options& opt, BufferResult* res);

// A buffer's scan taken in parts (Options::part), each planned as a buffer of its own while the walk keeps what it knows
// of the ones before. Options and storage live here between the parts.
class BufferScan {
public:
	BufferScan();
	~BufferScan();
	BufferScan(const BufferScan&)            = delete;
	BufferScan& operator=(const BufferScan&) = delete;
	// Plans the buffer up to its first part's end. True when there is more after it (Next).
	bool Begin(uint64_t va, uint32_t dwords, Options opt);
	// The part after the last one, over its Result.
	bool                              Next();
	[[nodiscard]] const BufferResult& Result() const;
	// What the CP had left to run where the part Next gave last begins: the rest of each buffer it is in, the outermost
	// first. The CP runs the last one to its end, then goes on in the one before it.
	struct Tail {
		uint64_t va     = 0;
		uint32_t dwords = 0;
		uint32_t depth  = 0; // calls the CP is in
	};
	[[nodiscard]] const std::vector<Tail>& From() const;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

// One packet out of its buffer (no writers known: a wait is kWaitCpu; no reader: a 0x64 table is unreadable unless
// opt.read is set). `packet` is the header and its body; returns the forms found in it.
std::vector<Finding> ClassifyPacket(std::span<const uint32_t> packet, uint64_t va, const Options& opt);

std::string Describe(const Finding& f);

// The dwords GPU work wrote with a value known when its buffer was scanned, for Options::gpu_elsewhere: the two values
// seen last for each. A wait is the GPU's to run (as written, with no check after it) only when one of them meets it.
// A word whose wait the GPU then did not pass although memory met it is demoted (Demote): a CPU store released it, and
// its waits are the CPU's from then on. Bounded: at `max` words the values are forgotten (waits read as CPU waits until
// the writes are seen again); the demoted words are kept apart, at most kDemotedMax, emptied when full.
class GpuReleasedWords {
public:
	explicit GpuReleasedWords(size_t max = 1u << 18u): m_max(max) {}
	GpuReleasedWords(const GpuReleasedWords&)            = delete; // m_last points into m_words
	GpuReleasedWords& operator=(const GpuReleasedWords&) = delete;
	// (ours, #47) KYTY_NATIVE_GPU_WORDS_TABLE: the words live in a fixed table of m_max entries (sets of four, by address)
	// instead of the map. A new word takes the place of the one in its set not written for longest, so no Note ever costs
	// more than one set. That bounds how many words are kept, not how old one gets. The map forgets all its words at once when full: a quarter of a million nodes freed in one Note,
	// with the submitting thread waiting. Changing over forgets the words; true: it did change.
	bool SetTable(bool on);
	// The dword at `addr` (4-byte aligned) written by the GPU; `known` false: with a value not known here (kept as written).
	void Note(uint64_t addr, bool known, uint32_t value);
	void Demote(uint64_t addr, bool wide);
	[[nodiscard]] bool   Releases(uint64_t addr, bool wide, uint32_t function, uint64_t ref, uint64_t mask) const;
	[[nodiscard]] size_t Size() const { return m_used; }
	[[nodiscard]] size_t Demoted() const { return m_demoted.size(); }

	static constexpr size_t kDemotedMax = 4096;

private:
	struct Word {
		uint32_t v[2]  = {};
		uint8_t  n     = 0;
		bool     noted = false; // the map: this half of its Pair has been noted (with a value known or not)
	};
	// The map's entry: the two dwords of eight aligned bytes. A 64-bit label is noted as two dwords, one after the other;
	// both are in one entry, and the second Note finds it in m_last without a search.
	struct Pair {
		Word w[2];
	};
	// SetTable: a word and its address (0: a free entry), and when it was noted last.
	struct Entry {
		uint64_t addr = 0;
		Word     w;
		uint32_t at = 0;
	};
	static constexpr size_t kWays = 4;
	[[nodiscard]] size_t      SetOf(uint64_t a) const;
	[[nodiscard]] const Word* Find(uint64_t a) const;
	Word&                     Place(uint64_t a);

	size_t                                 m_max;
	std::vector<Entry>                     m_table; // empty: the map is in use
	size_t                                 m_used = 0; // the words noted, in either form
	uint32_t                               m_tick = 0; // Notes so far (wraps: ages are differences)
	std::unordered_map<uint64_t, Pair>     m_words;            // by address / 8
	Pair*                                  m_last     = nullptr; // Place's last entry (entries stay in place until a clear)
	uint64_t                               m_last_key = 0;
	std::unordered_set<uint64_t>           m_demoted;
};

// The bytes GPU work of earlier buffers wrote (BufferResult::gpu_writes), for Options::gpu_wrote: each byte with its
// latest write, the scan that found it numbered by the caller (`mark`, from 1, growing), its frame and packet.
//
// A GPU write puts a dirty line in GL2. A CPU store to the same byte while the line is dirty is lost: the write-back
// puts the GPU's bytes over it, and a CP fetch then gets the GPU's value (the bytes next to it keep the CPU's). The
// write-back at the end of the writer's buffer (its last tracker release writes GL2 back) ends that: a CPU store after
// it stays, and the next buffer's cache invalidation drops the old line, so what the CP fetches is what the CPU reads.
// Only writes of buffers the GPU has not finished (mark above the caller's `finished`) can still overwrite what the CPU
// wrote since; older ones are history. Merged per mark, never across marks.
class GpuWrittenBytes {
public:
	struct Write {
		uint64_t lo = 0, hi = 0;
		uint64_t mark   = 0;
		uint64_t frame  = 0;
		uint64_t packet = 0; // the writing packet's address
	};
	void Note(uint64_t lo, uint64_t hi, uint64_t mark, uint64_t frame, uint64_t packet);
	// The lowest range overlapping [lo, hi) written by a scan after `finished` (0: any).
	[[nodiscard]] bool First(uint64_t lo, uint64_t hi, uint64_t finished, Write* out = nullptr) const;
	// Drops every range of scans up to `finished`; returns how many. Asked at every scan, while the GPU finishes a buffer now and
	// then: when no range can be that old it does not walk them.
	size_t DropFinished(uint64_t finished);
	// The same now and then, for a caller that names `finished` to First, which passes over the finished ranges itself: they cost room, not
	// answers. Once the oldest is kDropScans behind, about a frame, or when there are twice as many ranges as the last time left.
	size_t DropSome(uint64_t finished) {
		if (finished < m_oldest || (finished - m_oldest < kDropScans && m_ranges.size() < m_drop_at)) {
			return 0;
		}
		const size_t gone = DropFinished(finished);
		m_drop_at         = std::max<size_t>(1024, 2 * m_ranges.size());
		return gone;
	}
	static constexpr uint64_t kDropScans = 64;
	[[nodiscard]] size_t Size() const { return m_ranges.size(); }
	void                 Clear() {
		m_ranges.clear();
		m_oldest = UINT64_MAX;
	}

private:
	struct Range {
		uint64_t hi, mark, frame, packet;
	};
	size_t                    m_drop_at = 1024; // DropSome
	uint64_t                  m_oldest = UINT64_MAX; // no range's mark is below it (a range that goes may leave it too low)
	std::map<uint64_t, Range> m_ranges; // by first byte, disjoint
};

} // namespace Libs::Graphics::NativeGpu::SafeForms

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESAFEFORMS_H_
