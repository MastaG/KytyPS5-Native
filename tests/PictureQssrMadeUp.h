// QSSR libraries made up for the tests: a few lines of machine code in a file of the same form, and behind their exports, where a test wants more, functions
// of its own. Nothing of the real library is here but the codes of the functions that it exports and imports.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

#include "common/abi.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/qssr/commandBuffers.h"
#include "graphics/picture/upscale/qssr/importTable.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "libs/mfsr2Parameters.h"
#include "loader/elf.h"
#include "loader/symbolDatabase.h"

namespace QssrTest {
using namespace Loader;
using namespace Picture::Upscale::Qssr;
using Bytes = std::vector<uint8_t>;

inline constexpr const char* kInit = "qK6Ll0jePDs";
inline constexpr const char* kSize = "+f2lu7RLR8w";
inline constexpr const char* kProtect = "vSMAm3cxYTY";
inline constexpr const char* kAgcInit = "23LRUSvYu1M";
inline constexpr const char* kPrintf  = "hcuQgD53UxM";
inline constexpr const char* kMap     = "L-Q3LEjIbgA";
inline constexpr const char* kUnmap   = "cQke9UuBQOk";
inline constexpr const char* kCreate  = "TYJO30eBgDU";
inline constexpr const char* kRelease = "SRRwSchoJ8Q";
inline constexpr const char* kDispatch = "PZazHznDmRk";
inline constexpr const char* kSizeMore = "uRTsFXYzZDM";
inline constexpr const char* kCreateMore = "BUEzu5r4sfE";
inline constexpr const char* kFakeDispatch = "FakeDispat1", *kFakeSizeMore = "FakeSizeMo1", *kFakeCreateMore = "FakeCreate1"; // (not the console's: found in Functions() alone)

template <class T>
void Put(Bytes& to, const T& value) {
	const auto* const p = reinterpret_cast<const uint8_t*>(&value);
	to.insert(to.end(), p, p + sizeof(T));
}

// A module: code at 0, read-only data at 0x4000, data at 0x8000 and, in the data's last page, the link tables.
class MadeUp {
public:
	static constexpr uint32_t kReadOnly = 0x4000, kData = 0x8000, kDataSize = 0x1800, kSlots = 32, kFree = kData + 8 * kSlots, kTables = kData + kDataSize;

	// ---- Code ----
	MadeUp& Code(std::initializer_list<int> bytes) {
		for (const int b: bytes) code_.push_back(static_cast<uint8_t>(b));
		return *this;
	}
	MadeUp& Word(uint32_t value) {
		Put(code_, value);
		return *this;
	}
	MadeUp& To(uint32_t address) { return Word(address - static_cast<uint32_t>(code_.size()) - 4); } // the last part of an instruction: relative to its end
	MadeUp& Enter() { return Code({0x48, 0x83, 0xec, 0x08}); }                                       // sub rsp, 8
	MadeUp& Leave(uint32_t answer) { return Code({0xb8}).Word(answer).Code({0x48, 0x83, 0xc4, 0x08, 0xc3}); } // mov eax, answer; add rsp, 8; ret
	MadeUp& Call(const char* import, uint8_t type = STT_FUNC) { return Code({0xff, 0x15}).To(Slot(import, type)); }
	MadeUp& Export(const char* code) {
		exports_.push_back({code, static_cast<uint32_t>(code_.size())});
		return *this;
	}
	// An export that is a function of the test's, by the way of an import.
	MadeUp& Jumps(const char* code, const char* import) { return Export(code).Code({0xff, 0x25}).To(Slot(import)); }
	MadeUp& Start() {
		start_ = static_cast<uint32_t>(code_.size());
		return *this;
	}
	// sceKernelMprotect(address, 0x100, rights)
	MadeUp& Protects(uint32_t address, uint32_t rights) {
		return Code({0x48, 0x8d, 0x3d}).To(address).Code({0xbe}).Word(0x100).Code({0xba}).Word(rights).Call(kProtect);
	}
	MadeUp& InitsAgc(uint32_t version) { return Code({0x31, 0xff, 0xbe}).Word(version).Call(kAgcInit); }
	// An answer to the size query: width x height bytes, at 64 KiB, one block.
	MadeUp& AnswersSize(uint32_t blocks = 1) {
		return Export(kSize)
		    .Code({0x0f, 0xb7, 0x46, 0x28, 0x0f, 0xb7, 0x4e, 0x2a, 0x48, 0x0f, 0xaf, 0xc1, 0x48, 0x89, 0x07}) // [rdi] = u16 [rsi + 0x28] * u16 [rsi + 0x2a]
		    .Code({0x48, 0xc7, 0x47, 0x08}).Word(0x10000)
		    .Code({0x48, 0xc7, 0x47, 0x10}).Word(blocks)
		    .Code({0x31, 0xc0, 0xc3});
	}

