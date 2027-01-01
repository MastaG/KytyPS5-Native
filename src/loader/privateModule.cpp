#include "loader/privateModule.h"

#include "common/logging/log.h"
#include "common/virtualMemory.h"
#include "kernel/memory.h"
#include "loader/selfImage.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>

namespace Loader {
namespace {

using Common::VirtualMemory::Mode;
namespace Memory = Libs::LibKernel::Memory;

constexpr uint64_t kPage         = 0x4000;
constexpr uint64_t kMostImage    = 64ull << 20; // (no file of a few MiB is to ask for more than that)
constexpr size_t   kNamedAtMost  = 8; // unanswered imports in a reason
constexpr auto     kNotProtected = "its memory could not be protected";

// Where the search for a free place begins: the title's own modules lie from here on, each in steps of 256 MiB. A small module fits behind the
// first of them, so those that the title loads later get the addresses that they have without it.
constexpr uint64_t kSearchFrom = 0x900000000;

constexpr uint64_t PageUp(uint64_t size) {
	return (size + kPage - 1) & ~(kPage - 1);
}

using Bytes = SelfImage::Bytes;

std::optional<Bytes> Slice(Bytes from, uint64_t at, uint64_t size) {
	if (at > from.size() || size > from.size() - at) return std::nullopt;
	return from.subspan(at, size);
}
// The `index`th T of a table. (memcpy: a table may lie at any address)
template <class T>
std::optional<T> Entry(Bytes table, uint64_t index) {
	static_assert(std::is_trivially_copyable_v<T>);
	if (index >= table.size() / sizeof(T)) return std::nullopt;
	T entry;
	std::memcpy(&entry, table.data() + index * sizeof(T), sizeof(T));
	return entry;
}

struct Segment {
	uint64_t address, size; // in the module
	uint32_t rights;        // PF_*; none: only the loader reads it
	Bytes    bytes;         // what the file has of it, at most `size`; the rest is zero

	[[nodiscard]] bool Holds(uint64_t at, uint64_t length) const { return at >= address && length <= size && at - address <= size - length; }
};
struct Store { // a relocation, worked out
	uint64_t at;
	uint64_t value;
	bool     in_module; // `value` counts from the module's base
};

// The module as its file describes it. Each step returns what is wrong, or nothing.
class Reader {
public:
	std::string Read(Bytes file, const PrivateModule::Answer& answer) {
		const SelfImage image = ReadSelf(file);
		if (!image.error.empty()) return image.error;
		if (std::string wrong = ReadSegments(image); !wrong.empty()) return wrong;
		for (const auto step: {&Reader::CheckPlaces, &Reader::ReadTables, &Reader::ReadExports}) {
			if (std::string wrong = (this->*step)(); !wrong.empty()) return wrong;
		}
		for (const Bytes table: {relocations_, jumps_}) {
			if (std::string wrong = ReadRelocations(table, answer); !wrong.empty()) return wrong;
		}
		return Unanswered();
	}

	std::vector<Segment>                      segments; // by address
	uint64_t                                  size = 0, start = 0;
	std::vector<Store>                        stores;
	std::unordered_map<std::string, uint64_t> functions;

private:
	std::string ReadSegments(const SelfImage& image) {
		for (size_t i = 0; i < image.programs.size(); i++) {
			if (std::string wrong = AddSegment(image.programs[i], image.contents[i].value_or(Bytes())); !wrong.empty()) return wrong;
		}
		return {};
	}

	std::string AddSegment(const Elf64_Phdr& p, Bytes contents) {
		if (p.p_type == PT_TLS && p.p_memsz != 0) return "it has thread data";
		if (p.p_type == PT_DYNAMIC) {
			dynamic_at_   = p.p_vaddr;
			dynamic_size_ = p.p_filesz;
		}
		if (!IsLoaded(p) || p.p_memsz == 0) return {};
		if (p.p_filesz > p.p_memsz || p.p_memsz > kMostImage || p.p_vaddr > kMostImage - p.p_memsz) return "a segment has an impossible size";
		const uint32_t rights = p.p_flags & (PF_R | PF_W | PF_X);
		if (rights != 0 && p.p_vaddr % kPage != 0) return "a segment does not begin at a page";
		if ((rights & PF_W) != 0 && (rights & PF_X) != 0) return "a segment is code and may be written";
		segments.push_back({p.p_vaddr, p.p_memsz, rights, contents});
		return {};
	}

