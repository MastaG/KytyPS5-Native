#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/onceTable.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "graphics/guest_gpu/gpu_defs.h"
#include "graphics/guest_gpu/guestQueues.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/shader/shader.h"
#include "kernel/memory.h"
#include "libs/agc.h"
#include "libs/errno.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <tuple>
#include <utility>
#include <vector>

// The words libs/agc.cpp's builders write. Each test says where its expected values come from: a console's own (obSCEne's report of a
// PS5 12.40, github.com/project-oops/obSCEne, report-20261014-004800.log; aKazm1's on a 13.00; our own probe's on a PS5 Pro 11.60, with
// the library not initialised), the packet's fields in Mesa's
// cp_pm4_table_data_gfx11.json. A test marked NOT CONFIRMED only pins what our builder writes. The arguments are our own.

namespace {

using namespace Libs::Graphics;

int g_failures = 0;

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "AgcBuildersTests: failed: %s\n", text);
		g_failures++;
	}
}

// Gen5::CommandBuffer's layout (libSceAgc's: 0x38 bytes); the type itself is private to libs/agc.cpp.
struct Cb {
	uint32_t* bottom      = nullptr;
	uint32_t* top         = nullptr;
	uint32_t* cursor_up   = nullptr;
	uint32_t* cursor_down = nullptr;
	void*     callback    = nullptr;
	void*     user_data   = nullptr;
	uint32_t  reserved_dw = 0;
};
static_assert(sizeof(Cb) == 0x38);

struct Buffer {
	std::vector<uint32_t> mem;
	Cb                    cb;
	explicit Buffer(uint32_t dw = 256): mem(dw, 0xdeadbeefu) {
		cb.bottom      = mem.data();
		cb.top         = mem.data() + dw;
		cb.cursor_up   = mem.data();
		cb.cursor_down = mem.data() + dw;
	}
	Gen5::CommandBuffer*   operator()() { return reinterpret_cast<Gen5::CommandBuffer*>(&cb); }
	[[nodiscard]] uint32_t Used() const { return static_cast<uint32_t>(cb.cursor_up - mem.data()); }
};

void Words(const Buffer& b, std::initializer_list<uint32_t> expected, const char* what) {
	uint32_t i = 0;
	bool     ok = b.Used() == expected.size();
	for (const uint32_t w: expected) {
		if (ok && b.mem[i] != w) {
			std::fprintf(stderr, "AgcBuildersTests: %s: word %u is 0x%08x, expected 0x%08x\n", what, i, b.mem[i], w);
			ok = false;
		}
		i++;
	}
	Check(ok, what);
}

const volatile void* At(uint64_t address) {
	return reinterpret_cast<const volatile void*>(address);
}
const volatile uint32_t* DwordAt(uint64_t address) {
	return reinterpret_cast<const volatile uint32_t*>(address);
}

void InitSubsystems() {
	static Common::Subsystems subsystems;
	Common::InitializeThreads();
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::Memory::Lifecycle>();
}

ShaderSemantic SemanticOf(uint32_t word) {
	ShaderSemantic s {};
	static_assert(sizeof(s) >= sizeof(word));
	s.semantic         = word & 0xffu;
	s.hardware_mapping = (word >> 8u) & 0xffu;
	s.is_f16           = (word >> 20u) & 0x3u;
	s.is_flat_shaded   = (word >> 22u) & 0x1u;
	s.is_custom        = (word >> 24u) & 0x1u;
	return s;
}

