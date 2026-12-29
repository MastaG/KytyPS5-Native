// KYTY_QSSR_MEASURE=1 (off by default, read once): what Sony's QSSR library costs in a title that brings it, on stderr as "qssr measure: ...".
//
// The title's calls of the library's context size, create and dispatch go through functions here, which log what was asked and answered, take the time
// of a dispatch and note where in the title's command buffer its commands are. The translator puts a GPU clock around those (libraryMeasure.h). A
// thread of its own ("kyty-qssr") reads the clocks and writes the lines: figures every 10 s, a dispatch's parameters when they change, once what kinds
// of packets a reset and a plain dispatch hold. Never a value out of the library's commands, tables or messages.
#pragma once
#include <cstdint>
#include <string>

namespace Libs::QssrMeasure {

[[nodiscard]] bool On();

// The linker's answer for an import of the title: `vaddr`, or the function here that stands before it when `symbol` (SymbolDatabase::GenerateName) is
// one of the three. The first call starts the thread that writes the lines.
[[nodiscard]] uint64_t Bind(const std::string& symbol, uint64_t vaddr);

// The native GPU path is up: from here on GPU times are taken. `stamps`: LibraryRanges::kStampBytes of memory that every job may write, for the GPU and for the CPU.
void Start(uint64_t stamps_va, volatile uint64_t* stamps);

} // namespace Libs::QssrMeasure
