#ifndef EMULATOR_SRC_LOADER_LINKTABLES_H_
#define EMULATOR_SRC_LOADER_LINKTABLES_H_

#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>

namespace Loader {

// The part of a module that only its loader reads: names, symbols and relocations. A title has it in a segment without any access right, which
// begins right behind the last writable one, so in the same 16 KiB page. It is kept here and not in the title's memory: the rest
// of that page is zero then, as console patches expect it that keep their data there.
class LinkTables {
public:
	// The segment that begins at `vaddr`, an address in the module (not in memory).
	void Add(uint64_t vaddr, std::vector<uint8_t> bytes) { m_segments.push_back({vaddr, std::move(bytes)}); }

	// Where the byte at `vaddr` is kept; null: not in a segment that is kept here.
	[[nodiscard]] uint8_t* At(uint64_t vaddr) {
		for (auto& s: m_segments) {
			if (vaddr >= s.vaddr && vaddr - s.vaddr < s.bytes.size()) {
				return s.bytes.data() + (vaddr - s.vaddr);
			}
		}
		return nullptr;
	}
	// Whether all `size` bytes from `vaddr` on lie in one segment that is kept here.
	[[nodiscard]] bool Holds(uint64_t vaddr, uint64_t size) const {
		for (const auto& s: m_segments) {
			if (vaddr >= s.vaddr && vaddr - s.vaddr < s.bytes.size()) {
				return size <= s.bytes.size() - (vaddr - s.vaddr);
			}
		}
		return false;
	}
	// Whether one of the `size` bytes from `vaddr` on is kept here.
	[[nodiscard]] bool Touches(uint64_t vaddr, uint64_t size) const {
		for (const auto& s: m_segments) {
			if (vaddr >= s.vaddr ? vaddr - s.vaddr < s.bytes.size() && size != 0 : s.vaddr - vaddr < size) {
				return true;
			}
		}
		return false;
	}
	[[nodiscard]] bool Empty() const { return m_segments.empty(); }
	// Every segment is given back, as copy(vaddr, bytes), and nothing is kept here any more.
	template <class Copy>
	void GiveBack(Copy&& copy) {
		for (const auto& s: m_segments) {
			copy(s.vaddr, s.bytes);
		}
		m_segments.clear();
	}

private:
	struct Segment {
		uint64_t             vaddr = 0;
		std::vector<uint8_t> bytes;
	};
	std::vector<Segment> m_segments;
};

// What is wrong with a module's tables, for the log; null: every name and symbol that they point to is inside them. Read once, before they are
// used: behind a table that is kept here is the loader's own memory.
template <class Symbol, class Rela>
const char* LinkTablesFault(const char* names, uint64_t names_size, const Symbol* symbols, uint64_t symbols_size,
                            std::initializer_list<std::pair<const Rela*, uint64_t>> relocations) {
	if (names == nullptr || names_size == 0 || names[names_size - 1] != '\0') {
		return "the names have no end";
	}
	if (symbols == nullptr || symbols_size == 0 || symbols_size % sizeof(Symbol) != 0) {
		return "the symbols have no size";
	}
	const uint64_t count = symbols_size / sizeof(Symbol);
	for (uint64_t i = 0; i < count; i++) {
		if (symbols[i].st_name >= names_size) {
			return "a symbol's name is outside";
		}
	}
	for (const auto& [table, size]: relocations) {
		for (uint64_t i = 0; i < size / sizeof(Rela); i++) {
			if (static_cast<uint64_t>(table[i].GetSymbol()) >= count) {
				return "a relocation's symbol is outside";
			}
		}
	}
	return nullptr;
}

} // namespace Loader

#endif // EMULATOR_SRC_LOADER_LINKTABLES_H_