// aKazm1's four rows and the second slot (a PS5 13.00, AnyPS5 PR 27327): the pixel input's word, the vertex output's slot and
// SPI_PS_INPUT_CNTL_0 as the Create without a version and LinkShaders made it.
void TestInterpolants() {
	struct Row {
		uint32_t input, slot, value;
	};
	for (const Row& row: {Row {0x00000020u, 0, 0x000u}, Row {0x00400020u, 0, 0x420u}, Row {0x00400020u, 2, 0x422u},
	                      Row {0x01000020u, 0, 0x420u}, Row {0x01400020u, 0, 0x420u}}) {
		ShaderSemantic in  = SemanticOf(row.input);
		ShaderSemantic out = SemanticOf(0x20u | (row.slot << 8u));
		ShaderSpecialRegs specials {};
		specials.ge_cntl              = {Pm4::GE_CNTL, 0x1234u};
		specials.vgt_shader_stages_en = {Pm4::VGT_SHADER_STAGES_EN, 0x2000u};
		specials.vgt_gs_out_prim_type = {Pm4::VGT_GS_OUT_PRIM_TYPE, 2u};
		specials.ge_user_vgpr_en      = {Pm4::GE_USER_VGPR_EN, 0u};
		Shader gs {}, ps {};
		gs.type                 = static_cast<uint8_t>(Prospero::ShaderBinaryType::kGs);
		gs.specials             = &specials;
		gs.output_semantics     = &out;
		gs.num_output_semantics = 1;
		ps.input_semantics      = &in;
		ps.num_input_semantics  = 1;

		std::array<ShaderRegister, 32> regs {};
		Check(Gen5::AgcCreateInterpolantMappingFlat(regs.data(), &gs, &ps) == 0 && regs[0].offset == Pm4::SPI_PS_INPUT_CNTL_0 &&
		          regs[0].value == row.value && regs[31].offset == Pm4::SPI_PS_INPUT_CNTL_0 + 31u && regs[31].value == 31u,
		      "CreateInterpolantMapping: the measured value, the rest identity");
		std::array<ShaderRegister, 34> cx {};
		std::array<ShaderRegister, 3>  uc {};
		Check(Gen5::AgcLinkShaders(cx.data(), uc.data(), nullptr, &gs, &ps, 4u) == 0 && cx[0].offset == Pm4::SPI_PS_INPUT_CNTL_0 &&
		          cx[0].value == row.value && cx[31].value == 31u && cx[32].offset == Pm4::VGT_SHADER_STAGES_EN && cx[32].value == 0x2000u &&
		          cx[33].offset == Pm4::VGT_GS_OUT_PRIM_TYPE,
		      "LinkShaders: 32 interpolants, then the stages and the output primitive");
		std::array<ShaderRegister, 2> prim_cx {};
		std::array<ShaderRegister, 3> prim_uc {};
		Check(Gen5::AgcCreatePrimState(prim_cx.data(), prim_uc.data(), nullptr, &gs, 4u) == 0 &&
		          std::memcmp(prim_cx.data(), &cx[32], sizeof(prim_cx)) == 0 && std::memcmp(prim_uc.data(), uc.data(), sizeof(uc)) == 0,
		      "LinkShaders: the primitive state is CreatePrimState's");
	}
}

// Six kinds of input (smooth, flat, custom, both, and two of 16 bits) and two outputs, as all six exports answered on the Pro. There a
// register is named by a token until the library is initialised, so only the values are compared.
void TestInterpolantsOfThePro() {
	std::array<ShaderSemantic, 6> in {SemanticOf(0x00000020u), SemanticOf(0x00400020u), SemanticOf(0x01000020u),
	                                  SemanticOf(0x01400020u), SemanticOf(0x00500021u), SemanticOf(0x00600021u)};
	std::array<ShaderSemantic, 2> out {SemanticOf(0x00000220u), SemanticOf(0x00300321u)};
	Shader                        gs {}, ps {};
	gs.output_semantics     = out.data();
	gs.num_output_semantics = 2;
	ps.input_semantics      = in.data();
	ps.num_input_semantics  = 6;
	using Call = int(KYTY_SYSV_ABI*)(ShaderRegister*, const Shader*, const Shader*);
	struct Export {
		Call                    create, update;
		std::array<uint32_t, 6> values;
	};
	for (const Export& e: {Export {&Gen5::AgcCreateInterpolantMappingFlat, &Gen5::AgcUpdateInterpolantMappingFlat,
	                               {0x2u, 0x422u, 0x422u, 0x422u, 0x01180403u, 0x02080423u}},
	                       Export {&Gen5::AgcCreateInterpolantMapping, &Gen5::AgcUpdateInterpolantMapping,
	                               {0x2u, 0x402u, 0x422u, 0x422u, 0x01180403u, 0x02080423u}},
	                       Export {&Gen5::AgcCreateInterpolantMapping2, &Gen5::AgcUpdateInterpolantMapping2,
	                               {0x2u, 0x402u, 0x422u, 0x422u, 0x01180403u, 0x02080403u}}}) {
		std::array<ShaderRegister, 32> created {}, updated {};
		updated.fill({0xaaaau, 0xbbbbu});
		bool ok = e.create(created.data(), &gs, &ps) == 0 && e.update(updated.data(), &gs, &ps) == 0;
		for (uint32_t i = 0; i < 32u; i++) {
			const uint32_t made = i < 6u ? e.values[i] : i, changed = i < 6u ? e.values[i] : 0xbbbbu;
			if (created[i].value != made || updated[i].value != changed) {
				std::fprintf(stderr, "AgcBuildersTests: input %u: created 0x%x (0x%x), updated 0x%x (0x%x)\n", i, created[i].value, made,
				             updated[i].value, changed);
				ok = false;
			}
		}
		Check(ok, "the interpolants a PS5 Pro made");
	}
}

