#pragma once

#include "common/virtualMemory.h"
#include "loader/bytePatch.h"
#include "loader/codeRoom.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"

namespace Loader {

// The code of a program: its first segment, where it begins with the image. Without `text` there is no such code. The program outlives it.
inline LoadedCode CodeOf(Program* p) {
	const auto* ph = p != nullptr && p->elf ? p->elf->GetPhdr() : nullptr;
	if (ph == nullptr || ph->p_type != PT_LOAD || ph->p_vaddr != 0 || (ph->p_flags & PF_X) == 0) return {};
	const uint64_t last_page = ph->p_align != 0 ? (ph->p_align - ph->p_memsz % ph->p_align) % ph->p_align : 0;
	return {.text      = reinterpret_cast<uint8_t*>(p->base_vaddr),
	        .bytes     = ph->p_filesz,
	        .spare     = ph->p_memsz == ph->p_filesz ? last_page : 0,
	        .room      = &p->code_room,
	        .image     = p->base_size,
	        .read_file = [p, ph](uint32_t at, uint8_t* to, uint32_t n) { p->elf->LoadSegment(reinterpret_cast<uint64_t>(to), ph->p_offset + at, n); },
	        .flush     = [p](uint32_t at, uint32_t n) { return Common::VirtualMemory::FlushInstructionCache(p->base_vaddr + at, n); },
	        .changes   = &p->code_changes};
}

} // namespace Loader
