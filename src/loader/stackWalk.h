#ifndef KYTY_LOADER_STACK_WALK_H_
#define KYTY_LOADER_STACK_WALK_H_

#include <cstddef>
#include <cstdint>

// The chain of callers at a fault, through the title's modules and Kyty's own code alike, for the crash report.
//
// Each module's unwind table (.eh_frame) says for every instruction where the caller's registers are; neither side keeps a frame
// pointer throughout. Where a module has no table, or the table leads nowhere, the frame pointer is tried and then the stack itself is
// searched for the next address behind a call. Both can leave out callers, so such a frame and all behind it are not certain.
//
// Runs in the handler of a fatal signal: no lock, no allocation, and memory is only read through the function that is passed in, which
// answers false for what cannot be read.
namespace Loader::StackWalk {

// Registers by their DWARF numbers (System V x86-64), which the tables use.
enum Register : uint8_t { RAX, RDX, RCX, RBX, RSI, RDI, RBP, RSP, R8, R9, R10, R11, R12, R13, R14, R15, RETURN_ADDRESS, REGISTERS };

struct Registers {
	uint64_t value[REGISTERS] = {}; // RETURN_ADDRESS: the instruction pointer
	uint32_t known            = 0;  // one bit per register; a callee may leave the others with anything
	[[nodiscard]] bool Knows(Register r) const { return ((known >> r) & 1u) != 0; }
	void Set(Register r, uint64_t v) {
		value[r] = v;
		known |= 1u << r;
	}
};

struct Module {
	uint64_t start        = 0;
	uint64_t size         = 0;
	uint64_t unwind_index = 0; // .eh_frame_hdr, 0: none
	char     name[48]     = "";
};

enum class Found : uint8_t { Fault, Table, FramePointer, Guess };

struct Frame {
	uint64_t  pc    = 0;
	Found     found = Found::Fault; // how this frame was found
	bool      certain = true;       // this one and all before it by the tables
	Registers registers;            // as they were in this frame
};

using ReadMemory = bool (*)(uint64_t from, void* to, size_t size);
using FindModule = bool (*)(uint64_t address, Module* module);

// Fills `frames` from the innermost one and returns how many there are.
int Walk(const Registers& at_fault, FindModule find, ReadMemory read, Frame* frames, int capacity);

// The title's modules, added and taken out by the linker. Find is safe beside both; more modules than the table holds are left out.
namespace Modules {
constexpr int MAX = 256;
void          Add(uint64_t start, uint64_t size, uint64_t unwind_index, const char* name);
void          Remove(uint64_t start);
bool          Find(uint64_t address, Module* module);
} // namespace Modules

// A module of the host: Kyty itself or a library it uses. False where the C library cannot answer without a lock.
bool FindHostModule(uint64_t address, Module* module);

} // namespace Loader::StackWalk

#endif
