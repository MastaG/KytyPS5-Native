#include "loader/vrSupport.h"

#include "common/emulatorConfig.h"
#include "common/file.h"
#include "loader/elf.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace Loader {

std::optional<bool> SupportsVr(const std::filesystem::path& executable) {
	if (!Common::File::IsFileExisting(executable)) {
		return std::nullopt;
	}
	Elf64 elf;
	elf.Open(executable);
	if (!elf.IsValid() || elf.GetDynamic() == nullptr) {
		return std::nullopt;
	}
	const auto value = [&elf](Elf64_Sxword tag, Elf64_Sxword other) -> uint64_t {
		const auto* dyn = elf.HasDynValue(tag) ? elf.GetDynValue(tag) : elf.GetDynValue(other);
		return dyn != nullptr ? dyn->d_un.d_val : 0;
	};
	// The names lie in the part of the older executables that is not loaded, or in a segment.
	const auto  size     = value(DT_STRSZ, DT_OS_STRSZ);
	const auto* apart    = elf.HasDynValue(DT_OS_STRTAB) ? elf.GetDynamicData<const char*>(value(DT_OS_STRTAB, DT_OS_STRTAB)) : nullptr;
	const auto  address  = value(DT_STRTAB, DT_STRTAB);
	uint64_t    offset   = 0;
	uint64_t    readable = apart != nullptr ? size : 0;
	for (Elf64_Half i = 0; apart == nullptr && i < elf.GetEhdr()->e_phnum; i++) {
		const auto& s = elf.GetPhdr()[i];
		if ((s.p_type == PT_LOAD || s.p_type == PT_OS_RELRO) && address >= s.p_vaddr && address - s.p_vaddr < s.p_filesz) {
			offset   = s.p_offset + (address - s.p_vaddr);
			readable = std::min<uint64_t>(size, s.p_filesz - (address - s.p_vaddr));
			break;
		}
	}
	if (readable == 0) {
		return std::nullopt;
	}
	for (const auto tag: {DT_OS_NEEDED_MODULE, DT_OS_NEEDED_MODULE_1}) {
		for (const auto* dyn: elf.GetDynList(tag)) {
			std::array<char, 16> name {}; // (longer than the one that is looked for: a longer name is another one)
			const auto           at = dyn->d_un.d_val & 0xffffffffu;
			if (at >= readable) {
				continue;
			}
			const auto length = std::min<uint64_t>(name.size(), readable - at);
			if (apart != nullptr) {
				std::memcpy(name.data(), apart + at, length);
			} else {
				elf.LoadSegment(reinterpret_cast<uint64_t>(name.data()), offset + at, length);
			}
			if (IsHeadsetModule({name.data(), strnlen(name.data(), name.size())})) {
				return true;
			}
		}
	}
	return false;
}

bool VrForStart(const Config::ConfigOptions& options, const std::filesystem::path& executable) {
	return options.vr_enabled || (options.vr_if_supported && SupportsVr(executable).value_or(false));
}

} // namespace Loader