	// No two segments share a byte, and no two that go into memory a page: each page has the rights of one. (The link tables, which stay here, may begin in the
	// last page before them.)
	std::string CheckPlaces() {
		std::sort(segments.begin(), segments.end(), [](const Segment& a, const Segment& b) { return a.address < b.address; });
		uint64_t bytes_end = 0;
		for (const Segment& s: segments) {
			if (s.address < bytes_end || (s.rights != 0 && s.address < size)) return "two segments lie over each other";
			bytes_end = s.address + s.size;
			if (s.rights != 0) size = PageUp(bytes_end);
		}
		return size == 0 ? "it has nothing to load" : "";
	}

	[[nodiscard]] std::optional<Bytes> At(uint64_t address, uint64_t length) const { // as the file has it
		for (const Segment& s: segments) {
			if (s.Holds(address, length)) return Slice(s.bytes, address - s.address, length);
		}
		return std::nullopt;
	}
	[[nodiscard]] bool Inside(uint64_t address, uint64_t length, uint32_t right) const {
		return std::any_of(segments.begin(), segments.end(), [&](const Segment& s) { return (s.rights & right) != 0 && s.Holds(address, length); });
	}

	std::string ReadTables() {
		const auto list = At(dynamic_at_, dynamic_size_);
		if (dynamic_size_ == 0 || !list) return "its list of tables is not in the file";
		std::unordered_map<Elf64_Sxword, uint64_t> tags; // (the first of a kind counts, as in RuntimeLinker)
		for (uint64_t i = 0;; i++) {
			const auto d = Entry<Elf64_Dyn>(*list, i);
			if (!d || d->d_tag == DT_NULL) break;
			tags.emplace(d->d_tag, d->d_un.d_val);
		}
		const auto tag = [&](Elf64_Sxword which, uint64_t otherwise = 0) {
			const auto it = tags.find(which);
			return it != tags.end() ? it->second : otherwise;
		};
		const auto table = [&](Elf64_Sxword where, Elf64_Sxword length, uint64_t entry, Bytes* out) {
			const uint64_t bytes = tag(length);
			const auto     found = bytes != 0 ? At(tag(where), bytes) : Bytes();
			if (!found || bytes % entry != 0) return false;
			*out = *found;
			return true;
		};
		if (tag(DT_SYMENT, sizeof(Elf64_Sym)) != sizeof(Elf64_Sym) || tag(DT_RELAENT, sizeof(Elf64_Rela)) != sizeof(Elf64_Rela) ||
		    tag(DT_PLTREL, DT_RELA) != DT_RELA) {
			return "its tables have another form";
		}
		if (tags.contains(DT_TEXTREL)) return "its code would have to be changed";
		if (!table(DT_STRTAB, DT_STRSZ, 1, &names_) || !table(DT_SYMTAB, DT_OS_SYMTABSZ, sizeof(Elf64_Sym), &symbols_) ||
		    !table(DT_RELA, DT_RELASZ, sizeof(Elf64_Rela), &relocations_) || !table(DT_JMPREL, DT_PLTRELSZ, sizeof(Elf64_Rela), &jumps_)) {
			return "one of its tables is not whole in the file";
		}
		if (!tags.contains(DT_INIT)) return "it has no start function"; // (0 is an address in it)
		if (tag(DT_PREINIT_ARRAYSZ) != 0 || tag(DT_INIT_ARRAYSZ) != 0) return "it has a list of start functions, which nobody here would call";
		start = tag(DT_INIT);
		return Inside(start, 1, PF_X) ? "" : "its start function is not in its code";
	}