	// Contexts: a mapping of the size that it is given, with the context kObject behind its beginning, and with `copies` the read-only data in it. The object begins
	// with that size and the address of the read-only data (FakeObject).
	static constexpr uint32_t kObject = 0x100000;
	MadeUp& MakesContexts(bool copies = true, bool gives_back = true) {
		Export(kCreate)
		    .Code({0x53, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0xfb})             // push rbx; sub rsp, 16; mov rbx, rdi
		    .Code({0x48, 0x8b, 0x46, 0x10, 0x48, 0x8b, 0x70, 0x08, 0x4c, 0x8b, 0x00}) // mov rax, [rsi + 0x10]; mov rsi, [rax + 8]; mov r8, [rax]
		    .Code({0x48, 0xc7, 0x04, 0x24, 0, 0, 0, 0, 0x48, 0x89, 0xe7})       // mov qword [rsp], 0; mov rdi, rsp
		    .Code({0x48, 0x89, 0x74, 0x24, 0x08})                              // mov [rsp + 8], rsi
		    .Code({0xba}).Word(0x32).Code({0x31, 0xc9, 0x41, 0xb9}).Word(0x10000).Call(kMap)
		    .Code({0x85, 0xc0, 0x75, copies ? 49 : 35})                        // test eax, eax; jne the end
		    .Code({0x48, 0x8b, 0x3c, 0x24, 0x48, 0x8d, 0x87}).Word(kObject).Code({0x48, 0x89, 0x03}) // mov rdi, [rsp]; lea rax, [rdi + kObject]; mov [rbx], rax
		    .Code({0x48, 0x8b, 0x54, 0x24, 0x08, 0x48, 0x89, 0x10})            // mov rdx, [rsp + 8]; mov [rax], rdx
		    .Code({0x48, 0x8d, 0x15}).To(kReadOnly).Code({0x48, 0x89, 0x50, 0x08}); // lea rdx, [kReadOnly]; mov [rax + 8], rdx
		if (copies) Code({0x48, 0x8d, 0x35}).To(kReadOnly).Code({0xb9}).Word(0x1000).Code({0xf3, 0xa4}); // lea rsi, [kReadOnly]; mov ecx, 0x1000; rep movsb
		Code({0x31, 0xc0, 0x48, 0x83, 0xc4, 0x10, 0x5b, 0xc3});                 // xor eax, eax; the end: add rsp, 16; pop rbx; ret
		Export(kRelease).Enter();
		if (gives_back) Code({0x48, 0x8b, 0x37, 0x48, 0x81, 0xef}).Word(kObject).Call(kUnmap); // mov rsi, [rdi]; sub rdi, kObject
		return Leave(0).Jumps(kDispatch, kFakeDispatch);
	}

	// The two longer calls, for contexts that resize their pictures themselves (after MakesContexts). The second asks the test's function and goes on in the plain one.
	MadeUp& ResizesItself() {
		const auto create = std::ranges::find(exports_, std::string(kCreate), &Name::code);
		return Jumps(kSizeMore, kFakeSizeMore)
		    .Export(kCreateMore)
		    .Code({0x57, 0x56, 0x52}).Call(kFakeCreateMore).Code({0x5a, 0x5e, 0x5f}) // push rdi, rsi, rdx; call; pop them
		    .Code({0x85, 0xc0, 0x74, 0x01, 0xc3, 0xe9}).To(create->at);              // test eax, eax; je over the ret; jmp the plain one
	}

