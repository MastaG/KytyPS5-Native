// What a shader stores through (StoresOf in graphics/native_gpu/frameLedgerWriters.h), on code put together here.
#include "graphics/native_gpu/frameLedgerWriters.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace Picture;

namespace {
void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "FrameLedgerWritersTests: failed: %s\n", what);
		std::exit(1);
	}
}
constexpr uint32_t kEnd = 0xbf810000u;
struct Code: std::vector<uint32_t> {
	Code& Load(uint32_t op, uint32_t to, uint32_t base, uint32_t offset, uint32_t soffset = 0x7du) { // s_load_dword, x2, x4, x8, x16
		push_back(0xf4000000u | (op << 18u) | (to << 6u) | (base / 2u));
		push_back((soffset << 25u) | offset);
		return *this;
	}
	Code& Image(uint32_t op, uint32_t srsrc) {
		push_back(0xf0000000u | (op << 18u) | (0xfu << 8u) | (1u << 3u));
		push_back((srsrc / 4u) << 16u);
		return *this;
	}
	Code& Buffer(uint32_t op, uint32_t srsrc) {
		push_back(0xe0000000u | (op << 18u));
		push_back(0x80000000u | ((srsrc / 4u) << 16u));
		return *this;
	}
	Code& Word(uint32_t w) {
		push_back(w);
		return *this;
	}
	ShaderStores Stores() {
		push_back(kEnd);
		resize(size() + 8, kEnd);
		return StoresOf(*this);
	}
};
using Paths = std::vector<DescriptorPath>;
} // namespace

void LedgerWritersTests() {
	auto s = Code().Load(3, 16, 12, 288).Image(0x08, 16).Image(0x20, 16).Stores();
	Check(s.images == 1 && s.buffers == 0 && s.raw == 0 && s.through == Paths {{.ud = 12, .depth = 1, .off = {288, 0}}}, "an image store through a table, a sample is none");
	s = Code().Load(4, 32, 12, 256).Image(0x09, 40).Stores();
	Check(s.through == Paths {{.ud = 12, .depth = 1, .off = {288, 0}}}, "the second of two descriptors loaded at once");
	s = Code().Load(1, 20, 2, 16).Load(3, 24, 20, 64).Image(0x08, 24).Stores();
	Check(s.through == Paths {{.ud = 2, .depth = 2, .off = {16, 64}}}, "through a pointer in the table");
	s = Code().Image(0x08, 4).Buffer(0x1c, 8).Stores();
	Check(s.images == 1 && s.buffers == 1 && s.through == Paths {{.ud = 4}, {.ud = 8}}, "descriptors in the registers");
	s = Code().Load(3, 16, 12, 288).Word(0xbe900380u).Image(0x08, 16).Stores(); // s_mov_b32 s16, 0
	Check(s.images == 1 && s.unknown == 1 && s.through.empty(), "a register written since is not the table's");
	s = Code().Load(3, 16, 12, 288, 0x05).Image(0x08, 16).Stores();
	Check(s.images == 1 && s.unknown == 1 && s.through.empty(), "an offset in a register is not known");
	s = Code().Load(3, 16, 12, 288).Image(0x08, 16).Image(0x08, 16).Stores();
	Check(s.images == 2 && s.unknown == 0 && s.through.size() == 1, "two stores through one descriptor");
	s = Code().Load(3, 16, 12, 0).Image(0x00, 16).Buffer(0x0c, 8).Stores();
	Check(!s.Any(), "loads store nothing");
	s = Code().Word(0xdc708000u).Word(0x007d0000u).Stores(); // global_store_dword
	Check(s.raw == 1 && s.through.empty(), "a store by address");
	Check(Code().Word(kEnd).Image(0x08, 16).Stores().images == 0, "code that is never reached");
}
