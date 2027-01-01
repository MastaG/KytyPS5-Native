// The code that a patch of Kyty's own brings (beta/patches/own): written by the loader (loader/gamePatch.cpp) into a made-up executable that has the title's
// bytes at the places the patch replaces and stand-ins at the places it goes to, and run on this processor.

#include "loader/gamePatch.h"

#include "common/file.h"

#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

// What gamePatch.cpp asks of the rest of the loader.
namespace Loader {
Program::Program()  = default;
Program::~Program() = default;
ThreadLocalStorage::~ThreadLocalStorage() = default;
std::string g_title = "PPSA38500", g_version;
bool        SystemContentParamSfoGetString(const char* name, std::string* value) {
	*value = std::strcmp(name, "TITLE_ID") == 0 ? g_title : g_version;
	return true;
}
} // namespace Loader
namespace Libs::LibKernel::Memory {
uint64_t AllocateRuntimeMemory(uint64_t, uint64_t, Common::VirtualMemory::Mode, const char*, bool) { return 0; } // (these patches need no memory of their own)
bool     FreeGuestMemory(uint64_t, uint64_t) { return false; }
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
constexpr uint64_t kConsoleBase = 0x400000, kPage = 0x1000;

// The registers at one of the title's places, and what they are where the title goes on.
struct Registers {
	uint64_t site;
	uint64_t rax, rcx, rdx, rbx, r12, r14, rbp;
	uint64_t above; // 1: the last compare said "above"
	uint64_t went;  // the stand-in that was reached
	uint64_t rsp, rsp_there;
};
static_assert(offsetof(Registers, above) == 64 && offsetof(Registers, rsp_there) == 88);

} // namespace

// Goes to regs->site as the title's code would come to it; a stand-in comes back to run_back with its number pushed. r15 is not used by the patches.
extern "C" void run_title_code(Registers* regs);
extern "C" void run_back();
extern "C" void ask_settings();
extern "C" {
uint8_t  g_settings[0x400];
uint64_t g_settings_object = 0, g_settings_calls = 0, g_settings_stack = 0;
}
asm(R"(
.text
.globl run_title_code
run_title_code:
	pushq %rbx
	pushq %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	subq $8, %rsp
	movq %rdi, %r15
	movq %rsp, 80(%r15)
	movq 8(%r15), %rax
	movq 16(%r15), %rcx
	movq 24(%r15), %rdx
	movq 32(%r15), %rbx
	movq 40(%r15), %r12
	movq 48(%r15), %r14
	movq 56(%r15), %rbp
	cmpq $0, 64(%r15)
	jmp *(%r15)
.globl run_back
run_back:
	popq 72(%r15)
	movq %rsp, 88(%r15)
	movq %rax, 8(%r15)
	movq %rcx, 16(%r15)
	movq %rdx, 24(%r15)
	movq %rbx, 32(%r15)
	movq %r12, 40(%r15)
	movq %r14, 48(%r15)
	movq %rbp, 56(%r15)
	movq 80(%r15), %rsp
	addq $8, %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	popq %rbx
	ret
# The title's function that gives its settings: every register it may change is changed.
.globl ask_settings
ask_settings:
	movq %rdi, g_settings_object(%rip)
	movq %rsp, g_settings_stack(%rip)
	incq g_settings_calls(%rip)
	movq $-1, %rcx
	movq $-1, %rdx
	movq $-1, %rsi
	movq $-1, %rdi
	movq $-1, %r8
	movq $-1, %r9
	movq $-1, %r10
	movq $-1, %r11
	leaq g_settings(%rip), %rax
	ret
)");

