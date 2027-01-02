// The call stack of a crash report (loader/stackWalk.h): against the C library's own unwinder in this program, by what a caller kept in its
// registers, and with tables that are missing, damaged or unreadable.
#include "loader/stackWalk.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <random>
#include <sys/auxv.h>
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>

namespace {
using namespace Loader::StackWalk;

int  g_failed = 0;
void Check(bool ok, const char* what) {
	std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
	g_failed += ok ? 0 : 1;
}

Registers  g_at_fault;
void*      g_expected[64];
int        g_expected_count = 0;

void OnFault(int /*signal*/, siginfo_t* /*info*/, void* native) {
	const auto*   r     = static_cast<ucontext_t*>(native)->uc_mcontext.gregs;
	constexpr int FROM[] = {REG_RAX, REG_RDX, REG_RCX, REG_RBX, REG_RSI, REG_RDI, REG_RBP, REG_RSP, REG_R8,
	                        REG_R9,  REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15, REG_RIP};
	g_at_fault = {};
	for (int i = 0; i < REGISTERS; i++) {
		g_at_fault.Set(static_cast<Register>(i), static_cast<uint64_t>(r[FROM[i]]));
	}
}

// What the process cannot read is refused, as the emulator's own reader does.
bool Plain(uint64_t from, void* to, size_t size) {
	iovec local {to, size};
	iovec remote {reinterpret_cast<void*>(from), size};
	return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
}

// Whether [from, from + size) lies in [start, end), for any `from`: a damaged table may lead to the very end of memory.
bool Within(uint64_t from, size_t size, uint64_t start, uint64_t end) {
	return from >= start && from < end && size <= end - from;
}

using Look = void (*)();

} // namespace

// Two functions that each keep known numbers in registers a callee has to put back; the inner one crashes.
extern "C" void StackWalkMiddle();
asm(R"(
	.text
	.p2align 4
	.type StackWalkInnermost,@function
StackWalkInnermost:
	.cfi_startproc
	pushq %rbx
	.cfi_def_cfa_offset 16
	.cfi_offset %rbx, -16
	pushq %r12
	.cfi_def_cfa_offset 24
	.cfi_offset %r12, -24
	pushq %r14
	.cfi_def_cfa_offset 32
	.cfi_offset %r14, -32
	movq $0x3333, %rbx
	movq $0x3334, %r12
	movq $0x3335, %r14
	ud2
	popq %r14
	.cfi_def_cfa_offset 24
	popq %r12
	.cfi_def_cfa_offset 16
	popq %rbx
	.cfi_def_cfa_offset 8
	ret
	.cfi_endproc
	.size StackWalkInnermost, .-StackWalkInnermost

	.p2align 4
	.globl StackWalkMiddle
	.type StackWalkMiddle,@function
StackWalkMiddle:
	.cfi_startproc
	pushq %rbx
	.cfi_def_cfa_offset 16
	.cfi_offset %rbx, -16
	pushq %r14
	.cfi_def_cfa_offset 24
	.cfi_offset %r14, -24
	subq $2008, %rsp
	.cfi_def_cfa_offset 2032
	movq %rsp, %rdi # (empty, so that a search finds nothing that earlier calls left here)
	xorl %eax, %eax
	movl $251, %ecx
	rep stosq
	movq $0x2222, %rbx
	movq $0x2223, %r14
	call StackWalkInnermost
	addq $2008, %rsp
	.cfi_def_cfa_offset 24
	popq %r14
	.cfi_def_cfa_offset 16
	popq %rbx
	.cfi_def_cfa_offset 8
	ret
	.cfi_endproc
	.size StackWalkMiddle, .-StackWalkMiddle
)");