// An Update writes the Create's values and nothing past the inputs (the Pro, above). The plain one without inputs: 0, and the first four
// registers left alone (12.40, obSCEne's 166-agc/update-interpolant-mapping); the other two crash on the Pro without a pixel shader.
void TestUpdates() {
	ShaderSemantic in = SemanticOf(0x00400020u), out = SemanticOf(0x220u | 0x20u);
	Shader         gs {}, ps {};
	gs.output_semantics     = &out;
	gs.num_output_semantics = 1;
	ps.input_semantics      = &in;
	ps.num_input_semantics  = 1;
	std::array<ShaderRegister, 32> regs {}, update {};
	for (const auto& [create, change]: {std::pair {&Gen5::AgcCreateInterpolantMappingFlat, &Gen5::AgcUpdateInterpolantMappingFlat},
	                                    std::pair {&Gen5::AgcCreateInterpolantMapping, &Gen5::AgcUpdateInterpolantMapping},
	                                    std::pair {&Gen5::AgcCreateInterpolantMapping2, &Gen5::AgcUpdateInterpolantMapping2}}) {
		update.fill({0xaaaau, 0xbbbbu});
		Check(create(regs.data(), &gs, &ps) == 0 && change(update.data(), &gs, &ps) == 0 && update[0].offset == regs[0].offset &&
		          update[0].value == regs[0].value && update[1].offset == 0xaaaau,
		      "an update writes the create's values and no tail");
		update.fill({0xaaaau, 0xbbbbu});
		Check(change(update.data(), nullptr, nullptr) == 0 && update[0].offset == 0xaaaau, "an update without inputs writes nothing");
	}
}

// A PS5 12.40 (obSCEne, 166-agc/dcb-set-cf-reg) wrote header, offset and value like this for its own register; the offset field is 16
// bits wide (Mesa).
void TestSetCfRegister() {
	for (const auto& [offset, field, value]: {std::tuple {0x2c4u, 0x2c4u, 0x00c0ffeeu}, std::tuple {0x123456u, 0x3456u, 7u}}) {
		Buffer b;
		Check(Gen5::AgcDcbSetCfRegisterDirect(b(), {offset, value}) == b.mem.data(), "SetCfRegisterDirect returns its packet");
		Words(b, {0xc0016800u, field, value}, "SetCfRegisterDirect");
	}
}

// A PS5 12.40 (obSCEne, 166-agc/dcb-cond-exec) wrote the packet for a null address and no dwords.
void TestCondExecNull() {
	Buffer null, plain;
	Check(Gen5::AgcDcbCondExec(null(), nullptr, 0) == null.mem.data(), "CondExec takes a null address");
	Words(null, {0xc0032200u, 0u, 0u, 0u, 0u}, "CondExec with a null address");
	(void)Gen5::AgcDcbCondExec(plain(), DwordAt(0x5610001230ull), 0x24u);
	Words(plain, {0xc0032200u, 0x10001230u, 0x56u, 0u, 0x24u}, "CondExec");
}

