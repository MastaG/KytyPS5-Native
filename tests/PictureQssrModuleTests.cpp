// The QSSR library as a module (graphics/picture/upscale/qssr/module.h) and the loader it uses (loader/privateModule.h), with modules made up here: a few
// lines of machine code in a file of the same form. Nothing of the real library is in this file but the codes of the functions that it imports.
//
// All of it runs a second time with KYTY_AGC_WORDS=1, which is read once in a process: the program starts itself again for that.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include "common/abi.h"
#include "common/emulatorConfig.h"
#include "common/fpEnv.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/qssr/check.h"
#include "graphics/picture/upscale/qssr/importTable.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "graphics/picture/upscale/qssr/module.h"
#include "kernel/memory.h"
#include "libs/agc.h"
#include "libs/agcWords.h"
#include "libs/errno.h"
#include "libs/libs.h"
#include "loader/elf.h"
#include "loader/privateModule.h"
#include "loader/runtimeLinker.h"

namespace {
using namespace Loader;
using namespace Picture::Upscale::Qssr;
using Bytes = std::vector<uint8_t>;

constexpr const char* kInit = "qK6Ll0jePDs";
constexpr const char* kSize = "+f2lu7RLR8w";
constexpr const char* kProtect = "vSMAm3cxYTY";
constexpr const char* kAgcInit = "23LRUSvYu1M";
constexpr const char* kPrintf  = "hcuQgD53UxM";
constexpr const char* kMap     = "L-Q3LEjIbgA";
constexpr const char* kUnmap   = "cQke9UuBQOk";
constexpr const char* kCreate  = "TYJO30eBgDU";
constexpr const char* kRelease = "SRRwSchoJ8Q";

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