namespace {

[[gnu::noinline]] void Outer() {
	g_expected_count = backtrace(g_expected, 64); // (Outer itself and its callers)
	StackWalkMiddle();
	asm volatile("" : : : "memory");
}

Frame g_frames[64];
int   g_depth = 0;
Look  g_look  = nullptr;

void OnTrap(int signal, siginfo_t* info, void* native) {
	OnFault(signal, info, native);
	g_look();
	auto* registers = static_cast<ucontext_t*>(native)->uc_mcontext.gregs;
	registers[REG_RIP] += 2; // behind ud2
}

int ByHost() {
	return Walk(g_at_fault, FindHostModule, Plain, g_frames, 64);
}

void TestAgainstLibrary() {
	g_look = [] { g_depth = ByHost(); };
	Outer();
	Check(g_expected_count >= 4 && g_depth == g_expected_count + 2, "the chain reaches the start of the program");
	// frames: Innermost, Middle, Outer, then as the library says behind Outer
	bool same = true;
	for (int i = 1; i < g_expected_count && i + 2 < g_depth; i++) {
		same = same && g_frames[i + 2].pc == reinterpret_cast<uint64_t>(g_expected[i]);
	}
	Check(same, "the same callers as the C library's unwinder");
	bool by_table = true;
	for (int i = 1; i < g_depth; i++) {
		by_table = by_table && g_frames[i].found == Found::Table && g_frames[i].certain;
	}
	Check(by_table, "each found by the tables");
	Check(g_frames[0].registers.value[RBX] == 0x3333 && g_frames[0].registers.value[R12] == 0x3334, "the registers of the crash itself");
	Check(g_frames[1].registers.Knows(RBX) && g_frames[1].registers.value[RBX] == 0x2222 && g_frames[1].registers.value[R14] == 0x2223,
	      "what the caller kept in rbx and r14 is found again");
	Check(!g_frames[1].registers.Knows(RAX) && !g_frames[1].registers.Knows(RDI), "a register that a callee may use is not claimed");
	Module module;
	Check(FindHostModule(g_frames[1].pc, &module) && std::strcmp(module.name, "kyty") == 0 && module.unwind_index != 0, "the program is called kyty");
	Check(!FindHostModule(0x1000, &module), "no module at a low address");
}

void TestTitleModules() {
	// This program once more as a module of the title's table, and only that.
	static Module own;
	FindHostModule(reinterpret_cast<uint64_t>(&TestTitleModules), &own);
	Modules::Add(own.start, own.size, own.unwind_index, "title.prx");
	g_look = [] { g_depth = Walk(g_at_fault, Modules::Find, Plain, g_frames, 64); };
	Outer();
	Module module;
	Check(g_depth >= 4 && g_frames[1].found == Found::Table && g_frames[3].found == Found::Table && Modules::Find(g_frames[1].pc, &module) &&
	          std::strcmp(module.name, "title.prx") == 0,
	      "a module of the title is walked and named");
	Modules::Remove(own.start);
	Check(!Modules::Find(own.start + 16, &module), "a module that was unloaded is gone");

	// Without an index only the frame pointer and the search are left.
	Modules::Add(own.start, own.size, 0, "a name that is much longer than the forty-seven characters that are kept");
	Outer();
	Check(Modules::Find(own.start, &module) && std::strlen(module.name) == sizeof(module.name) - 1, "a long name is cut");
	bool marked = g_depth >= 3;
	bool real   = false;
	for (int i = 1; i < g_depth; i++) {
		marked = marked && !g_frames[i].certain;
		real   = real || (g_expected_count > 1 && g_frames[i].pc == reinterpret_cast<uint64_t>(g_expected[1]));
	}
	Check(marked && real, "without tables the callers are still found, and marked");
	Modules::Remove(own.start);

	// A caller without a table between two that have one: what follows it is not certain either.
	static uint64_t middle;
	middle = reinterpret_cast<uint64_t>(&StackWalkMiddle);
	g_look = [] {
		g_depth = Walk(g_at_fault, [](uint64_t address, Module* m) {
			if (!FindHostModule(address, m)) {
				return false;
			}
			if (address - middle < 48) {
				m->unwind_index = 0;
			}
			return true;
		}, Plain, g_frames, 64);
	};
	Outer();
	bool after = g_depth >= 4 && g_frames[1].certain;
	bool table = false;
	for (int i = 2; i < g_depth; i++) {
		after = after && !g_frames[i].certain;
		table = table || g_frames[i].found == Found::Table;
	}
	Check(after && table, "behind a guess nothing is certain, though the tables go on");
	for (int i = 0; i < Modules::MAX + 5; i++) {
		Modules::Add(0x100000u + static_cast<uint64_t>(i) * 0x1000u, 0x1000, 0, "m");
	}
	Check(Modules::Find(0x100000, &module) && !Modules::Find(0x100000u + (Modules::MAX + 1) * 0x1000u, &module), "a full table leaves the rest out");
	for (int i = 0; i < Modules::MAX + 5; i++) {
		Modules::Remove(0x100000u + static_cast<uint64_t>(i) * 0x1000u);
	}
	Check(!Modules::Find(0x100000, &module), "and is empty again");
}

// A stack made by hand: a call to where no code is.
void TestCallToNowhere() {
	static uint8_t  code[64];
	static uint64_t stack[64];
	std::memset(code, 0x90, sizeof(code));
	code[10] = 0xff; // call *%rax, returns to 12
	code[11] = 0xd0;
	code[20] = 0xe8; // call rel32, returns to 25
	Modules::Add(reinterpret_cast<uint64_t>(code), sizeof(code), 0, "code");
	stack[0] = reinterpret_cast<uint64_t>(code) + 12;
	stack[1] = reinterpret_cast<uint64_t>(code) + 30; // in the code, but behind no call
	stack[2] = 77;
	stack[3] = reinterpret_cast<uint64_t>(code) + 25;
	Registers registers;
	registers.Set(RSP, reinterpret_cast<uint64_t>(stack));
	registers.Set(RBX, 5);
	registers.Set(RAX, 6);
	registers.Set(RETURN_ADDRESS, 0x1234);
	auto read = [](uint64_t from, void* to, size_t size) {
		const auto within = [from, size](const void* p, size_t n) { return Within(from, size, reinterpret_cast<uint64_t>(p), reinterpret_cast<uint64_t>(p) + n); };
		if (!within(code, sizeof(code)) && !within(stack, sizeof(stack))) {
			return false;
		}
		std::memcpy(to, reinterpret_cast<const void*>(from), size);
		return true;
	};
	const int depth = Walk(registers, Modules::Find, read, g_frames, 64);
	Check(depth == 3 && g_frames[1].pc == stack[0] && g_frames[1].registers.value[RBX] == 5 && g_frames[2].pc == stack[3] &&
	          g_frames[1].certain && !g_frames[1].registers.Knows(RAX) && g_frames[2].found == Found::Guess && !g_frames[2].certain,
	      "a call to nowhere: its caller, then a guess that skips what is behind no call");
	registers.Set(RETURN_ADDRESS, reinterpret_cast<uint64_t>(stack)); // code that belongs to no module, but is there: what it did to the stack is not known
	Check(Walk(registers, Modules::Find, read, g_frames, 64) == 3 && g_frames[1].pc == stack[0] && !g_frames[1].certain && !g_frames[1].registers.Knows(RBX),
	      "a crash in code of no module: its caller is a guess");
	registers.Set(RETURN_ADDRESS, 0x1234);
	registers.Set(RSP, 8);
	Check(Walk(registers, Modules::Find, read, g_frames, 64) == 1, "a stack that cannot be read ends the walk");
	registers.Set(RSP, ~uint64_t {7});
	registers.Set(RBP, ~uint64_t {7});
	Check(Walk(registers, Modules::Find, Plain, g_frames, 64) == 1, "nor does one at the very end of memory go on");
	Modules::Remove(reinterpret_cast<uint64_t>(code));
}

// Tables with wrong bytes: the walk ends, and reads nothing but through the function it was given.
uint64_t g_bad_from = 0;
uint64_t g_bad_to   = 0;
uint64_t g_reads    = 0;
std::minstd_rand g_random;
bool Damaged(uint64_t from, void* to, size_t size) {
	g_reads++;
	// what a real reader refuses: everything outside this program's image and its stack
	static Module own;
	if (own.size == 0) {
		FindHostModule(reinterpret_cast<uint64_t>(&Damaged), &own);
	}
	const uint64_t sp     = g_at_fault.value[RSP];
	const bool     image  = Within(from, size, own.start, g_bad_to);
	// (the stack may end sooner than 4000 bytes on: what the kernel put at its very end is the limit)
	static const uint64_t stack_end = getauxval(AT_RANDOM) + 16;
	const bool     stack  = Within(from, size, sp, sp + 4000 < stack_end ? sp + 4000 : stack_end);
	if (!image && !stack) {
		return false;
	}
	std::memcpy(to, reinterpret_cast<const void*>(from), size);
	if (from < g_bad_to && from + size > g_bad_from) {
		for (size_t i = 0; i < size; i++) {
			if (g_random() % 64 == 0) {
				static_cast<uint8_t*>(to)[i] ^= static_cast<uint8_t>(g_random());
			}
		}
	}
	return true;
}

void TestDamagedTables() {
	Module own;
	FindHostModule(reinterpret_cast<uint64_t>(&TestDamagedTables), &own);
	g_bad_from = own.unwind_index;
	g_bad_to   = reinterpret_cast<uint64_t>(&TestDamagedTables) & ~uint64_t {4095}; // (the tables lie before the code)
	g_look     = [] {
        uint64_t most = 0;
        int      kept = 0;
        for (unsigned seed = 1; seed <= 20000; seed++) {
            g_random.seed(seed);
            g_reads         = 0;
            const int depth = Walk(g_at_fault, FindHostModule, Damaged, g_frames, 40);
            kept += depth >= 1 && depth <= 40 ? 1 : 0;
            most = g_reads > most ? g_reads : most;
        }
        Check(kept == 20000, "20000 walks over damaged tables all end");
        std::printf("   the longest took %lu reads\n", static_cast<unsigned long>(most));
        Check(most < 200000, "and none runs on and on");
	};
	Outer();
}

} // namespace

int main() {
	static uint8_t other_stack[256 * 1024];
	stack_t        alternate {};
	alternate.ss_sp   = other_stack;
	alternate.ss_size = sizeof(other_stack);
	sigaltstack(&alternate, nullptr);
	struct sigaction action {};
	action.sa_sigaction = OnTrap;
	action.sa_flags     = SA_SIGINFO | SA_ONSTACK;
	sigaction(SIGILL, &action, nullptr);

	TestAgainstLibrary();
	TestTitleModules();
	TestCallToNowhere();
	TestDamagedTables();
	std::printf("%s\n", g_failed == 0 ? "all passed" : "FAILED");
	return g_failed == 0 ? 0 : 1;
}