	// ---- Tables ----
	uint32_t Slot(const char* import, uint8_t type = STT_FUNC) { // of an import; made if there is none
		for (size_t i = 0; i < imports_.size(); i++) {
			if (imports_[i].code == import) return kData + 8 * static_cast<uint32_t>(i);
		}
		imports_.push_back({import, type});
		return kData + 8 * static_cast<uint32_t>(imports_.size() - 1);
	}
	uint32_t relocation = R_X86_64_JUMP_SLOT; // of the imports
	uint64_t thread_data = 0;
	bool     has_start   = true;
	uint64_t start_list  = 0; // bytes of DT_INIT_ARRAY
	uint32_t code_rights = PF_X;
	Bytes    constants   = Bytes(64, 0xc5); // the read-only data

	[[nodiscard]] Bytes File() const {
		Bytes names {0}, symbols(sizeof(Elf64_Sym)), tables;
		const auto name = [&](const std::string& s) {
			const auto at = static_cast<uint32_t>(names.size());
			names.insert(names.end(), s.begin(), s.end());
			names.push_back(0);
			return at;
		};
		const uint64_t library = name("libMadeUp"), other = name("libOther");
		Bytes          jumps, relocations;
		for (size_t i = 0; i < imports_.size(); i++) {
			Put(symbols, Elf64_Sym {name(imports_[i].code + "#B#B"), static_cast<uint8_t>(STB_GLOBAL << 4u | imports_[i].type), 0, 0, 0, 0});
			Put(jumps, Elf64_Rela {kData + 8 * i, uint64_t {i + 1} << 32u | relocation, 0});
		}
		for (const auto& e: exports_) Put(symbols, Elf64_Sym {name(e.code + "#A#A"), STB_GLOBAL << 4u | STT_FUNC, 0, 1, e.at, 0});
		Put(relocations, Elf64_Rela {kFree, R_X86_64_RELATIVE, kReadOnly}); // a pointer to its read-only data

		std::vector<Elf64_Dyn> dynamic;
		const auto             tag   = [&](Elf64_Sxword t, uint64_t v) { dynamic.push_back({t, {v}}); };
		const auto             table = [&](Elf64_Sxword where, Elf64_Sxword length, const Bytes& bytes) {
			tables.resize((tables.size() + 7) & ~size_t {7});
			tag(where, kTables + tables.size());
			tag(length, bytes.size());
			tables.insert(tables.end(), bytes.begin(), bytes.end());
		};
		table(DT_STRTAB, DT_STRSZ, names);
		table(DT_SYMTAB, DT_OS_SYMTABSZ, symbols);
		table(DT_RELA, DT_RELASZ, relocations);
		table(DT_JMPREL, DT_PLTRELSZ, jumps);
		tag(DT_SYMENT, sizeof(Elf64_Sym));
		tag(DT_RELAENT, sizeof(Elf64_Rela));
		tag(DT_PLTREL, DT_RELA);
		if (has_start) tag(DT_INIT, start_);
		if (start_list != 0) tag(DT_INIT_ARRAYSZ, start_list);
		tag(DT_OS_MODULE_INFO_1, library | 0x0101ull << 32u);
		tag(DT_OS_EXPORT_LIB_1, library | 1ull << 32u);
		tag(DT_OS_NEEDED_MODULE_1, other | 0x0101ull << 32u | 1ull << 48u);
		tag(DT_OS_IMPORT_LIB_1, other | 1ull << 32u | 1ull << 48u);
		tag(DT_NULL, 0);
		tables.resize((tables.size() + 7) & ~size_t {7});
		const uint64_t dynamic_at = tables.size(), dynamic_size = dynamic.size() * sizeof(Elf64_Dyn);
		for (const auto& d: dynamic) Put(tables, d);

		const auto  header = [](uint32_t type, uint32_t rights, uint64_t at, uint64_t in_file, uint64_t in_memory) {
			return Elf64_Phdr {type, rights, 0x4000 + at, at, at, in_file, in_memory, 0x4000};
		};
		const Bytes                             data(8 * kSlots + 16, 0);
		const std::vector<std::pair<Elf64_Phdr, const Bytes*>> parts = {
		    {header(PT_LOAD, code_rights, 0, code_.size(), code_.size()), &code_},
		    {header(PT_LOAD, PF_R, kReadOnly, constants.size(), constants.size()), &constants},
		    {header(PT_LOAD, PF_R | PF_W, kData, data.size(), kDataSize), &data},
		    {header(PT_LOAD, 0, kTables, tables.size(), tables.size()), &tables},
		    {header(PT_DYNAMIC, PF_R | PF_W, kTables + dynamic_at, dynamic_size, dynamic_size), nullptr},
		    {header(PT_TLS, PF_R, 0, 0, thread_data), nullptr},
		};
		return Pack(parts);
	}

private:
	static Bytes Pack(const std::vector<std::pair<Elf64_Phdr, const Bytes*>>& parts) {
		const auto     held = static_cast<uint16_t>(std::count_if(parts.begin(), parts.end(), [](const auto& p) { return p.second != nullptr; }));
		const uint64_t elf  = sizeof(SelfHeader) + held * sizeof(SelfSegment);
		uint64_t       at   = elf + sizeof(Elf64_Ehdr) + parts.size() * sizeof(Elf64_Phdr);
		Bytes          file;
		Put(file, SelfHeader {{0x54, 0x14, 0xf5, 0xee, 0x10, 0x01, 0x01, 0x12, 0x01, 0x01, 0x00, 0x10}, 0, 0, 0, held, 0x32, 0});
		for (size_t i = 0; i < parts.size(); i++) {
			if (parts[i].second == nullptr) continue;
			const uint64_t size = parts[i].second->size();
			Put(file, SelfSegment {0x800u | i << 20u, at, size, size});
			at += size;
		}
		Elf64_Ehdr    h {};
		const uint8_t ident[] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 9, 2};
		std::memcpy(h.e_ident, ident, sizeof(ident));
		h.e_type      = ET_DYNAMIC;
		h.e_machine   = EM_X86_64;
		h.e_version   = 1;
		h.e_phoff     = sizeof(Elf64_Ehdr);
		h.e_ehsize    = sizeof(Elf64_Ehdr);
		h.e_phentsize = sizeof(Elf64_Phdr);
		h.e_phnum     = static_cast<uint16_t>(parts.size());
		Put(file, h);
		for (const auto& p: parts) Put(file, p.first);
		for (const auto& p: parts) {
			if (p.second != nullptr) file.insert(file.end(), p.second->begin(), p.second->end());
		}
		return file;
	}