// Word 1 has an engine field (bits 31:30, 1 the prefetch parser) in the graphics queue's packet and none in a compute queue's (Mesa).
void TestPrimeUtcl2() {
	Buffer dcb, acb;
	(void)Gen5::AgcDcbPrimeUtcl2(dcb(), 5u, 1u, 0x5612344000ull, 0x20u);
	(void)Gen5::AgcAcbPrimeUtcl2(acb(), 5u, 1u, 0x5612344000ull, 0x20u);
	Words(dcb, {0xc0035d00u, 0x4000000du, 0x12344000u, 0x56u, 0x20u}, "a DCB's PrimeUtcl2 names the prefetch parser");
	Words(acb, {0xc0035d00u, 0x0000000du, 0x12344000u, 0x56u, 0x20u}, "an ACB's PrimeUtcl2 names no engine");
}

// The Pro's words. CLEAR_STATE's command is 4 bits wide (Mesa).
void TestClearState() {
	for (const auto& [mode, word]: {std::pair {1u, 1u}, std::pair {0x25u, 5u}}) {
		Buffer b;
		Check(Gen5::AgcDcbClearState(b(), mode) == b.mem.data(), "ClearState returns its packet");
		Words(b, {0xc0001200u, word}, "ClearState");
	}
}

// The Pro's words, but for the versioned export.
void TestContextState() {
	{
		Buffer b;
		Check(Gen5::AgcDcbContextStateOpNoSave(b(), 1) == b.mem.data(), "ContextStateOp 1 returns its first packet");
		Words(b, {0xc0012800u, 0u, 0x80018001u, 0xc0001200u, 1u}, "ContextStateOp 1 without the save piece");
	}
	{
		Buffer b;
		Check(Gen5::AgcDcbContextStateOpNoSave(b(), 0x25u) == nullptr, "ContextStateOp above 3 answers null");
		Words(b, {0xc0001200u, 5u}, "ContextStateOp above 3");
	}
	{
		// The versioned export keeps the save piece: COND_EXEC first, 27 dwords.
		Buffer b;
		Check(Gen5::AgcDcbContextStateOp(b(), 1) == b.mem.data() && b.Used() == 27u && b.mem[0] == 0xc0032200u, "ContextStateOp_0100 as before");
	}
}

// NOT CONFIRMED on a console (G348): pins what ours writes.
void TestInactiveStream() {
	Buffer b;
	Check(Gen5::AgcDcbSetWorkloadStreamInactive(b(), 7) == nullptr && Gen5::AgcAcbSetWorkloadStreamInactive(b(), 7) == nullptr && b.Used() == 0,
	      "a stream that is not registered gets no marker");
	const char name[32] = "t";
	Check(Gen5::AgcDriverRegisterWorkloadStream(7, name) == 0 && Gen5::AgcDcbSetWorkloadStreamInactive(b(), 7) != nullptr && b.Used() == 9u &&
	          b.mem[2] == 0xcc000007u,
	      "a registered stream gets its marker");
	(void)Gen5::AgcDriverUnregisterWorkloadStream(7);
}

// The Pro's words. The widths are the packet's fields (Mesa).
void TestCondExecFields() {
	Buffer dcb, acb;
	(void)Gen5::AgcDcbCondExec(dcb(), DwordAt(0x5610001233ull), 0x4024u);
	(void)Gen5::AgcAcbCondExec(acb(), DwordAt(0x5610001233ull), 0x4024u);
	Words(dcb, {0xc0032200u, 0x10001230u, 0x56u, 0u, 0x24u}, "CondExec cuts its arguments");
	Words(acb, {0xc0032200u, 0x10001230u, 0x56u, 0u, 0x24u}, "an ACB's CondExec too");
}

// The Pro's words.
void TestIndexBufferOdd() {
	Buffer b;
	(void)Gen5::AgcDcbSetIndexBuffer(b(), 0x5610000101ull);
	Words(b, {0xc0012600u, 0x10000100u, 0x56u}, "SetIndexBuffer");
}

// The Pro's form: the packet alone.
void TestCbMemSemaphore() {
	Buffer b;
	(void)Gen5::AgcCbMemSemaphore(b(), At(0x561000123cull), 1, 1, 2);
	Words(b, {0xc0023900u, 0x10001238u, 0x56u, 0x40110000u}, "CbMemSemaphore");
}

