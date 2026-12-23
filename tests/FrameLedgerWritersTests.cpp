// What a shader stores through (StoresOf in graphics/native_gpu/frameLedgerWriters.h), on code put together here.
#include "graphics/native_gpu/shaderStoresOf.h"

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
	s = Code().Word(0xbe8b03f2u).Load(3, 0, 12, 288).Image(0x08, 0).Stores(); // s_mov_b32 s11, 1.0
	Check(s.unknown == 0 && s.through == Paths {{.ud = 12, .depth = 1, .off = {288, 0}}}, "a write of one register leaves the next its value");
	s = Code().Word(0x870b8080u).Load(3, 0, 12, 288).Image(0x08, 0).Stores(); // s_and_b32 s11, 0, 0
	Check(s.unknown == 0 && s.through.size() == 1, "nor does a calculation");
	s = Code().Word(0xbe8a0480u).Load(3, 0, 12, 288).Load(3, 16, 10, 0).Image(0x08, 0).Image(0x08, 16).Stores(); // s_mov_b64 s[10:11], 0
	Check(s.unknown == 1 && s.through.size() == 1, "one of two registers takes both, and no more");
	s = Code().Word(0xb18c0001u).Load(3, 0, 12, 288).Image(0x08, 0).Stores(); // s_cmpk_eq_i32 s12, 1
	Check(s.unknown == 0 && s.through.size() == 1, "a comparison writes no register");
	s = Code().Load(3, 16, 12, 288).Word(0xbe940310u).Word(0xbe950311u).Word(0xbe960412u).Word(0xbe980414u).Word(0xbe9a0416u).Image(0x08, 20).Stores();
	Check(s.unknown == 1, "a copy over its own source"); // (s20 to s23 are read after they were written)
	s = Code().Load(3, 16, 12, 288).Word(0xbea00410u).Word(0xbea20412u).Word(0xbea40414u).Word(0xbea60416u).Image(0x08, 32).Stores();
	Check(s.unknown == 0 && s.through == Paths {{.ud = 12, .depth = 1, .off = {288, 0}}}, "a descriptor copied to other registers");
	s = Code().Load(2, 16, 12, 288).Load(2, 20, 12, 320).Image(0x08, 16).Stores();
	Check(s.unknown == 1 && s.through.empty(), "halves of two descriptors are none");
	s = Code().Load(2, 16, 12, 288).Load(2, 20, 12, 304).Image(0x08, 16).Stores();
	Check(s.unknown == 0 && s.through.size() == 1, "loaded in two halves");
	s = Code().Load(3, 16, 12, 288).Word(0x7e200500u).Image(0x08, 16).Stores(); // v_readfirstlane_b32 s16, v0
	Check(s.unknown == 1, "a register written from a vector");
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