	// Contexts of 1920x1080: a mapping of the size that it is given, which is the context, and with `copies` the read-only data in it.
	MadeUp& MakesContexts(bool copies = true, bool gives_back = true) {
		Export(kCreate)
		    .Code({0x53, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0xfb})             // push rbx; sub rsp, 16; mov rbx, rdi
		    .Code({0x48, 0x8b, 0x46, 0x10, 0x48, 0x8b, 0x70, 0x08, 0x4c, 0x8b, 0x00}) // mov rax, [rsi + 0x10]; mov rsi, [rax + 8]; mov r8, [rax]
		    .Code({0x48, 0xc7, 0x04, 0x24, 0, 0, 0, 0, 0x48, 0x89, 0xe7})       // mov qword [rsp], 0; mov rdi, rsp
		    .Code({0xba}).Word(0x32).Code({0x31, 0xc9, 0x41, 0xb9}).Word(0x10000).Call(kMap)
		    .Code({0x85, 0xc0, 0x75, copies ? 23 : 9})                          // test eax, eax; jne the end
		    .Code({0x48, 0x8b, 0x3c, 0x24, 0x48, 0x89, 0x3b});                  // mov rdi, [rsp]; mov [rbx], rdi
		if (copies) Code({0x48, 0x8d, 0x35}).To(kReadOnly).Code({0xb9}).Word(0x1000).Code({0xf3, 0xa4}); // lea rsi, [kReadOnly]; mov ecx, 0x1000; rep movsb
		Code({0x31, 0xc0, 0x48, 0x83, 0xc4, 0x10, 0x5b, 0xc3});                 // xor eax, eax; the end: add rsp, 16; pop rbx; ret
		Export(kRelease).Enter();
		if (gives_back) Code({0xbe}).Word(1920 * 1080).Call(kUnmap); // mov esi, the size
		return Leave(0);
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
MadeUp Usual() {
	MadeUp m;
	m.Start().Enter().Leave(0);
	m.Export(kInit).Enter().Protects(MadeUp::kData, 0x12).InitsAgc(13).Leave(0);
	m.AnswersSize().MakesContexts();
	return m;
}
CheckedLibrary Checked(const MadeUp& m, std::vector<std::string> may_stay_unanswered = {}) {
	return {m.File(), {"made up", "0.0 made up", 1, std::move(may_stay_unanswered), MadeUp::kReadOnly, 0x1000}};
}
const SymbolDatabase& Nothing() {
	static const SymbolDatabase none;
	return none;
}
uint64_t Everything(const PrivateModule::Import& /*import*/) {
	return 0x1234'5678;
}

std::string HostRights(uint64_t address) { // "r-xp"
	std::ifstream maps("/proc/self/maps");
	for (std::string line; std::getline(maps, line);) {
		unsigned long long from = 0, to = 0;
		char               rights[8] {};
		if (std::sscanf(line.c_str(), "%llx-%llx %7s", &from, &to, rights) == 3 && address >= from && address < to) return rights;
	}
	return {};
}

std::vector<std::string>& Lines() {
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

template <class F>
F Own(const char* code) {
	const uint64_t address = OwnAnswer(code);
	EXPECT_NE(address, 0u) << code;
	return reinterpret_cast<F>(address);
}

// ---- The loader ----
TEST(PrivateModule, LoadsRelocatesProtectsAndGoes) {
	MadeUp m = Usual();
	m.Export("Function001").Code({0x48, 0x8b, 0x05}).To(MadeUp::kFree).Code({0xc3}); // mov rax, [kFree]; ret: what the relocation wrote there
	uint64_t base = 0;
	for (int turn = 0; turn < 2; turn++) {
		auto [module, error] = PrivateModule::Load(m.File(), "made up", Everything);
		ASSERT_NE(module, nullptr) << error;
		if (turn == 0) base = module->Base();
		EXPECT_EQ(module->Base(), base) << "the memory of the first was not given back";
		EXPECT_EQ(module->Size(), 0xc000u);
		EXPECT_EQ(module->Start(), 0);
		const auto function = module->Function("Function001");
		ASSERT_NE(function, 0u);
		const uint64_t constants = reinterpret_cast<uint64_t (KYTY_SYSV_ABI*)()>(function)();
		EXPECT_EQ(constants, base + MadeUp::kReadOnly);
		EXPECT_EQ(*reinterpret_cast<const uint8_t*>(constants), 0xc5);
		uint64_t import = 0;
		std::memcpy(&import, reinterpret_cast<const void*>(base + m.Slot(kProtect)), sizeof(import));
		EXPECT_EQ(import, 0x1234'5678u);
		EXPECT_EQ(module->Function("Function002"), 0u);

		EXPECT_EQ(HostRights(base).substr(0, 3), "r-x");
		EXPECT_EQ(HostRights(base + MadeUp::kReadOnly).substr(0, 3), "r--");
		EXPECT_EQ(HostRights(base + MadeUp::kData).substr(0, 3), "rw-");
		// The tables stay with the loader: the rest of the data's last page is zero.
		EXPECT_EQ(*reinterpret_cast<const uint64_t*>(base + MadeUp::kTables + 8), 0u);

		EXPECT_TRUE(module->OwnsWritable(base + MadeUp::kData, 0x4000));
		EXPECT_FALSE(module->OwnsWritable(base + MadeUp::kData, 0x4001));
		EXPECT_FALSE(module->OwnsWritable(base + MadeUp::kData, UINT64_MAX));
		EXPECT_FALSE(module->OwnsWritable(base + MadeUp::kData, 0));
		EXPECT_FALSE(module->OwnsWritable(base, 1));
	}
	EXPECT_EQ(HostRights(base).substr(0, 1) == "r", false);
}

TEST(PrivateModule, EveryCutIsRefused) {
	const Bytes whole = Usual().File();
	for (size_t size = 0; size < whole.size(); size++) {
		const auto loaded = PrivateModule::Load(std::span(whole).first(size), "made up", Everything);
		ASSERT_EQ(loaded.module, nullptr) << size;
		ASSERT_FALSE(loaded.error.empty()) << size;
	}
}

// Whatever a byte of the headers or the tables becomes: a module or a reason, and no write beside it.
TEST(PrivateModule, EveryChangedByteIsAnAnswer) {
	const Bytes whole = Usual().File();
	int         loads = 0, refusals = 0;
	for (size_t at = 0; at < whole.size(); at++) {
		for (const int change: {0x01, 0x80, 0xff}) {
			Bytes file = whole;
			file[at] ^= static_cast<uint8_t>(change);
			const auto loaded = PrivateModule::Load(file, "made up", Everything);
			ASSERT_EQ(loaded.module == nullptr, !loaded.error.empty()) << at;
			(loaded.module != nullptr ? loads : refusals)++;
		}
	}
	EXPECT_GT(loads, 0);
	EXPECT_GT(refusals, 0);
}

TEST(PrivateModule, SaysWhatIsWrong) {
	const auto error = [](const Bytes& file) { return PrivateModule::Load(file, "made up", Everything).error; };
	const Bytes good = Usual().File();
	ASSERT_EQ(error(good), "");

	Bytes file = good;
	file[sizeof(SelfHeader)] |= 0x02;
	EXPECT_EQ(error(file), "it is still encrypted");
	file = good;
	file[sizeof(SelfHeader)] |= 0x08;
	EXPECT_EQ(error(file), "a segment is compressed");
	file    = good;
	file[0] = 0x7f;
	EXPECT_EQ(error(file), "it is no SELF file");

	MadeUp m      = Usual();
	m.thread_data = 8;
	EXPECT_EQ(error(m.File()), "it has thread data");
	m             = Usual();
	m.code_rights = PF_X | PF_W;
	EXPECT_EQ(error(m.File()), "a segment is code and may be written");
	m            = Usual();
	m.relocation = R_X86_64_DTPMOD64;
	EXPECT_EQ(error(m.File()), "it has a relocation of a kind that is not known here");
	m           = Usual();
	m.has_start = false;
	EXPECT_EQ(error(m.File()), "it has no start function");
	m            = Usual();
	m.start_list = 8;
	EXPECT_EQ(error(m.File()), "it has a list of start functions, which nobody here would call");
}

TEST(PrivateModule, NamesWhatNobodyAnswers) {
	MadeUp m = Usual();
	m.Export("Function001").Call("Lacking0001").Call("Lacking0002", STT_OBJECT);
	std::vector<std::pair<std::string, SymbolType>> asked;
	const auto loaded = PrivateModule::Load(m.File(), "made up", [&](const PrivateModule::Import& import) -> uint64_t {
		asked.emplace_back(import.code, import.type);
		return import.code.starts_with("Lacking") ? 0 : 1;
	});
	EXPECT_EQ(loaded.module, nullptr);
	EXPECT_EQ(loaded.error, "Kyty lacks 2 of the functions it needs: Lacking0001 Lacking0002");
	EXPECT_NE(std::find(asked.begin(), asked.end(), std::pair(std::string("Lacking0002"), SymbolType::Object)), asked.end());
}

// A module of the title's that exports what the private one needs is not asked, and the title's loader knows nothing of the private one.
TEST(PrivateModule, IsPrivateBothWays) {
	const auto path = std::filesystem::temp_directory_path() / ("kyty_qssr_title_module_" + std::to_string(getpid()) + ".prx");
	{
		const Bytes   file = MadeUp().Start().Enter().Leave(0).Export("Shared00001").Enter().Leave(7).Call(kInit).File();
		std::ofstream out(path, std::ios::binary);
		out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
	}
	auto* const    rt    = Common::Singleton<RuntimeLinker>::Instance();
	Program* const title = rt->LoadProgram(path);
	std::filesystem::remove(path);
	ASSERT_NE(RuntimeLinker::FindExportByNid(title, "Shared00001"), 0u);

	MadeUp m = Usual();
	m.Export("Function001").Call("Shared00001");
	const Module::Loaded wants = Module::Load(Checked(m), *rt->Symbols());
	EXPECT_EQ(wants.module, nullptr);
	EXPECT_EQ(wants.error, "Kyty lacks 1 of the functions it needs: Shared00001");

	const auto programs = rt->GetProgramIds();
	const auto beside   = PrivateModule::Load(Usual().File(), "made up", Everything);
	ASSERT_NE(beside.module, nullptr) << beside.error;
	EXPECT_EQ(rt->GetProgramIds(), programs);
	EXPECT_EQ(rt->FindProgramByAddr(beside.module->Base()), nullptr);
	SymbolRecord found {};
	bool         self = false;
	rt->Resolve(std::string(kInit) + "#B#B", SymbolType::Func, title, &found, &self);
	EXPECT_EQ(found.vaddr, 0u);
	rt->UnloadProgram(title);
}

// A process may have only so many mappings, and a title has many. Without one left the host refuses the module's rights: a reason, not the end of Kyty.
class NoMappingLeft {
public:
	explicit NoMappingLeft(size_t most): size_((most + 1) * 2 * kHostPage) {
		at_ = static_cast<uint8_t*>(mmap(nullptr, size_, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
		while (at_ != MAP_FAILED && 2 * used_ * kHostPage < size_ && Set(used_, PROT_READ)) used_++; // each other page: two mappings more
	}
	~NoMappingLeft() { munmap(at_, size_); }
	[[nodiscard]] bool Reached() const { return at_ != MAP_FAILED && 2 * used_ * kHostPage < size_; }
	void               GiveBackTwo() { Set(--used_, PROT_NONE); }

private:
	static constexpr size_t kHostPage = 0x1000;
	bool                    Set(size_t i, int rights) { return mprotect(at_ + 2 * i * kHostPage, kHostPage, rights) == 0; }
	size_t                  size_, used_ = 0;
	uint8_t*                at_;
};
TEST(PrivateModule, AHostThatRefusesIsAReason) {
	size_t most = 0;
	std::ifstream("/proc/sys/vm/max_map_count") >> most;
	if (most == 0 || most > 2'000'000) GTEST_SKIP() << "the limit of this system is too far away: " << most;
	namespace Memory      = Libs::LibKernel::Memory;
	const uint64_t memory = Memory::AllocateRuntimeMemory(0, 0xc000, Common::VirtualMemory::Mode::ReadWrite, "made up");
	ASSERT_NE(memory, 0u);
	const Bytes              file = Usual().File();
	std::vector<std::string> errors;
	errors.reserve(32);
	bool reached = false, loaded = false;
	int  refused = 0;
	{
		NoMappingLeft none(most);
		reached = none.Reached();
		refused = Memory::TryMprotect(reinterpret_cast<const void*>(memory + 0x4000), 0x4000, 0x11);
		for (int i = 0; reached && !loaded && i < 32; i++) {
			auto now = PrivateModule::Load(file, "made up", Everything);
			loaded   = now.module != nullptr;
			if (!loaded) errors.push_back(std::move(now.error));
			none.GiveBackTwo();
		}
	}
	ASSERT_TRUE(reached);
	EXPECT_EQ(refused, Libs::LibKernel::KERNEL_ERROR_ENOMEM);
	EXPECT_TRUE(loaded);
	EXPECT_NE(std::find(errors.begin(), errors.end(), "its memory could not be protected"), errors.end()) << errors.size();
	EXPECT_EQ(std::find(errors.begin(), errors.end(), ""), errors.end());
	EXPECT_TRUE(Memory::FreeGuestMemory(memory, 0xc000));
}

// ---- The library ----
TEST(QssrModule, StartsAndAnswersForASize) {
	Logged     logged;
	const auto version = Libs::Graphics::Gen5::AgcRegisterDefaultsVersion();
	const auto words   = Libs::Graphics::AgcWords::Gen5::AgcRegisterDefaultsVersion();
	const auto loaded  = Module::Load(Checked(Usual()), Nothing());
	ASSERT_NE(loaded.module, nullptr) << loaded.error;
	EXPECT_EQ(Libs::Graphics::Gen5::AgcRegisterDefaultsVersion(), version) << "the title's version was changed";
	EXPECT_EQ(Libs::Graphics::AgcWords::Gen5::AgcRegisterDefaultsVersion(), words) << "the title's version was changed";
	ASSERT_EQ(Lines().size(), 1u);
	EXPECT_NE(Lines()[0].find("\"rights_changed\":[\"0x8000+0x100:0x12\"]"), std::string::npos) << Lines()[0];

	const ContextNeed need = loaded.module->AskContextNeed({2560, 1440}, 0, 0);
	EXPECT_EQ(need.error, "");
	EXPECT_EQ(need.bytes, 2560u * 1440u);
	EXPECT_EQ(need.alignment, 0x10000u);
	EXPECT_EQ(loaded.module->AskContextNeed({3840, 2160}, 1, 0).bytes, 3840u * 2160u);

	for (const Picture::Size bad: {Picture::Size {0, 1440}, {2560, 0}, {2561, 1440}, {2560, 1444}, {3848, 2160}, {3840, 2168}}) {
		EXPECT_FALSE(loaded.module->AskContextNeed(bad, 0, 0).error.empty()) << bad.w << "x" << bad.h;
	}
	EXPECT_FALSE(loaded.module->AskContextNeed({2560, 1440}, 2, 0).error.empty());
	EXPECT_FALSE(loaded.module->AskContextNeed({2560, 1440}, 0, 1).error.empty());

	EXPECT_EQ(Module::Load(Checked(Usual()), Nothing()).error, "it is loaded already");
	EXPECT_EQ(loaded.module->AskContextNeed({2560, 1440}, 0, 0).error, "") << "the refused second one took the answers of the first";
}

TEST(QssrModule, EveryFailureHasItsReasonAndLeavesNothing) {
	const auto with_init = [](const std::function<void(MadeUp&)>& init, uint32_t answer = 0) {
		MadeUp m;
		m.Start().Enter().Leave(0).Export(kInit).Enter();
		init(m);
		m.Leave(answer).AnswersSize().MakesContexts();
		return m;
	};
	const auto error = [](const MadeUp& m) { return Module::Load(Checked(m), Nothing()).error; };

	// The library looks at none of these answers, so its init says 0.
	EXPECT_EQ(error(with_init([](MadeUp& m) { m.Protects(0, 0x12); })), "it wanted other rights for memory that is not its own data (256 bytes, rights 0x12)");
	EXPECT_EQ(error(with_init([](MadeUp& m) { m.Protects(MadeUp::kData, 0x7); })), "it wanted other rights for memory that is not its own data (256 bytes, rights 0x7)");
	EXPECT_NE(error(with_init([](MadeUp& m) { m.Code({0xbe}).Word(4096).Call(kMap); })).find("4096 bytes of direct memory"), std::string::npos);
	EXPECT_EQ(error(with_init([](MadeUp&) {}, 0x8a8a0016)), "it does not work in PS5 Pro mode (0x8a8a0016)");
	EXPECT_EQ(error(with_init([](MadeUp&) {}, 0x77)), "it answered 0x77");

	MadeUp m;
	EXPECT_EQ(error(m.Start().Enter().Leave(5).Export(kInit).Enter().Leave(0).AnswersSize().MakesContexts()), "its start function answered 0x5");
	MadeUp none;
	EXPECT_EQ(error(none.Start().Enter().Leave(0).AnswersSize()), "it lacks one of the functions that Kyty calls");

	const auto again = Module::Load(Checked(Usual()), Nothing());
	EXPECT_NE(again.module, nullptr) << again.error;
}

TEST(QssrModule, RefusesAnswersThatMakeNoSense) {
	MadeUp two;
	two.Start().Enter().Leave(0).Export(kInit).Enter().Leave(0).AnswersSize(2).MakesContexts();
	const auto blocks = Module::Load(Checked(two), Nothing());
	ASSERT_NE(blocks.module, nullptr) << blocks.error;
	EXPECT_EQ(blocks.module->AskContextNeed({2560, 1440}, 0, 0).error, "its answer about the memory of a context makes no sense");
}
TEST(QssrModule, HandsOnTheReasonOfTheSizeQuery) {
	MadeUp no;
	no.Start().Enter().Leave(0).Export(kInit).Enter().Leave(0).Export(kSize).Enter().Leave(0x8a8a0013).MakesContexts();
	const auto refusing = Module::Load(Checked(no), Nothing());
	ASSERT_NE(refusing.module, nullptr) << refusing.error;
	EXPECT_EQ(refusing.module->AskContextNeed({2560, 1440}, 0, 0).error, "it cannot make a picture of this size (0x8a8a0013)");
}

// The query's bytes: the MXCSR it runs with.
TEST(QssrModule, RunsWithTheGuestsNumbersAndPutsOursBack) {
	MadeUp m;
	m.Start().Enter().Leave(0).Export(kInit).Enter().Leave(0);
	m.Export(kSize).Enter().Code({0x0f, 0xae, 0x1c, 0x24, 0x8b, 0x04, 0x24, 0x48, 0x89, 0x07}); // stmxcsr [rsp]; mov eax, [rsp]; mov [rdi], rax
	m.Code({0x48, 0xc7, 0x47, 0x08}).Word(0x10000).Code({0x48, 0xc7, 0x47, 0x10}).Word(1).Leave(0).MakesContexts();
	const auto before = Common::ReadFpEnv();
	ASSERT_NE(before.mxcsr & 0xffc0u, Common::GuestFpEnv.mxcsr & 0xffc0u);
	const auto loaded = Module::Load(Checked(m), Nothing());
	ASSERT_NE(loaded.module, nullptr) << loaded.error;
	EXPECT_EQ(loaded.module->AskContextNeed({2560, 1440}, 0, 0).bytes, Common::GuestFpEnv.mxcsr);
	EXPECT_EQ(Common::ReadFpEnv().mxcsr, before.mxcsr);
	EXPECT_EQ(Common::ReadFpEnv().control, before.control);
}

TEST(QssrModule, IsNotCalledOnASmallStack) {
	const auto loaded = Module::Load(Checked(Usual()), Nothing());
	ASSERT_NE(loaded.module, nullptr) << loaded.error;
	struct Work {
		const Module* module;
		std::string   error;
	} work {loaded.module.get(), {}};
	pthread_attr_t small;
	pthread_attr_init(&small);
	ASSERT_EQ(pthread_attr_setstacksize(&small, 256u << 10), 0);
	pthread_t thread {};
	ASSERT_EQ(pthread_create(
	              &thread, &small,
	              [](void* p) -> void* {
		              auto* const w = static_cast<Work*>(p);
		              w->error      = w->module->AskContextNeed({2560, 1440}, 0, 0).error;
		              return nullptr;
	              },
	              &work),
	          0);
	pthread_join(thread, nullptr);
	pthread_attr_destroy(&small);
	EXPECT_EQ(work.error, "this thread has too little stack for it");
}

TEST(QssrModule, AnAllowedGapIsNotedWhenItIsCalled) {
	MadeUp m;
	m.Start().Enter().Leave(0).Export(kInit).Enter().Leave(0).AnswersSize().MakesContexts().Export("Function001").Call("Lacking0001");
	EXPECT_EQ(Module::Load(Checked(m), Nothing()).error, "Kyty lacks 1 of the functions it needs: Lacking0001");
	{
		const auto allowed = Module::Load(Checked(m, {"Lacking0001", "NotAnImport"}), Nothing());
		EXPECT_NE(allowed.module, nullptr) << allowed.error;
		EXPECT_EQ(allowed.unanswered, std::vector<std::string> {"Lacking0001"});
	}

	MadeUp calls;
	calls.Start().Enter().Leave(0).Export(kInit).Enter().Call("Lacking0001").Leave(0).AnswersSize().MakesContexts();
	EXPECT_EQ(Module::Load(Checked(calls, {"Lacking0001"}), Nothing()).error, "it called a function that Kyty lacks");

	MadeUp object; // (there is no stand-in for data)
	object.Start().Enter().Leave(0).Export(kInit).Enter().Leave(0).AnswersSize().MakesContexts();
	object.Slot("Lacking0001", STT_OBJECT);
	EXPECT_EQ(Module::Load(Checked(object, {"Lacking0001"}), Nothing()).error, "Kyty lacks 1 of the functions it needs: Lacking0001");
}

// ---- A context ----
Bytes Weights() { // 64 different values in each piece
	Bytes b(0x1000);
	for (size_t i = 0; i < b.size(); i++) b[i] = static_cast<uint8_t>(i * 3 + i / 256);
	return b;
}
WeightsLook LookIn(MadeUp m) {
	const auto loaded = Module::Load(Checked(m), Nothing());
	EXPECT_NE(loaded.module, nullptr) << loaded.error;
	return loaded.module != nullptr ? loaded.module->LookForWeights({1920, 1080}, 0, 0) : WeightsLook {};
}
MadeUp WithContexts(bool copies, bool gives_back) {
	MadeUp m;
	m.Start().Enter().Leave(0).Export(kInit).Enter().Leave(0).AnswersSize().MakesContexts(copies, gives_back);
	m.constants = Weights();
	return m;
}
TEST(QssrModule, SaysWhetherAContextHasTheWeights) {
	const WeightsLook copied = LookIn(WithContexts(true, true));
	EXPECT_EQ(copied.error, "");
	EXPECT_EQ(copied.pieces, 32u);
	EXPECT_EQ(copied.found, 32u);
	const WeightsLook in_place = LookIn(WithContexts(false, true));
	EXPECT_EQ(in_place.error, "");
	EXPECT_EQ(in_place.pieces, 32u);
	EXPECT_EQ(in_place.found, 0u);

	EXPECT_EQ(LookIn(WithContexts(true, false)).error, "it did not give back the memory of the context");
	EXPECT_EQ(LookIn(Usual()).error, "Kyty's table names no weights in it"); // (one value alone, which would be found anywhere)
	MadeUp refuses;
	refuses.Start().Enter().Leave(0).Export(kInit).Enter().Leave(0).AnswersSize().Export(kCreate).Enter().Leave(0x8a8a0008).Export(kRelease).Enter().Leave(0);
	EXPECT_EQ(LookIn(refuses).error, "it made no context: it has too little room (0x8a8a0008)");
}
TEST(QssrImports, ABlockIsLentOnce) {
	const auto map   = Own<int (KYTY_SYSV_ABI*)(void**, size_t, int, int, int64_t, size_t)>(kMap);
	const auto unmap = Own<int (KYTY_SYSV_ABI*)(uint64_t, size_t)>(kUnmap);
	void*      at    = nullptr;
	(void)TakeNotes();
	LendBlock(0x10000, 100);
	EXPECT_NE(map(&at, 99, 0, 0, 0, 0), 0); // another size
	EXPECT_EQ(map(&at, 100, 0, 0, 0, 0), 0);
	EXPECT_EQ(at, reinterpret_cast<void*>(0x10000));
	EXPECT_NE(map(&at, 100, 0, 0, 0, 0), 0);
	EXPECT_NE(unmap(0x10000, 99), 0);
	EXPECT_EQ(unmap(0x10000, 100), 0);
	EXPECT_NE(unmap(0x10000, 100), 0);
	EXPECT_TRUE(TakeBlockBack());
	EXPECT_NE(map(&at, 100, 0, 0, 0, 0), 0);
	LendBlock(0x10000, 100);
	EXPECT_FALSE(TakeBlockBack()); // never taken
	EXPECT_EQ(TakeNotes().trouble.size(), 4u); // (the same trouble twice is one note)
}

// ---- kyty_emulator --qssr-check ----
struct Place { // a folder of the test's own
	std::filesystem::path root = std::filesystem::temp_directory_path() / ("kyty_qssr_check_" + std::to_string(getpid()));
	Place() { std::filesystem::create_directories(root / "game"); }
	~Place() { std::filesystem::remove_all(root); }
};
template <class Run>
std::pair<int, std::string> Said(const Run& run) { // the answer, and what was written
	std::FILE* const out    = std::tmpfile();
	const int        answer = run(out);
	std::string      text(static_cast<size_t>(std::ftell(out)), '\0');
	std::rewind(out);
	text.resize(std::fread(text.data(), 1, text.size(), out));
	std::fclose(out);
	return {answer, text};
}
TEST(QssrCheck, TakesLoadsMeasuresAndKeeps) {
	const Place place;
	MadeUp      m;
	m.Start().Enter().Leave(0).Export(kInit).Enter();
	m.Code({0x48, 0x8d, 0x3d, 0x0a, 0, 0, 0, 0x31, 0xc0}).Call(kPrintf).Code({0xeb, 0x07, 'S', 'E', 'C', 'R', 'E', 'T', 0});
	m.Leave(0).AnswersSize().MakesContexts().Export("Function001").Call("Lacking0001");
	m.constants      = Weights();
	const Bytes file = m.File();
	KnownBuild  build = Recognise(file, {}).build;
	ASSERT_EQ(build.checksum.size(), 64u);
	build.build_text          = "1.2.3.4 build 5";
	build.may_stay_unanswered = {"Lacking0001"};
	build.weights_at          = MadeUp::kReadOnly;
	build.weights_bytes       = 0x1000;
	const Store store(place.root / "qssr", {build});
	const auto  check = [&] { return Said([&](std::FILE* out) { return Check(store, Nothing(), "abc123", out); }); };

	EXPECT_EQ(check(), std::pair(0, std::string("skipped: no copy\n")));
	std::ofstream(place.root / "game" / kLibraryName, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
	ASSERT_EQ(store.TakeFrom(place.root / "game", How::GameStart).step, Taken::Step::Stored);

	const std::string expected = "library: 1.2.3.4 build 5, checksum " + build.checksum +
	                             "\nstart: done\nunanswered imports: 1, all allowed for this build: Lacking0001\n"
	                             "context for 1920x1080: 2073600 bytes (2.0 MiB), alignment 65536, one block\n"
	                             "context for 2560x1440: 3686400 bytes (3.5 MiB), alignment 65536, one block\n"
	                             "context for 3200x1800: 5760000 bytes (5.5 MiB), alignment 65536, one block\n"
	                             "context for 3840x2160: 8294400 bytes (7.9 MiB), alignment 65536, one block\n"
	                             "weights: read in place: no, the library copies them (32 of 32 pieces are in a context as well)\n"
	                             "end: done\ncontext sizes in state.json: kept\n";
	for (int turn = 0; turn < 20; turn++) EXPECT_EQ(check(), std::pair(0, expected)); // (it leaves nothing behind that a next start minds)
	std::ifstream     state(place.root / "qssr" / "state.json");
	const std::string kept {std::istreambuf_iterator<char>(state), {}};
	EXPECT_NE(kept.find("\"bytes\": 3686400"), std::string::npos) << kept;
	EXPECT_NE(kept.find("\"kyty\": \"abc123\""), std::string::npos) << kept;
	EXPECT_EQ(kept.find("SECRET"), std::string::npos);

	// The game has gone, and state.json with it: the copy alone is enough.
	std::filesystem::remove_all(place.root / "game");
	std::filesystem::remove(place.root / "qssr" / "state.json");
	EXPECT_EQ(check(), std::pair(0, expected));

	std::ofstream(place.root / "qssr" / (build.checksum.substr(0, 12) + ".prx"), std::ios::binary | std::ios::trunc) << "cut";
	const auto damaged = check();
	EXPECT_EQ(damaged.first, 1);
	EXPECT_EQ(damaged.second, "library: failed: the stored copy of 1.2.3.4 build 5: the file is too short\n");
}

// Its messages say what is wrong, but they are the library's text: no line of the log has them.
TEST(QssrModule, KeepsItsMessagesOutOfTheLog) {
	MadeUp m;
	m.Start().Enter().Leave(0).Export(kInit).Enter();
	m.Code({0x48, 0x8d, 0x3d, 0x0a, 0, 0, 0, 0x31, 0xc0}).Call(kPrintf).Code({0xeb, 0x07, 'S', 'E', 'C', 'R', 'E', 'T', 0}); // printf("SECRET") past the jump
	m.Leave(0x8a8a000d).AnswersSize().MakesContexts();
	Logged                    logged;
	testing::internal::CaptureStderr();
	testing::internal::CaptureStdout();
	const std::string error = Module::Load(Checked(m), Nothing()).error;
	const std::string said  = testing::internal::GetCapturedStderr() + testing::internal::GetCapturedStdout();
	EXPECT_EQ(error, "a value is out of its range (0x8a8a000d)");
	EXPECT_EQ(said.find("SECRET"), std::string::npos);
	EXPECT_TRUE(Lines().empty());
}

// ---- The functions of the import table ----
TEST(QssrImports, TestsOfNumbers) {
	using Test             = int (KYTY_SYSV_ABI*)(float);
	const auto  finite     = Own<Test>("Q8pvJimUWis");
	const auto  infinite   = Own<Test>("rDMyAf1Jhug");
	const float inf        = std::numeric_limits<float>::infinity();
	const float cases[][3] = {{0, 1, 0},    {-0.0f, 1, 0}, {1, 1, 0},   {std::numeric_limits<float>::max(), 1, 0}, {std::numeric_limits<float>::denorm_min(), 1, 0},
	                          {inf, 0, 1}, {-inf, 0, 1},  {std::numeric_limits<float>::quiet_NaN(), 0, 0}};
	for (const auto& c: cases) {
		EXPECT_EQ(finite(c[0]) != 0, c[1] != 0) << c[0];
		EXPECT_EQ(infinite(c[0]) != 0, c[2] != 0) << c[0];
	}
}
TEST(QssrImports, PowersOfTwo) {
	const auto exp2 = Own<float (KYTY_SYSV_ABI*)(float)>("wuAQt-j+p4o");
	EXPECT_EQ(exp2(0), 1.0f);
	EXPECT_EQ(exp2(-3), 0.125f);
	EXPECT_EQ(exp2(10), 1024.0f);
	EXPECT_FLOAT_EQ(exp2(0.5f), 1.41421356f);
	EXPECT_EQ(exp2(1000), std::numeric_limits<float>::infinity());
	EXPECT_EQ(exp2(-1000), 0.0f);
	EXPECT_TRUE(std::isnan(exp2(std::numeric_limits<float>::quiet_NaN())));
}
TEST(QssrImports, MaximumIsAValueAndFindIsAPlace) {
	const auto     most    = Own<uint32_t (KYTY_SYSV_ABI*)(const uint32_t*, const uint32_t*)>("fxmF53LHALE");
	const uint32_t words[] = {3, 0xffffffffu, 0x80000000u};
	EXPECT_EQ(most(words, words + 3), 0xffffffffu); // (without a sign)
	EXPECT_EQ(most(words, words + 1), 3u);
	EXPECT_EQ(most(words + 2, words + 3), 0x80000000u);
	EXPECT_EQ(most(words, words), 0u);

	const auto     find    = Own<const uint64_t* (KYTY_SYSV_ABI*)(const uint64_t*, const uint64_t*, uint64_t)>("3sssb+7Wn9M");
	const uint64_t eight[] = {5, 1ull << 40u, 5};
	EXPECT_EQ(find(eight, eight + 3, 5), eight);
	EXPECT_EQ(find(eight, eight + 3, 1ull << 40u), eight + 1);
	EXPECT_EQ(find(eight, eight + 3, 0), eight + 3);
	EXPECT_EQ(find(eight, eight, 5), eight);
}
TEST(QssrImports, BoundedPrint) {
	const auto print = Own<int (KYTY_SYSV_ABI*)(char*, size_t, const char*, ...)>("3BytPOQgVKc");
	char       text[8];
	EXPECT_EQ(print(text, sizeof(text), "%03zu", size_t {7}), 3);
	EXPECT_STREQ(text, "007");
	EXPECT_EQ(print(text, 4, "%d %.1f", 12, 3.5), 6); // (what it would have been)
	EXPECT_STREQ(text, "12 ");
	EXPECT_LT(print(text, sizeof(text), nullptr), 0);
	EXPECT_STREQ(text, "");
	std::strcpy(text, "kept");
	EXPECT_LT(print(text, 0, "x"), 0);
	EXPECT_LT(print(text, SIZE_MAX, "x"), 0);
	EXPECT_STREQ(text, "kept");
	EXPECT_LT(print(nullptr, sizeof(text), "x"), 0);
}
TEST(QssrImports, DeleteIsNotExpected) {
	const auto give_back = Own<void (KYTY_SYSV_ABI*)(void*, size_t)>("lYDzBVE5mZs");
	(void)TakeNotes();
	give_back(nullptr, 16);
	EXPECT_TRUE(TakeNotes().trouble.empty());
	int something = 0;
	give_back(&something, sizeof(something));
	EXPECT_EQ(TakeNotes().trouble.size(), 1u);
}
TEST(QssrImports, NotesHaveAnEnd) {
	const auto map = Own<int (KYTY_SYSV_ABI*)(void**, size_t, int, int, int64_t, size_t)>(kMap);
	(void)TakeNotes();
	for (size_t i = 0; i < 1000; i++) EXPECT_NE(map(nullptr, i, 0, 0, 0, 0), 0);
	EXPECT_EQ(TakeNotes().trouble.size(), 16u);
	EXPECT_TRUE(TakeNotes().trouble.empty());
}

// Everything that this known build imports has an answer here, but for what its row in beta/qssr allows.
TEST(QssrImports, TheKnownBuildHasAllItNeeds) {
	static constexpr const char* kFunctions[] = {
	    "+kSrjIVxKFE", "+u6dKSLWM2o", "-HOOCn0JY48", "-KRzWekV120", "-RnpfpxIhec", "-vnlTPPXPrw", "03RZmELWWzw", "0ZOG0jc9nRg", "0fWWK5uG9rQ",
	    "0o3VDdtA6nM", "1-gUn1PI4Sw", "1DeUNpRIDDA", "1q1titRBL6o", "1rZSWUv1IRc", "1tB0xkLNjcw", "23LRUSvYu1M", "2JtWUUiYBXs", "2ccJz9LQI+w",
	    "3KDcnM3lrcU", "3ZWa3AoyWZQ", "43WJ08sSugE", "57labkp+rSQ", "6DFuRKT4C9w", "6ee9Hd3EWXQ", "6lNcCp+fxi4", "6mFxkVqdmbQ", "6nths4DHNrs",
	    "7Wa3aeJgeVU", "7nOoijNPvEU", "7toV+elXqNM", "8Kly1JrJUlw", "8N2tmT3jmC8", "9S4noWrUI0s", "AFIh8SQkYlQ", "Abendgtz+3o", "B+aG9DUnTKA",
	    "BIPexNBSGog", "BYcSvEsINWU", "BfBDZGbti7A", "C4l9fB17t8w", "CbQh3DKMSno", "CtB+A9-VxO0", "D9sr1xGUriE", "DwICrVxerkY", "EJBA4dbmvfg",
	    "F8NLhWvFemI", "FcgdDM3MB+k", "FneFypEDRgY", "FuVbkyKlf+s", "G0jrLdvEqDw", "GBCh3zCihoU", "GPbUp9jXQa8", "GXBlM-ekzrI", "H6vHS5cidSA",
	    "H7uZqCoNuWk", "ICkECTBxrMw", "Ikfdt-rIqCE", "IxYiarKlXxM", "J8YCgfKAMQs", "JOWmDrl+j20", "JrtiDtKeS38", "K2mciNVxUCE", "KT-hTp-Ch14",
	    "KjPeVduz6jU", "LFSPFmGc9Hg", "LHFXRrlTPD8", "Lkf86B98qPc", "LtTouSCZjHM", "M0ttm8h7SKA", "MDLD5Ly94Xk", "MMlmJAL7N5w", "MWiElSNE8j8",
	    "MlEw1feXcjg", "N7M3+N-sBCw", "NKIzURsgV7I", "ORWsxIbk4TE", "P1CugZ99Uzc", "PxKWV2fVAps", "QIXCsbipds0", "QhCbS4X9Rl8", "QhPDD513V0w",
	    "Qrj4c+61z4A", "Rlx+bykm0r0", "RmaJwLtc8rY", "T6xuVw0KUJo", "T9fjQIINoeE", "TGEZzUWLbrc", "TRO721eVt4g", "UQGTw4xRlcM", "UZbQjYAwwXM",
	    "V++UgBtQhn0", "VEGu4dixjUg", "VmW0Tdpy420", "W0WEyog0f74", "WmAc2MEj6Io", "WrdP9Zxx3lQ", "XKKuA6VkSRc", "XN+Iuu7XsM8", "Y-5vneiBtzk",
	    "Y3ymLfZ1384", "YUeqkyT7mEQ", "YWTKOju587o", "Yw0jKSqop+E", "ZvwO9euwYzc", "aJf+j5yntiU", "aP1Ki9G3++4", "b-oySn+G2tE", "b5u0Jzm8TF8",
	    "bbFueFP+J4k", "bxGoVxpdSPQ", "cFazmnXpJOE", "ca4KPvp0qLQ", "cdDRpqcFGbU", "cpCILPya5Zk", "cxPZ4Wgvdj8", "d-6uF9sZDIU", "d4NZIlguzv0",
	    "da1Sm8-QDoU", "dbOlWdppb4o", "dolOmWH+huQ", "e1DFTg+Sd8U", "eAy8eGNsCuU", "eCjKaqeeQ5s", "eWaWyFegzgQ", "eZ4+17OQz4Q", "ebixW91gpPw",
	    "ewobAQeMo5k", "f3dg2CSgRKY", "fPSCdQxgpSw", "fRG-JOH5+sI", "fd5Bp5tGTgo", "gQkqkLttcpw", "hEK26Wdny6s", "hFQ9pUxoLQ4", "hL7C0IRpWZI",
	    "hcIxS8pmXF4", "htn36gPnBk4", "hvUfkUIQcOE", "i1jyy49AjXU", "idlaArvdXEs", "j3EtxFkSIhQ", "j4emHHndCPY", "jt3pl7EN17o", "k-JpyR2dYAM",
	    "k3GhuSNmBLU", "kUlvghKs-mA", "l4fM9K-Lyks", "mR9j7+SfM34", "mStuvI0zOtc", "mljzuGDZRQ4", "ms1xVoZ-Vwc", "n2fD4A+pb+g", "n485EBnIWmk",
	    "n8vgpaQg6dA", "nCUgItdN2ms", "nNlUtdDDvZ0", "opR1JeJZCBU", "ou16V5hh5sg", "oz6zQq1JwCE", "ozKzBP4aki4", "p9tI+yTvx68", "pFLArOT53+w",
	    "pYoKs3lPy88", "pxx-GoOSdw4", "q4VuU-QsLOE", "q88lQ+GP5Yk", "qMlfB1ZhMDc", "qj7QZpgr9Uw", "qyM2bxYFPAk", "qzMN2XKGA4k", "r98I08t+LOg",
	    "rP5xLdOf26k", "rUuVjyR+Rd4", "rVOmPz2RBlg", "s+VGAMDQ0AQ", "szG7hz2yEhA", "t1vNu082-jM", "t7PlZ9nt5Lc", "tSBxhAPyytQ", "tmy-+rBpspY",
	    "u2T2DiA5hRI", "uZW-mqsxkrM", "vLrBL8DQiz8", "vRoArM9zaIk", "vcmNN+AAXnY", "vieBRwlh1Lw", "vuSXe69VILM", "w1KFAHVqpaU", "w4-d0n60hdo",
	    "w6Dj1VJt5qY", "w8HVkEeXPv8", "wRbq6ZjNop4", "whb1RL7K4Ss", "wr23dPKyWc0", "xAeBOa0A3kk", "xSAR0LTcRKM", "y5K5tPktiL8", "yUBESvCCJ4I",
	    "yheJGN-ay+A", "ypVBz4uPKcQ", "z2duB-hHQSM", "zARR5aCmkoY", "zfcxg-ewMK8", "zg6u-N6Otxs", "ziVA3whp3p4", "PjS5uASwcV8", "H2e8t5ScQGc",
	    "8zTFvBIAIN8", "eLdDw6l0-bU", "Q3VBxCXhUHs", "6sJWiWSRuqk", "wuAQt-j+p4o", "hcuQgD53UxM", "YQ0navp+YIc", "Q8pvJimUWis", "Ovb2dSJOAuE",
	    "rDMyAf1Jhug", "fxmF53LHALE", "3BytPOQgVKc", "3sssb+7Wn9M", "lYDzBVE5mZs", "+P6FRGH4LfA", "Ou3iL1abvng", "tU5e3f9gSiU", "L-Q3LEjIbgA",
	    "cQke9UuBQOk", "vSMAm3cxYTY", "1jfXLRVzisc",
	};
	SymbolDatabase kyty;
	Libs::InitAll(&kyty);
	std::vector<std::string> lacking;
	for (const char* code: kFunctions) {
		if (OwnAnswer(code) == 0 && kyty.FindByNid(code, SymbolType::Func) == nullptr) lacking.emplace_back(code);
	}
	for (const char* code: {"ZT4ODD2Ts9o", "f7uOxY9mM1U"}) {
		if (kyty.FindByNid(code, SymbolType::Object) == nullptr) lacking.emplace_back(code);
	}
	const auto known = ReadKnownBuilds(KYTY_QSSR_KNOWN_BUILDS);
	ASSERT_EQ(known.error, "");
	const auto row = std::find_if(known.builds.begin(), known.builds.end(), [](const KnownBuild& b) { return b.build_text == "15.0.0.0 build 80"; });
	ASSERT_NE(row, known.builds.end());
	for (const std::string& code: lacking) {
		EXPECT_NE(std::find(row->may_stay_unanswered.begin(), row->may_stay_unanswered.end(), code), row->may_stay_unanswered.end())
		    << code << " is imported, Kyty lacks it, and the build's row does not allow that: the library would not be loaded";
	}
	EXPECT_EQ(std::size(kFunctions), 228u);
}

// KYTY_AGC_WORDS=1 has two places for a version. The library takes one and leaves the title's version alone; when the title has both, the library is refused.
TEST(QssrAgcWords, TakesASecondVersionOrIsRefused) {
	if (!Libs::Graphics::AgcWords::On()) GTEST_SKIP() << "only with KYTY_AGC_WORDS=1";
	namespace Words = Libs::Graphics::AgcWords::Gen5;
	EXPECT_NE(Module::Load(Checked(Usual()), Nothing()).module, nullptr);
	ASSERT_EQ(Words::AgcInit(nullptr, 11), 0); // the title's
	EXPECT_EQ(Words::AgcRegisterDefaultsVersion(), 11u);
	EXPECT_NE(Module::Load(Checked(Usual()), Nothing()).module, nullptr);
	EXPECT_EQ(Words::AgcRegisterDefaultsVersion(), 11u);

	MadeUp third;
	third.Start().Enter().Leave(0).Export(kInit).Enter().InitsAgc(12).Leave(0).AnswersSize().MakesContexts();
	const std::string error = Module::Load(Checked(third), Nothing()).error;
	EXPECT_NE(error.find("in two versions already"), std::string::npos) << error;
}

} // namespace

int main(int argc, char** argv) {
	testing::InitGoogleTest(&argc, argv);
	Common::InitializeThreads();
	static Common::Subsystems subsystems;
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::Memory::Lifecycle>();
	const int failed = RUN_ALL_TESTS();
	if (failed != 0 || Libs::Graphics::AgcWords::On()) return failed;
	setenv("KYTY_AGC_WORDS", "1", 1);
	std::fflush(nullptr);
	execv("/proc/self/exe", argv);
	return 1;
}