// The Pro's words: only the end marker of a DCB's wait has header bit 2 set.
void TestMemSemaphore() {
	const auto* address = At(0x561000123cull);
	Buffer      dcb, acb, wait, signal;
	(void)Gen5::AgcDcbMemSemaphore(dcb(), address, 1, 1, 2);
	(void)Gen5::AgcAcbMemSemaphore(acb(), address, 1, 1, 2);
	Words(dcb, {0xc0027900u, 0x342u, 0xc9020056u, 0x1000123cu, 0xc0023900u, 0x10001238u, 0x56u, 0x40110000u}, "another operation in a DCB");
	Words(acb, {0xc0027900u, 0x342u, 0xc9020056u, 0x1000123cu, 0xc0023900u, 0x10001238u, 0x56u, 0x40110000u}, "another operation in an ACB");
	(void)Gen5::AgcDcbMemSemaphore(wait(), At(0x1000u), 0, 0, 7);
	(void)Gen5::AgcDcbMemSemaphore(signal(), At(0x1000u), 0, 1, 6);
	Words(wait, {0xc0027900u, 0x342u, 0xc9020000u, 0x1000u, 0xc0023900u, 0x1000u, 0u, 0xe0000000u, 0xc0017904u, 0x342u, 0xc9000000u}, "a wait");
	Check(signal.Used() == 11u && signal.mem[2] == 0xc9010000u && signal.mem[7] == 0xc0023900u, "a signal");
	Check(Gen5::AgcIsInternalDataPacket(wait.mem[0], &wait.mem[1]) && Gen5::AgcIsInternalDataPacket(signal.mem[0], &signal.mem[1]),
	      "the begin marker is known as one");
}

// The Pro's words. With cb_db_op bit 26 it writes another form, which ours has behind KYTY_AGC_DB_ACTION=1.
void TestAcquireMem() {
	struct Row {
		uint32_t cb_db_op, gcr_cntl;
	};
	for (const Row& row: {Row {0u, 0u}, Row {0x4000u, 0u}, Row {0x2000000u, 0u}, Row {0u, 0x100au}, Row {0x4000u, 0x100au}}) {
		Buffer b;
		(void)Gen5::AgcDcbAcquireMem(b(), 0, row.cb_db_op, row.gcr_cntl, At(0x5612345600ull), 0x1000u, 0xa0u);
		Words(b, {0xc0065800u, row.cb_db_op, 0x10u, 0u, 0x56123456u, 0u, 0xau, row.gcr_cntl}, "AcquireMem");
	}
}

// The Pro's words.
void TestCondWrite() {
	Buffer b, other;
	(void)Gen5::AgcCbCondWrite(b(), 3, 1, const_cast<volatile void*>(At(0x5610002220ull)), 0x11112222u, DwordAt(0x5630004440ull), 0x33334444u, 0x55556666u);
	(void)Gen5::AgcCbCondWrite(other(), 0xb, 0, const_cast<volatile void*>(At(0x5610002221ull)), 1u, DwordAt(0x5630004441ull), 2u, 3u);
	Words(b, {0xc0074500u, 0x113u, 0x30004440u, 0x56u, 0x33334444u, 0x55556666u, 0x10002220u, 0x56u, 0x11112222u}, "CondWrite");
	Words(other, {0xc0074500u, 0x13u, 0x30004441u, 0x56u, 2u, 3u, 0x10002221u, 0x56u, 1u}, "CondWrite, unaligned and a wide function");
}

// The Pro's words, before and after the two patches.
void TestAcbWaitOfThePro() {
	Buffer b;
	auto*  cmd = Gen5::AgcAcbWaitRegMem(b(), 0, 3, 0, At(0x5610001230ull), 0x1111u, 0xffffu, 0xa0u);
	Words(b, {0xc0027900u, 0x342u, 0xc8010056u, 0x10001230u, 0xc0053c00u, 0x13u, 0x10001230u, 0x56u, 0x1111u, 0xffffu, 0xau, 0xc0017900u, 0x342u, 0xc8000000u},
	      "an ACB's wait");
	Check(Gen5::AgcWaitRegMemPatchAddress(cmd, At(0x5630004440ull)) == 0 && Gen5::AgcWaitRegMemPatchReference(cmd, 0x2222u) == 0, "it is patched");
	Words(b, {0xc0027900u, 0x342u, 0xc8010056u, 0x30004440u, 0xc0053c00u, 0x13u, 0x30004440u, 0x56u, 0x2222u, 0xffffu, 0xau, 0xc0017900u, 0x342u, 0xc8000000u},
	      "an ACB's wait, patched");
}