	// The code of a symbol's name; empty: it has none, or the name does not end in the table.
	[[nodiscard]] std::string CodeOf(const Elf64_Sym& symbol) const {
		if (symbol.st_name >= names_.size()) return {};
		const Bytes       rest = names_.subspan(symbol.st_name);
		const auto* const end  = static_cast<const uint8_t*>(std::memchr(rest.data(), 0, rest.size()));
		if (end == nullptr) return {};
		const std::string_view name(reinterpret_cast<const char*>(rest.data()), static_cast<size_t>(end - rest.data()));
		const size_t           mark = name.find('#'); // "<code>#<library>#<module>"
		return mark != std::string_view::npos ? std::string(name.substr(0, mark)) : std::string();
	}

	std::string ReadExports() {
		for (uint64_t i = 0; i < symbols_.size() / sizeof(Elf64_Sym); i++) {
			const auto symbol = *Entry<Elf64_Sym>(symbols_, i);
			if (symbol.st_value == 0 || symbol.GetType() != STT_FUNC || symbol.GetBind() == STB_LOCAL) continue;
			if (!Inside(symbol.st_value, 1, PF_X)) return "it exports a function that is not in its code";
			if (std::string code = CodeOf(symbol); !code.empty()) functions.emplace(std::move(code), symbol.st_value);
		}
		return {};
	}

	std::string ReadRelocations(Bytes table, const PrivateModule::Answer& answer) {
		for (uint64_t i = 0; i < table.size() / sizeof(Elf64_Rela); i++) {
			const auto r = *Entry<Elf64_Rela>(table, i);
			if (!Inside(r.r_offset, sizeof(uint64_t), PF_W)) return "a relocation writes outside of its data";
			const auto     addend = static_cast<uint64_t>(r.r_addend);
			const uint32_t type   = r.GetType();
			if (type == R_X86_64_RELATIVE) {
				if (addend > size) return "a relocation points outside of it";
				stores.push_back({r.r_offset, addend, true});
				continue;
			}
			if (type != R_X86_64_64 && type != R_X86_64_GLOB_DAT && type != R_X86_64_JUMP_SLOT) return "it has a relocation of a kind that is not known here";
			const auto symbol = Entry<Elf64_Sym>(symbols_, r.GetSymbol());
			if (!symbol) return "a relocation names no symbol";
			const uint64_t offset = type == R_X86_64_64 ? addend : 0;
			if (symbol->st_value != 0) { // its own
				if (symbol->st_value > size || symbol->st_value + offset > size) return "a relocation points outside of it";
				stores.push_back({r.r_offset, symbol->st_value + offset, true});
				continue;
			}
			const uint64_t address = Ask(*symbol, answer);
			if (address != 0) stores.push_back({r.r_offset, address + offset, false});
		}
		return {};
	}

	uint64_t Ask(const Elf64_Sym& symbol, const PrivateModule::Answer& answer) {
		PrivateModule::Import import {CodeOf(symbol)};
		switch (symbol.GetType()) {
			case STT_FUNC: import.type = SymbolType::Func; break;
			case STT_OBJECT: import.type = SymbolType::Object; break;
			case STT_NOTYPE: import.type = SymbolType::NoType; break;
			default: break;
		}
		const uint64_t address = import.code.empty() || import.type == SymbolType::Unknown ? 0 : answer(import);
		if (address == 0) {
			if (import.code.empty()) import.code = "(without a name)";
			if (std::find(unanswered_.begin(), unanswered_.end(), import.code) == unanswered_.end()) unanswered_.push_back(std::move(import.code));
		}
		return address;
	}

	[[nodiscard]] std::string Unanswered() const {
		if (unanswered_.empty()) return {};
		std::string text = "Kyty lacks " + std::to_string(unanswered_.size()) + " of the functions it needs:";
		for (size_t i = 0; i < std::min(unanswered_.size(), kNamedAtMost); i++) text += " " + unanswered_[i];
		return unanswered_.size() > kNamedAtMost ? text + " ..." : text;
	}

