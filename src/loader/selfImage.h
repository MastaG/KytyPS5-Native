#ifndef EMULATOR_SRC_LOADER_SELFIMAGE_H_
#define EMULATOR_SRC_LOADER_SELFIMAGE_H_

#include "loader/elf.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Loader {

// A module's file in memory, taken apart. Who checks a file and who loads it both read it here, so that what was checked is what is loaded.
struct SelfImage {
	using Bytes = std::span<const uint8_t>;

	Elf64_Ehdr                        header {};
	std::vector<Elf64_Phdr>           programs;
	std::vector<std::optional<Bytes>> contents; // of each program header: where the file has them

	bool        encrypted = false; // as on a console's disk: nothing in it can be read
	std::string error;             // not empty: it is not such a file, and why
};

// Whether a program header's bytes go to memory, as in RuntimeLinker.
constexpr bool IsLoaded(const Elf64_Phdr& p) {
	return p.p_type == PT_LOAD || p.p_type == PT_OS_RELRO;
}

// Every length is held against the file before it is used. Without an error each part that is loaded is there with the length that its header names, and no
// program header has two parts: it would be open which one is meant.
SelfImage ReadSelf(SelfImage::Bytes file);

} // namespace Loader

#endif /* EMULATOR_SRC_LOADER_SELFIMAGE_H_ */