// An ACB's wait carries its marker without header bit 2, a DCB's with it (a PS5 12.40, obSCEne's 166-agc/acb-wait-reg-mem and
// dcb-wait-reg-mem); the patch calls refused the ACB's.
void TestPatchAcbWait() {
	for (const uint8_t size: {uint8_t {0}, uint8_t {1}}) {
		Buffer b;
		auto*  cmd = Gen5::AgcAcbWaitRegMem(b(), size, 3, 0, At(0x1000u), 1u, ~0ull, 0);
		Check(cmd != nullptr && cmd[0] == 0xc0027900u && Gen5::AgcWaitRegMemPatchAddress(cmd, At(0x200002000ull)) == 0 && cmd[3] == 0x2000u &&
		          cmd[6] == 0x2000u && cmd[7] == 2u && Gen5::AgcWaitRegMemPatchReference(cmd, 9u) == 0 && cmd[8] == 9u,
		      "an ACB's wait takes a new address and reference");
	}
}

void TestQueues() {
	for (uint32_t queue = 0; queue < 0x200u; queue++) {
		const auto want = queue == 0u ? GuestQueueKind::Graphics : queue >= 0x20u && queue <= 0x58u ? GuestQueueKind::Compute : GuestQueueKind::Unknown;
		Check(GuestQueueKindOf(queue) == want && IsGuestComputeQueue(queue) == (want == GuestQueueKind::Compute), "the queue numbers");
	}
	// The submit entries with an empty buffer, which runs nothing. The compute calls refuse a number that is no compute queue; the calls
	// with a queue context take every number (an unknown one goes to the main graphics queue).
	uint32_t            word = 0;
	Gen5Driver::Packet  packet {&word, 0u, 0u, {}};
	uint32_t* const     buffers[1] = {&word};
	const uint32_t      sizes[1]   = {0u};
	constexpr int       invalid    = Libs::LibKernel::KERNEL_ERROR_EINVAL;
	for (const auto& [queue, compute]: {std::pair {0u, invalid}, std::pair {0x1fu, invalid}, std::pair {0x20u, 0}, std::pair {0x57u, 0},
	                                    std::pair {0x58u, 0}, std::pair {0x59u, invalid}, std::pair {0x100u, invalid}}) {
		uint32_t queue_context[2] = {0u, queue};
		Check(Gen5Driver::AgcDriverSubmitAcb(queue, &packet) == compute && Gen5Driver::AgcDriverSubmitMultiAcbs(queue, buffers, sizes, 1) == compute,
		      "SubmitAcb and SubmitMultiAcbs take compute queues only");
		Check(Gen5Driver::AgcDriverSubmitCommandBuffer(queue_context, &packet) == 0 &&
		          Gen5Driver::AgcDriverSubmitMultiCommandBuffers(queue_context, buffers, sizes, 1) == 0,
		      "SubmitCommandBuffer and its multi form take every number");
	}
}