namespace {

enum Went : uint64_t { Name = 1, Speed, Mark, Hold, Show };

struct Line {
	uint64_t rva = 0;
	Bytes    from, to;
};
Bytes Unhex(const std::string& text) {
	Bytes out;
	for (size_t i = 0; i + 1 < text.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
	return out;
}
std::string ReadFile(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(in), {}};
}
// The lines of the patch for one version, all of which have to say what they replace.
std::vector<Line> LinesOf(const std::string& xml, const std::string& version) {
	std::vector<Line> lines;
	const auto        at = xml.find("AppVer=\"" + version + "\"");
	CHECK(at != std::string::npos);
	const auto       block = xml.substr(at, xml.find("</Metadata>", at) - at);
	const std::regex line(R"re(<Line\s+Type="bytes"\s+Address="0x([0-9a-f]+)"\s+Expect="([0-9a-f]+)"\s+Value="([0-9a-f]+)")re");
	size_t           all = 0;
	for (size_t p = block.find("<Line"); p != std::string::npos; p = block.find("<Line", p + 1)) all++;
	for (std::sregex_iterator i(block.begin(), block.end(), line), end; i != end; ++i) {
		lines.push_back({std::stoull((*i)[1], nullptr, 16) - kConsoleBase, Unhex((*i)[2]), Unhex((*i)[3])});
	}
	CHECK(lines.size() == all && all != 0);
	return lines;
}

// The places of the title's code, as offsets from the start of the executable.
struct Version {
	const char* name;
	uint64_t    fresh, waited, speed;                       // where the patch jumps from
	uint64_t    to_name, to_speed, to_mark, to_hold, to_show; // and to
	uint64_t    districts, settings, last;                  // the data it reads, and its own word
	uint64_t    end, size;
	const char* was[3]; // the title's bytes where the patch jumps from
};
constexpr Version kVersions[] = {
    {"01.003.001", 0x5a1e825, 0x5a1e70c, 0x5a1e927, 0x5a1e831, 0x5a1e8b1, 0x5a1e715, 0x5a1e936, 0x5a1e996, 0xc2bccb8, 0xe68bc40, 0xf52bfc0, 0xf52a920, 0xf52c000,
     {"4408f380fb010f8580000000", "4408f30f851c010000", "770d8b008b1587e38906"}},
    {"01.002.001", 0x5b277fe, 0x5b276e5, 0x5b27900, 0x5b2780a, 0x5b2788a, 0x5b276ee, 0x5b2790f, 0x5b2796f, 0xc359118, 0xe76f510, 0xf60ffc0, 0xf60e048, 0xf610000,
     {"4408f380fb010f8580000000", "4408f30f851c010000", "770d8b008b150e188306"}},
};

class Game {
public:
	Game(const Version& version, const std::string& xml)
	    : v_(version), xml_(xml), lines_(LinesOf(xml, version.name)), dir_(std::filesystem::temp_directory_path() / ("kyty-own-patch-" + std::to_string(getpid()))) {
		std::filesystem::create_directories(dir_);
		image_ = static_cast<uint8_t*>(::mmap(nullptr, v_.size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
		CHECK(image_ != MAP_FAILED);
		Loader::Elf64_Ehdr e {};
		std::memcpy(e.e_ident, "\x7f"
		                       "ELF\x02\x01\x01\x09",
		            8);
		e.e_type = Loader::ET_DYNEXEC, e.e_machine = Loader::EM_X86_64, e.e_version = 1, e.e_phoff = sizeof(e);
		e.e_phentsize = sizeof(Loader::Elf64_Phdr), e.e_phnum = 1;
		const Loader::Elf64_Phdr segment = {Loader::PT_LOAD, 5, 0, 0, 0, 0, v_.size, 0x4000};
		std::string              file(reinterpret_cast<const char*>(&e), sizeof(e));
		file.append(reinterpret_cast<const char*>(&segment), sizeof(segment));
		std::ofstream(dir_ / "eboot.bin", std::ios::binary) << file;
		program_.file_name = dir_ / "eboot.bin";
		program_.elf       = std::make_unique<Loader::Elf64>();
		program_.elf->Open(program_.file_name);
		program_.base_vaddr  = reinterpret_cast<uint64_t>(image_);
		program_.mapped_size = v_.size;
		std::ofstream(dir_ / "patch.xml") << xml_;
		std::ofstream(dir_ / "patch.xml.enabled") << "District logo on every entry\n";
		vtable_[10] = reinterpret_cast<uint64_t>(&ask_settings);
		object_[0]  = reinterpret_cast<uint64_t>(vtable_);
		holder_[1]  = reinterpret_cast<uint64_t>(object_);
	}
	~Game() {
		Patch::Clear();
		::munmap(image_, v_.size);
		std::filesystem::remove_all(dir_);
	}
	// The title as it is loaded: its bytes, and stand-ins where the patch goes to.
	void Load() {
		for (const auto& line: lines_) std::copy(line.from.begin(), line.from.end(), image_ + line.rva);
		const uint64_t places[] = {v_.to_name, v_.to_speed, v_.to_mark, v_.to_hold, v_.to_show};
		if (back_ == 0) { // (a jump to run_back that is in reach of the image: in its first page)
			const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
			const auto    to      = reinterpret_cast<uint64_t>(&run_back);
			std::memcpy(image_ + 0x100, jump, sizeof(jump));
			std::memcpy(image_ + 0x106, &to, sizeof(to));
			back_ = 0x100;
		}
		for (uint64_t i = 0; i < std::size(places); i++) {
			uint8_t       code[7] = {0x6a, static_cast<uint8_t>(i + 1), 0xe9};
			const int32_t way     = static_cast<int32_t>(static_cast<int64_t>(back_) - static_cast<int64_t>(places[i] + sizeof(code)));
			std::memcpy(code + 3, &way, sizeof(way));
			std::memcpy(image_ + places[i], code, sizeof(code));
		}
		const uint32_t districts = kDistricts;
		const auto     holder    = reinterpret_cast<uint64_t>(holder_);
		std::memcpy(image_ + v_.districts, &districts, sizeof(districts));
		std::memcpy(image_ + v_.settings, &holder, sizeof(holder));
	}
	bool Apply() {
		Patch::Clear();
		return Patch::Apply({dir_ / "patch.xml"}, &program_, {&program_});
	}
	[[nodiscard]] bool Is(bool patched) const {
		return std::all_of(lines_.begin(), lines_.end(), [&](const Line& l) { return std::memcmp(image_ + l.rva, (patched ? l.to : l.from).data(), l.to.size()) == 0; });
	}
	Registers Run(uint64_t site, bool district, bool discovered, uint32_t hash, uint64_t rax, bool above) {
		location_[0]    = hash;
		auto*      rbp  = frame_ + sizeof(frame_) / 2;
		const auto slot = reinterpret_cast<uint64_t>(location_), tracker = kTracker;
		std::memcpy(rbp - 0x578, &slot, sizeof(slot));
		std::memcpy(rbp - 0x588, &tracker, sizeof(tracker));
		Registers r {};
		r.site = reinterpret_cast<uint64_t>(image_) + site;
		r.rax = rax, r.rcx = kTracker, r.rdx = kDistricts, r.r12 = 0x1212, r.rbp = reinterpret_cast<uint64_t>(rbp), r.above = above ? 1 : 0;
		// (the title sets both to 1 for what is not a district; the upper bits are what other code left there)
		r.rbx = 0xabcdef00 | (district ? 0 : 1), r.r14 = 0x12345600 | (!district || discovered ? 1 : 0);
		const auto r14 = r.r14;
		run_title_code(&r);
		CHECK(r.rsp == r.rsp_there && r.r12 == 0x1212 && r.r14 == r14 && r.rbp == reinterpret_cast<uint64_t>(rbp));
		CHECK(r.went == Speed || r.rcx == kTracker || r.went == Mark);
		CHECK(r.went != Mark || (static_cast<uint32_t>(r.rax) == hash && static_cast<uint32_t>(r.rdx) == kDistricts && r.rcx == kTracker));
		return r;
	}
	// The player is in another location: what the title does then.
	Went Enter(uint32_t hash, bool discovered, bool fast = false, bool district = true) {
		auto r = Run(v_.fresh, district, discovered, hash, 0xffffffff, false);
		if (r.went == Speed) r = Run(v_.speed, district, discovered, hash, reinterpret_cast<uint64_t>(location_), fast);
		return static_cast<Went>(r.went);
	}
	// The same after a logo that waited for a lower speed.
	Went EnterWaited(uint32_t hash, bool discovered, bool district = true) { return static_cast<Went>(Run(v_.waited, district, discovered, hash, hash, false).went); }

	uint8_t*                 image() { return image_; }
	const std::vector<Line>& lines() const { return lines_; }
	const Version&           version() const { return v_; }

private:
	static constexpr uint64_t kTracker   = 0x7777000011112222;
	static constexpr uint32_t kDistricts = 128;
	const Version&            v_;
	std::string               xml_;
	std::vector<Line>         lines_;
	std::filesystem::path     dir_;
	uint8_t*                  image_ = nullptr;
	uint64_t                  back_  = 0;
	alignas(16) uint8_t frame_[0x1000] {};
	uint32_t        location_[8] {};
	uint64_t        vtable_[16] {}, object_[2] {}, holder_[2] {};
	Loader::Program program_;
};

constexpr uint32_t kA = 0x8451f94f, kB = 0x10203040, kC = 0xfffffff0;

void TestLogoOnEveryEntry(Game& game) {
	game.Load();
	CHECK(game.Is(false) && game.Apply() && game.Is(true));
	const auto list = Patch::ListCheats();
	CHECK(std::any_of(list.begin(), list.end(), [](const auto& c) { return c.applied && c.refused.empty() && !c.live && !c.note.empty(); }));
	g_settings[0x345] = 1;

	CHECK(game.Enter(kA, true) == Show);              // the first district since the start
	CHECK(game.Enter(0, true, false, false) == Name); // no district
	CHECK(game.Enter(kA, true) == Name);              // back in the same one
	CHECK(game.Enter(kB, true) == Show);
	CHECK(game.Enter(kA, true) == Show);
	CHECK(game.Enter(kC, false) == Mark); // undiscovered: as before
	CHECK(game.Enter(kC, true) == Name);  // discovered by that, and still the same
	CHECK(game.Enter(kB, true, true) == Name); // too fast: the name, and it counts as the last one
	CHECK(game.Enter(kB, true) == Name);
	CHECK(game.Enter(kA, false, true) == Hold); // undiscovered and too fast: the logo waits, as before
	CHECK(game.Enter(kA, false) == Mark);
	CHECK(game.Enter(kA, true, true) == Name);

	// After a wait for a lower speed: the speed check is over.
	CHECK(game.EnterWaited(kA, true) == Name);
	CHECK(game.EnterWaited(kA, false) == Mark);
	CHECK(game.EnterWaited(kB, true) == Show);
	CHECK(game.EnterWaited(0, true, false) == Name);
	CHECK(game.EnterWaited(kB, true) == Name);
	CHECK(game.EnterWaited(kC, false) == Mark);
	CHECK(game.Enter(kC, true) == Name); // (both places have one last district)

	// Without the setting for logos: the name, as the title shows it for a discovered district. The title asks the setting itself after a mark.
	g_settings[0x345] = 0;
	CHECK(game.Enter(kA, true) == Name && game.EnterWaited(kB, true) == Name);
	CHECK(game.Enter(kC, false) == Mark);
	g_settings[0x345] = 1;
	const auto calls  = g_settings_calls;
	CHECK(game.Enter(kA, true) == Show && g_settings_calls == calls + 1 && g_settings_stack % 16 == 8 && g_settings_object != 0);
}

// One byte that is another one, at any place: nothing is written, and the player reads why.
void TestOtherBytes(Game& game) {
	for (const auto& line: game.lines()) {
		for (const size_t at: {size_t {0}, line.from.size() / 2, line.from.size() - 1}) {
			game.Load();
			game.image()[line.rva + at] ^= 0x40;
			std::vector<Bytes> before;
			for (const auto& l: game.lines()) before.emplace_back(game.image() + l.rva, game.image() + l.rva + l.from.size());
			CHECK(game.Apply());
			for (size_t i = 0; i < before.size(); i++) CHECK(std::equal(before[i].begin(), before[i].end(), game.image() + game.lines()[i].rva));
			const auto list = Patch::ListCheats();
			CHECK(!list.empty() && std::all_of(list.begin(), list.end(), [](const auto& c) { return !c.applied && (!c.enabled || !c.refused.empty()); }));
		}
	}
	game.Load();
	Loader::g_version = "01.000.000";
	CHECK(game.Apply() && game.Is(false));
	Loader::g_version = game.version().name;
	Loader::g_title   = "PPSA00001";
	CHECK(game.Apply() && game.Is(false) && Patch::ListCheats().empty() && Patch::TakeUnread() == "patch.xml"); // (another title's: the start goes on without it)
	Loader::g_title = "PPSA38500";
}

// Where the code and its word lie: in the rest of the last code page, and behind the program's end in the rest of its last page.
void TestPlaces(const Game& game) {
	const auto& l = game.lines();
	const auto& v = game.version();
	CHECK(l.size() == 5 && l[1].rva == v.last && l[1].to == Bytes(4) && v.last >= v.end && v.last + 4 <= v.size && v.size - v.end < 0x4000);
	CHECK(l[0].rva / kPage == (l[0].rva + l[0].to.size() - 1) / kPage && l[0].from == Bytes(l[0].to.size()));
	CHECK(l[2].rva == v.fresh && l[3].rva == v.waited && l[4].rva == v.speed);
	for (size_t i = 0; i < std::size(v.was); i++) CHECK(l[2 + i].from == Unhex(v.was[i]));
}

} // namespace

int main() {
	const auto xml = ReadFile(KYTY_OWN_PATCHES_DIR "/PPSA38500.xml");
	for (const auto& version: kVersions) {
		Loader::g_version = version.name;
		Game game(version, xml);
		TestPlaces(game);
		TestLogoOnEveryEntry(game);
		TestOtherBytes(game);
	}
	std::printf(g_failures == 0 ? "own_patch_code_tests: ok\n" : "own_patch_code_tests: %d failed\n", g_failures);
	return g_failures == 0 ? 0 : 1;
}