	struct Name {
		std::string code;
		uint32_t    at; // an import: its type
	};
	struct Import {
		std::string code;
		uint8_t     type;
	};
	Bytes               code_;
	uint32_t            start_ = 0;
	std::vector<Import> imports_;
	std::vector<Name>   exports_;
};

// The library as it should be: its init changes the rights of its data and starts the graphics library, and looks at neither answer.
inline MadeUp Usual() {
	MadeUp m;
	m.Start().Enter().Leave(0);
	m.Export(kInit).Enter().Protects(MadeUp::kData, 0x12).InitsAgc(13).Leave(0);
	m.AnswersSize().MakesContexts();
	return m;
}
inline CheckedLibrary Checked(const MadeUp& m, std::vector<std::string> may_stay_unanswered = {}) {
	return {m.File(), {"made up", "0.0 made up", 1, std::move(may_stay_unanswered), MadeUp::kReadOnly, 0x1000}};
}
template <class F>
inline F Own(const char* code) {
	const uint64_t address = OwnAnswer(code);
	EXPECT_NE(address, 0u) << code;
	return reinterpret_cast<F>(address);
}

// ---- The functions behind the exports ----
// The dispatch as the real one is to its caller: it refuses numbers that are none, writes its 12,288 words with the picture's numbers in them, and notes the
// jitter in its object, which lies between the images and other memory that the commands name. The words are commands that the translator takes: the numbers in a
// NOP, a dispatch, a label in that NOP that is written and waited for, one in the context that the GPU alone writes. `now` is what it does differently.
struct Fake {
	enum Way { Right, Refuses, WritesTooFew, WantsRoom, WantsMemory, KeepsNumbers, NamesNotes, ResetsLabel, Draws } now = Right;
	uint64_t only_in = 0; // not 0: with contexts of this many bytes alone
	int  calls = 0;
	bool reset = false; // of the last call
	Libs::LibPsml::Mfsr2::DispatchParameters last {};
	// Of the longer calls.
	bool refuses_size = false, refuses_create = false;
	int  sizes = 0, creates = 0;
	Libs::LibPsml::Mfsr2::ContextParameters asked {}; // the last call's
	Libs::LibPsml::Mfsr2::ContextExtension  more {};
};
inline Fake& TheFake() {
	static Fake fake;
	return fake;
}
constexpr uint64_t kFakeContext = 1920 * 1080; // its bytes at that size (AnswersSize)
constexpr uint64_t FakeResizing(Picture::Size network) { return uint64_t {network.w} * network.h + 0x40000; } // of one that resizes to any output
constexpr uint64_t kFakeImages = 0x10000, kFakeNotes = 0x9d00, kFakeBehind = 0x20000; // an image, from the beginning; what it keeps for itself and what is behind that, from the object on
constexpr uint32_t kFakeMark = 0xc0de0000, kFakeLabel = 10, kFakeHead = 12; // (+ 1: a reset) in the words that say nothing; of the commands, where the label is, and how many the first NOP has
struct FakeObject {
	uint64_t bytes, read_only;
};