// NOT CONFIRMED on a console, which fills with a shader: the packets here are ours. What they do is played back on the CPU.
void TestMemsetExclusive() {
	alignas(32) std::array<uint32_t, 64> memory {};
	const auto address = reinterpret_cast<uint64_t>(memory.data());
	const auto lo      = static_cast<uint32_t>(address);
	const auto hi      = static_cast<uint32_t>(address >> 32u);
	const std::array<uint32_t, 4> zeros {}, four {1, 2, 3, 4};
	{
		Buffer b;
		Check(Gen5::AgcCbMemsetExclusive(b(), memory.data(), zeros.data(), 0x107) == b.mem.data(), "the first packet is returned");
		Words(b, {0xc0055000u, 0xc0300000u, 0u, 0u, lo, hi, 0x100u}, "zeros are one DMA_DATA of an immediate, in whole patterns");
	}
	{
		Buffer     b;
		auto*      far   = reinterpret_cast<void*>(uint64_t {0x1000000000});
		const auto bytes = uint64_t {0x1fffe0} + 0x20;
		Check(Gen5::AgcCbMemsetExclusive(b(), far, zeros.data(), bytes) != nullptr, "a large fill");
		Words(b, {0xc0055000u, 0xc0300000u, 0u, 0u, 0u, 0x10u, 0x1fffe0u, 0xc0055000u, 0xc0300000u, 0u, 0u, 0x1fffe0u, 0x10u, 0x20u}, "a large fill goes on in a second packet");
	}
	for (const uint32_t bytes: {16u, 48u, 64u, 80u, 240u, 256u}) {
		Buffer b;
		memory.fill(0xeeeeeeeeu);
		Check(Gen5::AgcCbMemsetExclusive(b(), memory.data(), four.data(), bytes) == b.mem.data(), "a pattern of four dwords");
		bool ok = true;
		for (uint32_t i = 0; ok && i < b.Used();) {
			const uint32_t* p  = b.mem.data() + i;
			const uint32_t  dw = ((p[0] >> 16u) & 0x3fffu) + 2u;
			const uint32_t  op = (p[0] >> 8u) & 0xffu;
			if (op == Pm4::IT_WRITE_DATA) {
				ok = p[1] == 0x100500u && p[2] == lo && p[3] == hi;
				std::memcpy(memory.data(), p + 4, (dw - 4u) * 4u);
			} else {
				const uint64_t from = p[2] | (uint64_t {p[3]} << 32u), to = p[4] | (uint64_t {p[5]} << 32u);
				const uint32_t n = p[6] & 0x3ffffffu;
				ok = op == Pm4::IT_DMA_DATA && p[1] == 0xe0300000u && (p[6] >> 30u) == 1u && from + n <= to && to + n <= address + bytes;
				if (ok) {
					std::memcpy(reinterpret_cast<void*>(to), reinterpret_cast<const void*>(from), n);
				}
			}
			i += dw;
		}
		for (uint32_t i = 0; i < memory.size(); i++) {
			ok = ok && memory[i] == (i < bytes / 4u ? four[i % 4u] : 0xeeeeeeeeu);
		}
		Check(ok, "a pattern of four dwords fills just its bytes");
	}
	Buffer b;
	Check(Gen5::AgcCbMemsetExclusive(b(), memory.data(), zeros.data(), 15) == nullptr && Gen5::AgcCbMemsetExclusive(b(), nullptr, zeros.data(), 64) == nullptr &&
	          Gen5::AgcCbMemsetExclusive(b(), memory.data(), nullptr, 64) == nullptr && Gen5::AgcCbMemsetExclusive(nullptr, memory.data(), zeros.data(), 64) == nullptr &&
	          b.Used() == 0,
	      "nothing to fill, or nowhere: no packet");
}

void TestOnceTable() {
	using Table = Common::OnceTable<2>;
	Table t;
	Check(t.Note(0) == Table::Seen::New && t.Note(0) == Table::Seen::Before && t.Note(5) == Table::Seen::New && t.Note(5) == Table::Seen::Before,
	      "a key is new once");
	Check(t.Note(6) == Table::Seen::Full && t.Note(7) == Table::Seen::Before && t.Note(5) == Table::Seen::Before, "a full table says so once");
}

} // namespace

int main() {
	unsetenv("KYTY_AGC_WORDS");
	InitSubsystems();
	TestInterpolants();
	TestInterpolantsOfThePro();
	TestUpdates();
	TestSetCfRegister();
	TestCondExecNull();
	TestPrimeUtcl2();
	TestPatchAcbWait();
	TestClearState();
	TestContextState();
	TestInactiveStream();
	TestCondExecFields();
	TestIndexBufferOdd();
	TestCbMemSemaphore();
	TestMemSemaphore();
	TestAcquireMem();
	TestCondWrite();
	TestAcbWaitOfThePro();
	TestQueues();
	TestMemsetExclusive();
	TestOnceTable();
	if (g_failures != 0) {
		std::fprintf(stderr, "AgcBuildersTests: %d failed\n", g_failures);
		return 1;
	}
	std::puts("AgcBuildersTests: all passed");
	return 0;
}
