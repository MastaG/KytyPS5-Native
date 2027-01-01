// Where a patch file's writes go (loader/gamePatch.cpp): to the one place whose bytes are the ones it replaces, or nowhere, and then the
// player reads why. A made-up executable of two segments, in memory as the loader maps one.

#include "loader/gamePatch.h"

#include "common/file.h"
#include "graphics/picture/control/imageOptionsCatalog.h"
#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/loadedCode.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

// What gamePatch.cpp asks of the rest of the loader.
namespace Loader {
Program::Program()  = default;
Program::~Program() = default;
ThreadLocalStorage::~ThreadLocalStorage() = default;
std::string g_running = "PPSA00001"; // the title id of the game that runs
bool        SystemContentParamSfoGetString(const char* name, std::string* value) {
	*value = std::strcmp(name, "TITLE_ID") == 0 ? g_running : "01.000.000";
	return true;
}
} // namespace Loader
namespace Libs::LibKernel::Memory {
std::map<uint64_t, uint64_t> g_caves;
uint64_t                     AllocateRuntimeMemory(uint64_t address, uint64_t size, Common::VirtualMemory::Mode, const char*, bool) {
    void* p = ::mmap(reinterpret_cast<void*>(address), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return 0;
    g_caves[address] = size;
    return address;
}
bool FreeGuestMemory(uint64_t address, uint64_t size) {
	return g_caves.erase(address) == 1 && ::munmap(reinterpret_cast<void*>(address), size) == 0;
}
} // namespace Libs::LibKernel::Memory

namespace {

int g_failures = 0;
#define CHECK(x)                                                                                                                                              \
	do {                                                                                                                                                      \
		if (!(x)) {                                                                                                                                           \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                                                                          \
			g_failures++;                                                                                                                                     \
		}                                                                                                                                                     \
	} while (false)

namespace Patch = Loader::GamePatch;
using Bytes     = std::vector<uint8_t>;

constexpr uint64_t kText = 0x4000, kData = 0x4000, kSize = 0x8000; // code from 0, data behind it
constexpr uint64_t kFirst = 0x100, kSecond = 0x900;               // the same six bytes at both
constexpr uint64_t kOnce = 0x500, kZeroData = 0x4100, kNotZero = 0x600;
const Bytes        kTwice = {0x8b, 0x83, 0xf0, 0x23, 0x00, 0x00}, kLoad = {0x48, 0x8b, 0x05, 0x7a, 0x02, 0x71};

class Game {
public:
	// `code`: how long the code is; the rest of its last page is zeros.
	explicit Game(uint64_t code = kText): dir_(std::filesystem::temp_directory_path() / ("kyty-game-patch-" + std::to_string(getpid()))) {
		std::filesystem::create_directories(dir_);
		// (with room behind it for a code cave)
		auto* room = static_cast<uint8_t*>(::mmap(nullptr, kSize * 4, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
		::munmap(room, kSize * 4);
		image_ = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(room) + kSize - 1) & ~(kSize - 1));
		CHECK(::mmap(image_, kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == image_);
		std::fill(image_, image_ + code, 0x90);
		for (const auto at: {kFirst, kSecond}) std::copy(kTwice.begin(), kTwice.end(), image_ + at);
		std::copy(kLoad.begin(), kLoad.end(), image_ + kOnce);
		shipped_.assign(image_, image_ + kSize);

		std::vector<uint8_t> file(0x1000 + kSize);
		Loader::Elf64_Ehdr   e {};
		std::memcpy(e.e_ident, "\x7f"
		                       "ELF\x02\x01\x01\x09",
		            8);
		e.e_type = Loader::ET_DYNEXEC, e.e_machine = Loader::EM_X86_64, e.e_version = 1, e.e_phoff = sizeof(e);
		e.e_phentsize = sizeof(Loader::Elf64_Phdr), e.e_phnum = 2;
		const Loader::Elf64_Phdr segments[2] = {{Loader::PT_LOAD, 5, 0x1000, 0, 0, code, code, 0x4000},
		                                        {Loader::PT_OS_RELRO, 6, 0x1000 + kData, kData, 0, kSize - kData, kSize - kData, 0x4000}};
		std::memcpy(file.data(), &e, sizeof(e));
		std::memcpy(file.data() + sizeof(e), segments, sizeof(segments));
		std::copy(shipped_.begin(), shipped_.end(), file.begin() + 0x1000);
		std::ofstream(dir_ / "eboot.bin", std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
		program_.file_name = dir_ / "eboot.bin";
		program_.elf       = std::make_unique<Loader::Elf64>();
		program_.elf->Open(program_.file_name);
		program_.base_vaddr  = reinterpret_cast<uint64_t>(image_);
		program_.mapped_size = kSize;
	}
	~Game() {
		Patch::Clear();
		::munmap(image_, kSize);
		std::filesystem::remove_all(dir_);
	}
	// Applies a file to the executable as it was shipped; false as GamePatch::Apply.
	bool Apply(const std::string& text, const char* name = "patch.json") {
		Patch::Clear();
		std::copy(shipped_.begin(), shipped_.end(), image_);
		std::ofstream(File(name)) << text;
		return Patch::Apply({File(name)}, &program_, {&program_});
	}
	// Several files at once, on the executable as it was shipped: {name, text}.
	bool ApplyAll(const std::vector<std::pair<const char*, std::string>>& files, bool behind_fix = false) {
		Patch::Clear();
		if (!behind_fix) std::copy(shipped_.begin(), shipped_.end(), image_);
		std::vector<std::filesystem::path> paths;
		for (const auto& [name, text]: files) {
			paths.push_back(File(name));
			std::ofstream(paths.back()) << text;
		}
		return Patch::Apply(paths, &program_, {&program_});
	}
	// One of Kyty's fixes on the shipped executable, and a file applied behind it.
	void Fix(uint32_t rva, const Bytes& from, const Bytes& to) {
		std::copy(shipped_.begin(), shipped_.end(), image_);
		Unfix();
		Loader::BytePatch patch {.rva = rva, .len = static_cast<uint8_t>(from.size())};
		std::copy(from.begin(), from.end(), patch.from), std::copy(to.begin(), to.end(), patch.to);
		CHECK(Loader::Look(Loader::CodeOf(&program_), patch) == Loader::PatchPlace::Fits && Loader::Write(Loader::CodeOf(&program_), patch));
	}
	void Unfix() { program_.code_changes.clear(); }
	bool ApplyBehindFix(const std::string& text, const char* name) {
		Patch::Clear();
		std::ofstream(File(name)) << text;
		return Patch::Apply({File(name)}, &program_, {&program_});
	}
	bool Has(uint64_t rva, const Bytes& bytes) const { return std::equal(bytes.begin(), bytes.end(), image_ + rva); }
	bool Untouched() const { return std::equal(shipped_.begin(), shipped_.end(), image_); }
	std::filesystem::path File(const char* name) const { return dir_ / name; }
	Loader::CodeRoom&     Room() { return program_.code_room; }
	std::optional<Loader::CodeRoom::Pieces> KytyTakes() { return Room().Take(Loader::CodeOf(&program_), 64, 64); }

private:
	std::filesystem::path dir_;
	uint8_t*              image_ = nullptr;
	Bytes                 shipped_;
	Loader::Program       program_;
};

std::string Hex(const Bytes& bytes) {
	std::string out;
	char        two[3];
	for (const uint8_t b: bytes) std::snprintf(two, sizeof(two), "%02x", b), out += two;
	return out;
}
struct W {
	uint64_t address;
	Bytes    off, on;
};
std::string File(const std::vector<W>& writes, const char* more = "") {
	std::string memory;
	char        address[32];
	for (const auto& w: writes) {
		std::snprintf(address, sizeof(address), "%llx", static_cast<unsigned long long>(w.address));
		memory += std::string(memory.empty() ? "" : ",") + R"({"offset": ")" + address + R"(", "off": ")" + Hex(w.off) + R"(", "on": ")" + Hex(w.on) + "\"}";
	}
	return R"({"id": "PPSA00001", "version": "01.000.000", "process": "eboot.bin", )" + std::string(more) + R"("mods": [{"name": "One", "memory": [)" + memory + "]}]}";
}
bool Applied() {
	const auto list = Patch::ListCheats();
	return list.size() == 1 && list[0].enabled && list[0].applied && list[0].refused.empty();
}
std::string Refused() {
	const auto list = Patch::ListCheats();
	return list.size() == 1 && list[0].enabled && !list[0].applied ? list[0].refused : "";
}
const Bytes kNew = {0xb8, 0x03, 0x00, 0x00, 0x00, 0x90};

// Bytes that are in the executable twice: the file's address says which are meant.
void TestTheAddressDecides(Game& game) {
	for (const uint64_t base: {uint64_t {0x400000}, uint64_t {0}}) {
		for (const uint64_t at: {kSecond, kFirst}) {
			CHECK(game.Apply(File({{base + at, kTwice, kNew}})) && Applied());
			CHECK(game.Has(at, kNew) && game.Has(at == kFirst ? kSecond : kFirst, kTwice));
		}
	}
}
// Addresses of another kind: only where one place alone fits.
void TestAnotherBase(Game& game) {
	constexpr uint64_t kOther = 0x926340000;
	CHECK(game.Apply(File({{kOther + kOnce, kLoad, kNew}})) && Applied() && game.Has(kOnce, kNew));
	CHECK(game.Apply(File({{kOther + kSecond, kTwice, kNew}})) && game.Untouched());
	CHECK(Refused().find("more than one place") != std::string::npos);
	// (a second write tells the two apart)
	CHECK(game.Apply(File({{kOther + kSecond, kTwice, kNew}, {kOther + kOnce, kLoad, kNew}})) && Applied());
	CHECK(game.Has(kSecond, kNew) && game.Has(kOnce, kNew) && game.Has(kFirst, kTwice));
}
void TestZeros(Game& game) {
	const Bytes zeros(4), new4 = {1, 2, 3, 4};
	CHECK(game.Apply(File({{kOnce, kLoad, kNew}, {kZeroData, zeros, new4}})) && Applied() && game.Has(kZeroData, new4)); // zeros that are there
	CHECK(game.Apply(File({{kOnce, kLoad, kNew}, {kNotZero, zeros, new4}})) && game.Untouched());                        // and not
	CHECK(Refused().find("zeros") != std::string::npos);
	CHECK(game.Apply(File({{kOnce, kLoad, kNew}, {kSize + 0x10, zeros, new4}})) && Applied()); // behind the module: a cave
	CHECK(game.Has(kOnce, kNew) && game.Has(kSize + 0x10, new4) && Libs::LibKernel::Memory::g_caves.size() == 1);
	CHECK(game.Apply(File({{kNotZero, zeros, new4}})) && game.Untouched() && !Refused().empty()); // nothing but zeros: no place to know it by
}
void TestOtherCode(Game& game) {
	Bytes other = kLoad;
	other[2]    = 0x0d;
	CHECK(game.Apply(File({{kOnce, other, kNew}})) && game.Untouched());
	CHECK(Refused().find("Another version") != std::string::npos);
}
// source_base: one place, every byte, or the start fails (the shipped start plans, whose failure must not pass unseen).
void TestExactPlace(Game& game) {
	const char* exact = R"("source_base": "0", )";
	CHECK(game.Apply(File({{kSecond, kTwice, kNew}}, exact)) && Applied() && game.Has(kSecond, kNew) && game.Has(kFirst, kTwice));
	CHECK(game.Apply(File({{kZeroData, Bytes(4), {1, 2, 3, 4}}}, exact)) && Applied() && game.Has(kZeroData, {1, 2, 3, 4})); // (any segment that is loaded)
	CHECK(!game.Apply(File({{kSecond + 1, kTwice, kNew}}, exact)) && game.Untouched());
}
// A plan names one region's copy: it fits the title's other regions, at the same version, and no other title.
void TestOtherRegions(Game& game) {
	const auto plan = [](std::string id, const char* version) {
		auto text = File({{kOnce, kLoad, kNew}}, R"("source_base": "0", )");
		text.replace(text.find("PPSA00001"), 9, id);
		return text.replace(text.find("01.000.000"), 10, version);
	};
	int regions = 0;
	for (const auto& title: Picture::Control::Catalog::kTitles) {
		if (title.region_of[0] == '\0') continue;
		regions++;
		Loader::g_running = title.title;
		CHECK(game.Apply(plan(title.region_of, "01.000.000")) && Applied() && game.Has(kOnce, kNew));
		CHECK(!game.Apply(plan(title.region_of, "01.000.001")) && game.Untouched());
		CHECK(!game.Apply(plan("PPSA00001", "01.000.000")) && game.Untouched());
		Loader::g_running = title.region_of; // (and the other way round)
		CHECK(game.Apply(plan(title.title, "01.000.000")) && Applied());
	}
	CHECK(regions >= 1);
	Loader::g_running = "PPSA00001";
}
// A patch of an XML file that is left out stays chosen, says so, and is not lost when another is switched.
void TestLeftOutStaysChosen(Game& game) {
	const char* text = R"(<Patch><TitleID><ID>PPSA00001</ID></TitleID>
	  <Metadata Name="Here" AppVer="mask" AppElf="eboot.bin"><PatchList><Line Type="mask" Address="48 8b 05 7a" Offset="0" Value="b80300000090"/></PatchList></Metadata>
	  <Metadata Name="Gone" AppVer="mask" AppElf="eboot.bin"><PatchList><Line Type="mask" Address="de ad be ef" Value="90"/></PatchList></Metadata>
	  <Metadata Name="Older" AppVer="00.900.000" AppElf="eboot.bin"><PatchList><Line Type="bytes" Address="0x400500" Value="90"/></PatchList></Metadata></Patch>)";
	std::ofstream(game.File("patch.xml.enabled")) << "Here\nGone\nOlder\n";
	CHECK(game.Apply(text, "patch.xml") && game.Has(kOnce, kNew));
	const auto list = Patch::ListCheats();
	CHECK(list.size() == 3 && list[0].applied && list[0].refused.empty());
	for (size_t i = 1; i < list.size(); i++) CHECK(list[i].enabled && !list[i].applied && !list[i].refused.empty());
	CHECK(Patch::ToggleCheat(0).ok);
	std::ifstream     in(game.File("patch.xml.enabled"));
	const std::string kept {std::istreambuf_iterator<char>(in), {}};
	CHECK(kept.find("Here\n") == std::string::npos && kept.find("Gone\n") != std::string::npos && kept.find("Older\n") != std::string::npos);
}

// Expect: the bytes a line replaces, else the whole patch is left out. Switch: a variable of the environment that leaves it out at 0.
void TestExpectAndSwitch(Game& game) {
	const auto file = [](const char* more, const char* expect, const char* switch_name) {
		return std::string(R"(<Patch><TitleID><ID>PPSA00001</ID></TitleID><Metadata Name="One" Note="What it does" AppVer="01.000.000" AppElf="eboot.bin")") + switch_name +
		       "><PatchList><Line Type=\"bytes\" Address=\"0x404100\" Value=\"01020304\"" + more + "/><Line Type=\"bytes\" Address=\"0x400500\" Value=\"b80300000090\"" + expect +
		       "/></PatchList></Metadata></Patch>";
	};
	const char *right = R"( Expect="48 8b 05 7a 02 71")", *zeros = R"( Expect="00000000")", *by = R"( Switch="KYTY_TEST_PATCH")";
	std::ofstream(game.File("patch.xml.enabled")) << "One\n";
	CHECK(game.Apply(file(zeros, right, ""), "patch.xml") && Applied() && game.Has(kOnce, kNew) && game.Has(kZeroData, {1, 2, 3, 4}));
	CHECK(Patch::ListCheats()[0].note == "What it does");
	CHECK(game.Apply(file(zeros, R"( Expect="488b057a0272")", ""), "patch.xml") && game.Untouched() && Refused().find("Another version") != std::string::npos);
	CHECK(game.Apply(file(R"( Expect="00000001")", right, ""), "patch.xml") && game.Untouched() && !Refused().empty());
	CHECK(game.Apply(file(zeros, R"( Expect="488b")", ""), "patch.xml") && game.Untouched() && Patch::TakeUnread() == "patch.xml"); // (a mistake in the file)
	CHECK(game.Apply(file(zeros, right, R"( Switch="HOME")"), "patch.xml") && game.Untouched() && Patch::TakeUnread() == "patch.xml");
	for (const char* value: {"0", "1", ""}) {
		setenv("KYTY_TEST_PATCH", value, 1);
		CHECK(game.Apply(file(zeros, right, by), "patch.xml"));
		CHECK(std::string(value) == "0" ? game.Untouched() && Refused().find("KYTY_TEST_PATCH=0") != std::string::npos : Applied());
	}
	unsetenv("KYTY_TEST_PATCH");
	CHECK(game.Apply(file(zeros, right, by), "patch.xml") && Applied());
}

// The zeros behind the code: a fix of Kyty's comes before a patch (loader/codeRoom.h).
void TestTheRoomBehindTheCode(Game& game) {
	const uint64_t room = kText - 0x3000 + 0x800;
	const Bytes    zeros(6), code = {0xc3, 0x90, 0x90, 0x90, 0x90, 0x90};
	const char*    exact = R"("source_base": "0", )";
	for (const char* more: {"", exact}) {
		game.Room() = {};
		CHECK(game.Apply(File({{kOnce, kLoad, kNew}}, more)) && Applied() && !game.Room().Players()); // elsewhere: the room is free
		CHECK(game.KytyTakes());
		game.Room() = {};
		CHECK(game.Apply(File({{kOnce, kLoad, kNew}, {room, zeros, code}}, more)) && Applied() && game.Has(room, code) && game.Room().Players());
		CHECK(!game.KytyTakes());
		game.Room() = {};
		CHECK(game.Apply(File({{kOnce, kLoad, kNew}}, more)) && game.KytyTakes()); // (the zeros are there again)
		CHECK(Patch::TakeNotice().empty());
		CHECK(game.Apply(File({{kOnce, kLoad, kNew}, {room + 0x1000, zeros, code}}, more)) && game.Untouched() && Refused().find("Kyty's own fixes") != std::string::npos);
		CHECK(Patch::TakeNotice() == "One" && Patch::TakeNotice().empty()); // (the player is told, once)
		CHECK(game.Apply(File({{kOnce, kLoad, kNew}}, more)) && Applied()); // one that does not need it
	}
	// With a block of Kyty's own (codeRoom.h) a patch has the room, and Kyty's fixes are there too.
	game.Room() = {};
	game.Room().GiveOwn(0x8000, 0xc000);
	CHECK(game.Apply(File({{kOnce, kLoad, kNew}, {room + 0x1000, zeros, code}})) && Applied() && game.Has(room + 0x1000, code) && game.Room().Players() && Patch::TakeNotice().empty());
	// CodeRoom="written": the patch has the pages from its first byte there on, Kyty what lies before them, whoever comes first.
	const auto xml = [&](const char* says, const char* at) {
		return std::string(R"(<Patch><TitleID><ID>PPSA00001</ID></TitleID><Metadata Name="One" AppVer="01.000.000" AppElf="eboot.bin")") + says + "><PatchList><Line Type=\"bytes\" Address=\"" + at +
		       R"(" Value="c39090909090" Expect="000000000000"/><Line Type="bytes" Address="0x400500" Value="b80300000090" Expect="488b057a0271"/></PatchList></Metadata></Patch>)";
	};
	std::ofstream(game.File("patch.xml.enabled")) << "One\n";
	for (const char* says: {"", R"( CodeRoom="written")"}) {
		game.Room() = {};
		CHECK(game.Apply(xml(says, "0x403e00"), "patch.xml") && Applied() && game.Has(0x3e00, code) && game.Room().Players() == (*says == 0));
		const auto kytys = game.KytyTakes();
		CHECK(kytys.has_value() == (*says != 0) && (!kytys || (kytys->code < 0x3000 && kytys->data == 0x3000 - 64)));
		game.Room() = {};
		CHECK(game.KytyTakes()->data == 0x3000 - 64 && game.Apply(xml(says, "0x403e00"), "patch.xml"));
		CHECK(*says != 0 ? Applied() && game.Has(0x3e00, code) : game.Untouched() && Refused().find("Kyty's own fixes") != std::string::npos);
		CHECK(game.Apply(xml(says, "0x402f00"), "patch.xml") && game.Untouched() && !Refused().empty()); // in a page of Kyty's
	}
	game.Room() = {};
	CHECK(game.Apply(xml(R"( CodeRoom="all")", "0x403e00"), "patch.xml") && game.Untouched() && Patch::TakeUnread() == "patch.xml"); // (a mistake in the file)
	game.Room() = {};
	// Two files with a patch there: each may use the zeros beside its own, unless both say that they do not.
	for (const char* first: {"", R"( CodeRoom="written")"}) {
		for (const char* then: {"", R"( CodeRoom="written")"}) {
			const auto by = [](const char* says, const char* at) {
				return std::string(R"(<Patch><TitleID><ID>PPSA00001</ID></TitleID><Metadata Name=")") + at + R"(" AppVer="01.000.000" AppElf="eboot.bin")" + says + "><PatchList><Line Type=\"bytes\" Address=\"" + at +
				       R"(" Value="0102"/></PatchList></Metadata></Patch>)";
			};
			std::ofstream(game.File("a.xml.enabled")) << "0x403e00\n", std::ofstream(game.File("b.xml.enabled")) << "0x403e80\n";
			const bool both = *first != 0 && *then != 0;
			CHECK(game.ApplyAll({{"a.xml", by(first, "0x403e00")}, {"b.xml", by(then, "0x403e80")}}) && game.Has(0x3e00, {1, 2}) && game.Has(0x3e80, both ? Bytes {1, 2} : Bytes {0, 0}));
			CHECK(Patch::ListCheats()[0].applied && Patch::ListCheats()[1].applied == both && Patch::TakeNotice() == (both ? "" : "0x403e80"));
			game.Room() = {};
		}
	}
}

// Code that one of Kyty's fixes has changed: the patch that is for it is left out with the fix as the cause, whatever kind of file it is in, and the others stay.
void TestAFixComesFirst(Game& game) {
	const Bytes jump = {0xe9, 1, 2, 3, 4, 0x90};
	const auto  fixed = [&](const std::string& text, const char* name = "patch.json") {
		game.Fix(kOnce, kLoad, jump);
		const bool done = game.ApplyBehindFix(text, name);
		return done && game.Has(kOnce, jump);
	};
	for (const char* more: {"", R"("source_base": "0", )"}) {
		CHECK(fixed(File({{kOnce, kLoad, kNew}, {kFirst, kTwice, kNew}}, more)) && game.Has(kFirst, kTwice)); // whole, not by halves
		CHECK(Refused().find("Kyty's own fixes") != std::string::npos && Patch::TakeNotice() == "One");
		CHECK(fixed(File({{kFirst, kTwice, kNew}}, more)) && Applied() && game.Has(kFirst, kNew) && Patch::TakeNotice().empty());
	}
	const auto xml = [](const char* line, const char* first) {
		return std::string(R"(<Patch><TitleID><ID>PPSA00001</ID></TitleID><Metadata Name="One" AppVer="01.000.000" AppElf="eboot.bin"><PatchList>)") + line +
		       R"(</PatchList></Metadata><Metadata Name="Two" AppVer="01.000.000" AppElf="eboot.bin"><PatchList><Line Type="bytes" Address=")" + first + R"(" Value="b80300000090"/></PatchList></Metadata></Patch>)";
	};
	std::ofstream(game.File("patch.xml.enabled")) << "One\nTwo\n";
	for (const char* line: {R"(<Line Type="bytes" Address="0x400500" Value="b803"/>)", R"(<Line Type="bytes" Address="0x400505" Value="90" Expect="71"/>)", // (one byte of the fix's)
	                        R"(<Line Type="mask" Address="48 8b ?? 7a 02 71" Offset="0" Value="b803"/>)"}) {
		CHECK(fixed(xml(line, "0x400100"), "patch.xml") && game.Has(kFirst, kNew) && Patch::TakeNotice() == "One");
		const auto list = Patch::ListCheats();
		CHECK(list.size() == 2 && !list[0].applied && list[0].refused.find("Kyty's own fixes") != std::string::npos && list[1].applied && list[1].refused.empty());
	}
	CHECK(fixed(xml(R"(<Line Type="bytes" Address="0x400500" Value="b803" Expect="1111"/>)", "0x400100"), "patch.xml") && Patch::ListCheats()[0].refused.find("Another version") != std::string::npos);
	game.Unfix();
}

// Several files: each patch by itself, an earlier file's place before a later one's, and each choice in its own file.
void TestSeveralFiles(Game& game) {
	const auto xml = [](const char* name, const char* line) {
		return std::string(R"(<Patch><TitleID><ID>PPSA00001</ID></TitleID><Metadata Name=")") + name + R"(" AppVer="01.000.000" AppElf="eboot.bin"><PatchList>)" + line + "</PatchList></Metadata></Patch>";
	};
	const auto on = [&](const char* file, const char* names) { std::ofstream(game.File(file)) << names; };
	const auto read = [&](const char* file) {
		std::ifstream in(game.File(file));
		return std::string {std::istreambuf_iterator<char>(in), {}};
	};
	const char* once = R"(<Line Type="bytes" Address="0x400500" Value="b80300000090" Expect="488b057a0271"/>)";
	on("kyty.xml.enabled", "Kyty's\n"), on("own.xml.enabled", "Own\n");
	const auto applied = [](size_t i) { return Patch::ListCheats().at(i).applied; };
	const auto why     = [](size_t i) { return Patch::ListCheats().at(i).refused; };
	// beside each other, whatever kind of file
	for (const char* more: {"", R"("source_base": "0", )"}) {
		CHECK(game.ApplyAll({{"kyty.xml", xml("Kyty's", once)}, {"decky.json", File({{kFirst, kTwice, kNew}}, more)}, {"own.xml", xml("Own", R"(<Line Type="bytes" Address="0x400900" Value="01" Expect="8b"/>)")}}));
		CHECK(Patch::ListCheats().size() == 3 && applied(0) && applied(1) && applied(2) && game.Has(kOnce, kNew) && game.Has(kFirst, kNew) && game.Has(kSecond, {1}) && Patch::TakeNotice().empty());
		// the same place, also by one byte: the first file's stays, and the player is told
		CHECK(game.ApplyAll({{"kyty.xml", xml("Kyty's", once)}, {"decky.json", File({{kOnce, kLoad, {1, 2, 3, 4, 5, 6}}, {kFirst, kTwice, kNew}}, more)}}));
		CHECK(applied(0) && !applied(1) && why(1).find("another patch") != std::string::npos && game.Has(kOnce, kNew) && game.Has(kFirst, kTwice) && Patch::TakeNotice() == "One");
	}
	for (const char* line: {R"(<Line Type="bytes" Address="0x400505" Value="00" Expect="71"/>)", R"(<Line Type="mask" Address="48 8b ?? 7a 02 71" Offset="0" Value="b8"/>)"}) {
		CHECK(game.ApplyAll({{"kyty.xml", xml("Kyty's", once)}, {"own.xml", xml("Own", line)}}));
		CHECK(applied(0) && !applied(1) && why(1).find("another patch") != std::string::npos && game.Has(kOnce, kNew) && Patch::TakeNotice() == "Own");
	}
	// one that is off has no place
	on("kyty.xml.enabled", "");
	CHECK(game.ApplyAll({{"kyty.xml", xml("Kyty's", once)}, {"own.xml", xml("Own", R"(<Line Type="bytes" Address="0x400500" Value="01"/>)")}}) && !applied(0) && applied(1) && game.Has(kOnce, {1}));
	// two code caves in one page behind the module
	on("kyty.xml.enabled", "Kyty's\n");
	const Bytes zeros(4), new4 = {1, 2, 3, 4}, more4 = {5, 6, 7, 8};
	CHECK(game.ApplyAll({{"a.json", File({{kOnce, kLoad, kNew}, {kSize + 0x10, zeros, new4}})}, {"b.json", File({{kFirst, kTwice, kNew}, {kSize + 0x20, zeros, more4}})}}));
	CHECK(applied(0) && applied(1) && game.Has(kSize + 0x10, new4) && game.Has(kSize + 0x20, more4) && Libs::LibKernel::Memory::g_caves.size() == 1);
	CHECK(game.ApplyAll({{"a.json", File({{kOnce, kLoad, kNew}, {kSize + 0x10, zeros, new4}})}, {"b.json", File({{kFirst, kTwice, kNew}, {kSize + 0x12, zeros, more4}})}}));
	CHECK(applied(0) && !applied(1) && game.Has(kSize + 0x10, new4) && game.Has(kFirst, kTwice));
	// a switch goes to its own file
	CHECK(game.ApplyAll({{"kyty.xml", xml("Kyty's", once)}, {"own.xml", xml("Own", R"(<Line Type="bytes" Address="0x400900" Value="0102"/>)")}}));
	CHECK(Patch::ToggleCheat(1).ok && read("own.xml.enabled").find("Own\n") == std::string::npos && read("kyty.xml.enabled") == "Kyty's\n");
	CHECK(Patch::ToggleCheat(0).ok && read("kyty.xml.enabled").find("Kyty's\n") == std::string::npos && !Patch::ToggleCheat(2).ok);
	// the player's own file has Kyty's patch too: listed once, that file decides, and Kyty's choice is kept
	on("kyty.xml.enabled", "Kyty's\n"), on("own.xml.enabled", "");
	const std::string two = xml("Kyty's", once), second = R"(<Metadata Name="Two" AppVer="01.000.000" AppElf="eboot.bin"><PatchList><Line Type="bytes" Address="0x400900" Value="0102"/></PatchList></Metadata></Patch>)";
	CHECK(game.ApplyAll({{"kyty.xml", two.substr(0, two.size() - 8) + second}, {"own.xml", xml("Kyty's", once)}}) && game.Untouched());
	CHECK(Patch::ListCheats().size() == 2 && Patch::ListCheats()[0].name == "Two" && !Patch::ListCheats()[1].enabled && !Patch::ListCheats()[0].replaces && Patch::ListCheats()[1].replaces);
	CHECK(Patch::ToggleCheat(0).ok && read("kyty.xml.enabled").find("Kyty's\nTwo\n") != std::string::npos);
	// a file of the player's that is none, or another game's: the title runs with the others, and the player is told
	on("kyty.xml.enabled", "Kyty's\n");
	for (const std::string& bad: {std::string("<Patch><Meta"), std::string(), std::string(R"(<Patch><TitleID><ID>PPSA00002</ID></TitleID>)") + two.substr(two.find("<Metadata"))}) {
		CHECK(game.ApplyAll({{"kyty.xml", two}, {"own.xml", bad}}) && game.Has(kOnce, kNew));
		CHECK(Patch::ListCheats().size() == 1 && applied(0) && Patch::TakeUnread() == "own.xml" && Patch::TakeUnread().empty() && Patch::TakeNotice().empty());
	}
	// a choice that the Decky plugin has made in the meantime stays
	on("own.xml.enabled", "");
	CHECK(game.ApplyAll({{"own.xml", two.substr(0, two.size() - 8) + second}}));
	on("own.xml.enabled", "Kyty's\n");
	CHECK(Patch::ToggleCheat(1).ok && read("own.xml.enabled").find("Kyty's\nTwo\n") != std::string::npos);
	// one byte of an instruction that a later file has changed is not changed in play
	on("own.xml.enabled", "Own\n");
	const Bytes jump(kLoad.begin(), kLoad.begin() + 1), other = {0x90};
	auto        off = File({{kOnce, jump, other}}, R"("source_base": "0", )");
	off.insert(off.find("\"memory\""), "\"enabled\": false, ");
	CHECK(game.ApplyAll({{"a.json", off}, {"own.xml", xml("Own", R"(<Line Type="bytes" Address="0x400900" Value="0102"/>)")}}) && Patch::ListCheats()[0].live);
	CHECK(game.ApplyAll({{"a.json", off}, {"own.xml", xml("Own", R"(<Line Type="bytes" Address="0x400501" Value="0102"/>)")}}) && applied(1) && !Patch::ListCheats()[0].live);
	// nor the other way round, nor one beside a byte that was changed in play
	std::ofstream(game.File("a.xml.enabled")) << "A\n";
	CHECK(game.ApplyAll({{"a.xml", xml("A", R"(<Line Type="bytes" Address="0x400501" Value="0102"/>)")}, {"b.json", off}}) && applied(0) && !Patch::ListCheats()[1].live);
	auto beside = File({{kOnce + 1, Bytes(kLoad.begin() + 1, kLoad.begin() + 2), other}}, R"("source_base": "0", )");
	beside.insert(beside.find("\"memory\""), "\"enabled\": false, ");
	CHECK(game.ApplyAll({{"a.json", off}, {"b.json", beside}}) && Patch::ListCheats()[0].live && Patch::ListCheats()[1].live);
	CHECK(Patch::ToggleCheat(0).ok && game.Has(kOnce, other) && Patch::ListCheats()[0].live && !Patch::ListCheats()[1].live);
	CHECK(Patch::ToggleCheat(1).ok && !applied(1) && game.Has(kOnce + 1, {kLoad[1]}));
	// one of Kyty's fixes and two files: what needs its place is left out in both, the rest stays
	const Bytes fix = {0xe9, 1, 2, 3, 4, 0x90};
	on("kyty.xml.enabled", "Kyty's\n"), on("own.xml.enabled", "Own\n");
	game.Fix(kOnce, kLoad, fix);
	CHECK(game.ApplyAll({{"kyty.xml", xml("Kyty's", once)}, {"b.json", File({{kFirst, kTwice, kNew}}, R"("source_base": "0", )")}, {"own.xml", xml("Own", R"(<Line Type="bytes" Address="0x400505" Value="00" Expect="71"/>)")}}, true));
	CHECK(!applied(0) && applied(1) && !applied(2) && why(0).find("Kyty's own fixes") != std::string::npos && why(2).find("Kyty's own fixes") != std::string::npos);
	CHECK(game.Has(kOnce, fix) && game.Has(kFirst, kNew) && Patch::TakeNotice() == "Kyty's, Own");
	game.Unfix();
	Patch::Clear();
	CHECK(Libs::LibKernel::Memory::g_caves.empty());
}

} // namespace

int main() {
	{
		Game game;
		TestTheAddressDecides(game);
		TestAnotherBase(game);
		TestZeros(game);
		TestOtherCode(game);
		TestExactPlace(game);
		TestOtherRegions(game);
		TestLeftOutStaysChosen(game);
		TestExpectAndSwitch(game);
		TestAFixComesFirst(game);
		TestSeveralFiles(game);
	}
	{
		Game game(kText - 0x3000);
		TestTheRoomBehindTheCode(game);
	}
	std::printf(g_failures == 0 ? "game_patch_tests: ok\n" : "game_patch_tests: %d failed\n", g_failures);
	return g_failures == 0 ? 0 : 1;
}