// The commands between the first NOP and the last. (Its numbers are 0x100: a small one, as a high half, makes an address of the number before it, a few GiB up, where the context can be.)
inline uint32_t* FakeCommands(uint32_t* at, uint64_t program, uint64_t label, uint64_t kept) {
	const auto add     = [&at](uint32_t kind, std::initializer_list<uint32_t> body) {
		*at++ = 3u << 30u | (static_cast<uint32_t>(body.size()) - 1u) << 16u | kind << 8u;
		at    = std::copy(body.begin(), body.end(), at);
	};
	const auto lo      = [](uint64_t v) { return static_cast<uint32_t>(v); };
	const auto hi      = [](uint64_t v) { return static_cast<uint32_t>(v >> 32u); };
	const auto release = [&](uint64_t to) { add(0x49, {0x06200514, 2u << 29u | 1u << 16u, lo(to), hi(to), 0x100, 0, 0}); };
	add(0x76, {0x207, 0x100, 0x100, 0x100}), add(0x76, {0x20c, lo(program >> 8u), hi(program >> 8u)}), add(0x76, {0x212, 0x100, 0x100});
	add(0x15, {0x100, 0x100, 0x100, 0x8041});
	release(label), add(0x93, {0x06000013, lo(label), hi(label), 0x100, 0, ~0u, ~0u, 0x19});
	release(kept);
	return at;
}

inline int KYTY_SYSV_ABI FakeDispatch(void* context, CommandBuffer* into, const Libs::LibPsml::Mfsr2::DispatchParameters* p) {
	const auto finite = Own<int (KYTY_SYSV_ABI*)(float)>("Q8pvJimUWis"), infinite = Own<int (KYTY_SYSV_ABI*)(float)>("rDMyAf1Jhug");
	Fake&      f      = TheFake();
	f.calls++;
	f.reset = p->reset != 0;
	f.last  = *p;
	const auto& object = *static_cast<const FakeObject*>(context);
	const auto  now    = f.only_in == 0 || f.only_in == object.bytes ? f.now : Fake::Right;
	if (now == Fake::Refuses) return static_cast<int>(0x8a8a000bu);
	if (finite(p->jitter[0]) == 0 || finite(p->depth_range[0]) == 0) return static_cast<int>(0x8a8a000du);
	if (finite(p->depth_range[1]) == 0 && infinite(p->depth_range[1]) == 0) return static_cast<int>(0x8a8a000du);
	if (now == Fake::WantsRoom) return into->more_room(into, 1u << 20u, into->user) ? 0 : static_cast<int>(0x8a8a0008u);
	if (now == Fake::WantsMemory) {
		void* at = nullptr;
		(void)Own<int (KYTY_SYSV_ABI*)(void**, size_t, int, int, int64_t, size_t)>(kMap)(&at, 0x4000, 0, 0, 0, 0);
	}
	const uint32_t  words = now == Fake::WritesTooFew ? kDispatchDwords - 1 : kDispatchDwords, mark = kFakeMark + p->reset;
	uint32_t* const first = into->up;
	uint8_t* const  kept  = static_cast<uint8_t*>(context) + kFakeBehind; // a label
	first[0] = 3u << 30u | (kFakeHead - 2u) << 16u | 0x10u << 8u;
	std::fill(first + 1, first + kFakeLabel, mark); // (the label it leaves as it finds it)
	uint32_t* const end = FakeCommands(first + kFakeHead, object.read_only, reinterpret_cast<uint64_t>(first + kFakeLabel), reinterpret_cast<uint64_t>(kept));
	std::fill(end, first + words, mark);
	*end = 3u << 30u | static_cast<uint32_t>(first + words - end - 2) << 16u | (now == Fake::Draws ? 0x2du : 0x10u) << 8u;
	auto* const    note  = static_cast<uint8_t*>(context) + kFakeNotes;
	uint8_t* const image = static_cast<uint8_t*>(context) - MadeUp::kObject + kFakeImages;
	const uint64_t named[] = {reinterpret_cast<uint64_t>(image) >> 8u, reinterpret_cast<uint64_t>(kept), reinterpret_cast<uint64_t>(note)};
	std::memcpy(first + 4, named, now == Fake::NamesNotes ? 24 : 16);
	if (now == Fake::ResetsLabel) std::memset(kept, 0, 8);
	if (now == Fake::KeepsNumbers) std::memcpy(image, &p->jitter, 48); // (where the GPU would read them, and the next picture writes over them)
	else std::memcpy(first + 2, &p->jitter, sizeof(p->jitter));
	std::memcpy(note, &p->jitter, sizeof(p->jitter));
	into->up += words;
	return 0;
}