	uint64_t                 dynamic_at_ = 0, dynamic_size_ = 0;
	Bytes                    names_, symbols_, relocations_, jumps_;
	std::vector<std::string> unanswered_;
};

Mode ModeOf(uint32_t rights) {
	// (PF_X alone reads as well: x86 has no code that cannot be read)
	return (rights & PF_X) != 0 ? Mode::ExecuteRead : (rights & PF_W) != 0 ? Mode::ReadWrite : Mode::Read;
}

} // namespace

PrivateModule::Loaded PrivateModule::Load(std::span<const uint8_t> file, const char* name, const Answer& answer) {
	Reader read;
	if (std::string wrong = read.Read(file, answer); !wrong.empty()) return {nullptr, std::move(wrong)};

	std::unique_ptr<PrivateModule> module(new PrivateModule);
	// (Zero, as all new memory. Only what is code gets the right to run, at the end: at no time is there memory that can be written and run.)
	module->m_base = Memory::AllocateProgramMemory(kSearchFrom, read.size, Mode::ReadWrite, name);
	if (module->m_base == 0) return {nullptr, "there is no address space for it", true};
	module->m_size  = read.size;
	module->m_start = module->m_base + read.start;
	for (auto& [code, at]: read.functions) module->m_functions.emplace(code, module->m_base + at);

	for (const Segment& s: read.segments) {
		if (s.rights == 0) continue;
		const uint64_t at = module->m_base + s.address;
		if (!s.bytes.empty()) std::memcpy(reinterpret_cast<void*>(at), s.bytes.data(), s.bytes.size());
		// The rest of the data is written too, though it is zero: the first write to a page that nobody has written yet, once the GPU has it, waits for every job of the process.
		if ((s.rights & PF_X) == 0) std::memset(reinterpret_cast<void*>(at + s.bytes.size()), 0, PageUp(s.size) - s.bytes.size());
		// As for a title's module: data goes into memory that the GPU has too (shaders lie there). The processor may still write all of it.
		if ((s.rights & PF_X) == 0 && !Memory::SetProgramMemoryProtection(at, PageUp(s.size), ModeOf(s.rights))) return {nullptr, kNotProtected, true};
		if ((s.rights & PF_X) == 0) module->m_data.push_back({at, at + PageUp(s.size)});
		if ((s.rights & PF_W) != 0) module->m_writable.push_back({at, at + PageUp(s.size)});
	}
	for (const Store& s: read.stores) {
		const uint64_t value = s.in_module ? module->m_base + s.value : s.value;
		std::memcpy(reinterpret_cast<void*>(module->m_base + s.at), &value, sizeof(value));
	}
	// A title's loader leaves it at that, for a title may change its code. Here nobody does: what may not be written cannot be from now on.
	for (const Segment& s: read.segments) {
		if (s.rights == 0 || (s.rights & PF_W) != 0) continue;
		if (!Memory::ProtectGuestMemory(module->m_base + s.address, PageUp(s.size), ModeOf(s.rights))) {
			return {nullptr, kNotProtected, true};
		}
	}
	Common::VirtualMemory::FlushInstructionCache(module->m_base, module->m_size);
	return {std::move(module), {}};
}

PrivateModule::~PrivateModule() {
	if (m_base != 0 && !Memory::FreeGuestMemory(m_base, m_size)) {
		Log::WriteToConsoleAndLog(fmt::format("private module: {} bytes at 0x{:x} could not be given back\n", m_size, m_base));
	}
}

int PrivateModule::Start() const {
	using Function = KYTY_SYSV_ABI int (*)(size_t args, const void* argp, void* then);
	return reinterpret_cast<Function>(m_start)(0, nullptr, nullptr);
}

uint64_t PrivateModule::Function(std::string_view code) const {
	const auto it = m_functions.find(std::string(code));
	return it != m_functions.end() ? it->second : 0;
}

bool PrivateModule::OwnsWritable(uint64_t address, uint64_t size) const {
	return size != 0 && std::any_of(m_writable.begin(), m_writable.end(), [&](const Range& r) {
		       return address >= r.from && address < r.to && size <= r.to - address; // (both ends are pages: so are those round the bytes)
	       });
}

} // namespace Loader
