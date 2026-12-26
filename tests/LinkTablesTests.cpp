// The link tables that the loader keeps out of a title's memory (loader/linkTables.h).
#include "loader/linkTables.h"

#include <cstdio>

using Loader::LinkTables;

static int g_failed = 0;
#define CHECK(x) \
	if (!(x)) { \
		std::printf("line %d: %s\n", __LINE__, #x); \
		g_failed++; \
	}

int main() {
	LinkTables t;
	CHECK(t.Empty() && t.At(0) == nullptr && !t.Holds(0, 0));

	std::vector<uint8_t> bytes(0x100);
	for (size_t i = 0; i < bytes.size(); i++) {
		bytes[i] = static_cast<uint8_t>(i);
	}
	t.Add(0xe6e1db0, bytes); // as a title has it: 8 bytes behind its last writable segment
	CHECK(!t.Empty());

	// The bytes before and behind it are the title's.
	CHECK(t.At(0xe6e1daf) == nullptr && t.At(0xe6e1eb0) == nullptr && t.At(0) == nullptr && t.At(UINT64_MAX) == nullptr);
	CHECK(t.At(0xe6e1db0) != nullptr && *t.At(0xe6e1db0) == 0 && *t.At(0xe6e1eaf) == 0xff);

	// A table that goes on behind the segment, by one byte or by a size that would wrap around.
	CHECK(t.Holds(0xe6e1db0, 0x100) && t.Holds(0xe6e1eaf, 1) && t.Holds(0xe6e1eaf, 0));
	CHECK(!t.Holds(0xe6e1db0, 0x101) && !t.Holds(0xe6e1eaf, 2) && !t.Holds(0xe6e1dc0, UINT64_MAX) && !t.Holds(0xe6e1eb0, 0));

	// What was handed out stays where it is when another segment comes, and a table does not run from one into the next.
	const uint8_t* before = t.At(0xe6e1db8);
	for (uint64_t i = 1; i <= 64; i++) {
		t.Add(0xe6e1db0 + i * 0x100, std::vector<uint8_t>(0x100, 0x55));
	}
	CHECK(t.At(0xe6e1db8) == before && *before == 8);
	CHECK(*t.At(0xe6e1eb0) == 0x55 && !t.Holds(0xe6e1eaf, 2));

	// One byte of a range is enough, before, inside and across; a range that ends where the segment begins, or has no size, is not.
	LinkTables u;
	u.Add(0x1000, std::vector<uint8_t>(0x100));
	CHECK(u.Touches(0x1000, 1) && u.Touches(0xff8, 9) && u.Touches(0x10ff, 8) && u.Touches(0, UINT64_MAX));
	CHECK(!u.Touches(0xff8, 8) && !u.Touches(0x1100, 8) && !u.Touches(0x1000, 0) && !u.Touches(0, 0));
	uint64_t given = 0;
	u.GiveBack([&](uint64_t vaddr, const std::vector<uint8_t>& b) { given += vaddr + b.size(); });
	CHECK(given == 0x1100 && u.Empty() && !u.Touches(0x1000, 1));

	// What the tables point to.
	struct Symbol {
		uint32_t st_name;
	};
	struct Rela {
		uint32_t               symbol;
		[[nodiscard]] uint32_t GetSymbol() const { return symbol; }
	};
	const char   names[]   = "one\0two";
	const Symbol symbols[] = {{0}, {4}, {7}};
	const Rela   good[] = {{0}, {2}}, bad[] = {{0}, {3}};
	const auto   fault = [&](const char* n, uint64_t ns, const Symbol* s, uint64_t ss, const Rela* r) {
		return Loader::LinkTablesFault<Symbol, Rela>(n, ns, s, ss, {{good, sizeof(good)}, {r, sizeof(good)}}) != nullptr;
	};
	CHECK(!fault(names, sizeof(names), symbols, sizeof(symbols), good));
	CHECK(fault(names, sizeof(names), symbols, sizeof(symbols), bad));      // a symbol behind the last one
	CHECK(fault(names, sizeof(names) - 1, symbols, sizeof(symbols), good)); // the last name goes on
	CHECK(fault(names, 4, symbols, sizeof(symbols), good));                 // a name behind the names
	CHECK(fault(names, sizeof(names), symbols, 0, good) && fault(names, 0, symbols, sizeof(symbols), good) && fault(nullptr, 1, symbols, 12, good));
	CHECK(!(Loader::LinkTablesFault<Symbol, Rela>(names, sizeof(names), symbols, sizeof(symbols), {{nullptr, 0}}) != nullptr));

	std::printf("%s\n", g_failed == 0 ? "link tables: ok" : "link tables: FAILED");
	return g_failed == 0 ? 0 : 1;
}