inline int KYTY_SYSV_ABI FakeSizeMore(Libs::LibPsml::MemoryRequirements* need, const Libs::LibPsml::Mfsr2::ContextParameters* p, const Libs::LibPsml::Mfsr2::ContextExtension* more) {
	Fake& f = TheFake();
	f.sizes++, f.asked = *p, f.more = *more;
	if (f.refuses_size) return static_cast<int>(0x8a8a000du);
	*need = {FakeResizing({more->network_width, more->network_height}), 0x10000, 1};
	return 0;
}
inline int KYTY_SYSV_ABI FakeCreateMore(void** /*context*/, const Libs::LibPsml::Mfsr2::ContextParameters* p, const Libs::LibPsml::Mfsr2::ContextExtension* more) {
	Fake& f = TheFake();
	f.creates++, f.asked = *p, f.more = *more;
	return f.refuses_create ? static_cast<int>(0x8a8a0008u) : 0;
}

// Kyty's functions, as far as a made-up library needs any.
inline const SymbolDatabase& Functions() {
	static const SymbolDatabase* const functions = [] {
		auto* const d = new SymbolDatabase;
		d->Add({kFakeDispatch, "MadeUp", 1, "MadeUp", 1, 1, SymbolType::Func}, reinterpret_cast<uint64_t>(&FakeDispatch));
		d->Add({kFakeSizeMore, "MadeUp", 1, "MadeUp", 1, 1, SymbolType::Func}, reinterpret_cast<uint64_t>(&FakeSizeMore));
		d->Add({kFakeCreateMore, "MadeUp", 1, "MadeUp", 1, 1, SymbolType::Func}, reinterpret_cast<uint64_t>(&FakeCreateMore));
		return d;
	}();
	return *functions;
}

// ---- What the tests share ----
inline std::vector<std::string>& Lines() {
	static std::vector<std::string> lines;
	return lines;
}
class Logged { // the lines while it lives
public:
	Logged() {
		Lines().clear();
		Picture::LogSetSink([](const char* line) { Lines().emplace_back(line); });
	}
	~Logged() { Picture::LogSetSink(nullptr); }
};
struct Place { // a folder of the test's own
	std::filesystem::path root = std::filesystem::temp_directory_path() / ("kyty_qssr_" + std::to_string(getpid()));
	Place() { std::filesystem::create_directories(root / "game"); }
	~Place() { std::filesystem::remove_all(root); }
};
inline Bytes Weights() { // 64 different values in each piece
	Bytes b(0x1000);
	for (size_t i = 0; i < b.size(); i++) b[i] = static_cast<uint8_t>(i * 3 + i / 256);
	return b;
}

} // namespace QssrTest
