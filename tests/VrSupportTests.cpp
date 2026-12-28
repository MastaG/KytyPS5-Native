// Which title supports VR, read from made-up executables (loader/vrSupport.h), and which start may have a headset.
#include "common/appOverlay.h"
#include "common/emulatorConfig.h"
#include "loader/elf.h"
#include "loader/vrSupport.h"

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <unistd.h>
#include <vector>

using namespace Loader;

namespace {

constexpr uint64_t VADDR = 0x4000; // of the segment with the names

struct Made {
	std::vector<std::string> modules;
	bool                     self  = false; // in the container a console's files have
	bool                     apart = false; // the names in the part that is not loaded (older executables)
	uint64_t                 cut   = 0;     // so much is missing of the names' size
};

std::string Bytes(const void* data, size_t size) {
	return {static_cast<const char*>(data), size};
}

std::string Executable(const Made& m) {
	std::string            names(1, '\0');
	std::vector<Elf64_Dyn> dyn;
	const auto             tag = m.apart ? DT_OS_NEEDED_MODULE : DT_OS_NEEDED_MODULE_1;
	for (const auto& module: m.modules) {
		dyn.push_back({tag, {(uint64_t {1} << 48u) | names.size()}});
		names += module + '\0';
	}
	dyn.push_back({m.apart ? DT_OS_STRTAB : DT_STRTAB, {m.apart ? 0 : VADDR}});
	dyn.push_back({m.apart ? DT_OS_STRSZ : DT_STRSZ, {names.size() - m.cut}});
	dyn.push_back({DT_NULL, {0}});

	Elf64_Ehdr ehdr {};
	const unsigned char ident[] = {0x7f, 'E', 'L', 'F', ELFCLASS64, ELFDATA2LSB, EV_CURRENT, ELFOSABI_FREEBSD, 2};
	std::memcpy(ehdr.e_ident, ident, sizeof(ident));
	ehdr.e_type      = ET_DYNEXEC;
	ehdr.e_machine   = EM_X86_64;
	ehdr.e_version   = EV_CURRENT;
	ehdr.e_phoff     = sizeof(Elf64_Ehdr);
	ehdr.e_phentsize = sizeof(Elf64_Phdr);
	ehdr.e_phnum     = 2;

	const uint64_t names_at = sizeof(ehdr) + 2 * sizeof(Elf64_Phdr);
	const uint64_t dyn_at   = names_at + names.size();
	const uint64_t dyn_size = dyn.size() * sizeof(Elf64_Dyn);
	Elf64_Phdr     phdr[2] {};
	phdr[0].p_type   = m.apart ? PT_OS_DYNLIBDATA : PT_LOAD;
	phdr[0].p_offset = names_at;
	phdr[0].p_vaddr  = m.apart ? 0 : VADDR;
	phdr[0].p_filesz = phdr[0].p_memsz = names.size();
	phdr[1].p_type                     = PT_DYNAMIC;
	phdr[1].p_offset                   = dyn_at;
	phdr[1].p_filesz = phdr[1].p_memsz = dyn_size;

	const auto head = Bytes(&ehdr, sizeof(ehdr)) + Bytes(phdr, sizeof(phdr));
	const auto body = names + Bytes(dyn.data(), dyn_size);
	if (!m.self) {
		return head + body;
	}
	SelfHeader          self {};
	const unsigned char magic[] = {0x4f, 0x15, 0x3d, 0x1d, 0, 1, 1, 0x12, 1, 1, 0, 0};
	std::memcpy(self.ident, magic, sizeof(magic));
	self.unknown      = 0x22;
	self.segments_num = 2;
	SelfSegment    segments[2] {};
	const uint64_t start = sizeof(self) + sizeof(segments) + head.size() + 64; // (not where the ELF's own offsets say)
	for (uint64_t i = 0; i < 2; i++) {
		segments[i].type            = 0x800u | (i << 20u);
		segments[i].offset          = start + (i == 0 ? 0 : names.size());
		segments[i].compressed_size = segments[i].decompressed_size = phdr[i].p_filesz;
	}
	return Bytes(&self, sizeof(self)) + Bytes(segments, sizeof(segments)) + head + std::string(64, '\xff') + body;
}

class VrSupport: public ::testing::Test {
protected:
	void SetUp() override {
		m_dir = std::filesystem::temp_directory_path() / ("kyty-vrsupport-" + std::to_string(::getpid()));
		std::filesystem::remove_all(m_dir);
		std::filesystem::create_directories(m_dir / "game" / "sce_sys");
	}
	void TearDown() override { std::filesystem::remove_all(m_dir); }

	std::filesystem::path Write(const std::string& bytes, const char* name = "game/eboot.bin") {
		const auto path = m_dir / name;
		std::filesystem::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary) << bytes;
		return path;
	}
	std::filesystem::path m_dir;
};

} // namespace

TEST_F(VrSupport, TheExecutableNamesTheHeadsetsLibrary) {
	for (const bool self: {false, true}) {
		for (const bool apart: {false, true}) {
			const auto says = [&](std::vector<std::string> modules) { return SupportsVr(Write(Executable({std::move(modules), self, apart}))); };
			EXPECT_EQ(says({"libkernel", "libSceHmd2", "libScePad"}), true) << self << apart;
			EXPECT_EQ(says({"libSceHmd2"}), true) << self << apart; // (the names end with it)
			EXPECT_EQ(says({"libkernel", "libScePad"}), false) << self << apart;
			EXPECT_EQ(says({"libSceHmd2Extra", "libSceHmd", "xlibSceHmd2", "libSceVrTracker2"}), false) << self << apart;
			EXPECT_EQ(says({}), false) << self << apart;
		}
	}
}

TEST_F(VrSupport, WhatCannotBeReadIsNoAnswer) {
	EXPECT_EQ(SupportsVr(m_dir / "none"), std::nullopt);
	EXPECT_EQ(SupportsVr(Write("")), std::nullopt);
	EXPECT_EQ(SupportsVr(Write("EBOOT")), std::nullopt);
	EXPECT_EQ(SupportsVr(Write(std::string(4096, '\0'))), std::nullopt);
	EXPECT_EQ(SupportsVr(Write(Executable({{"libSceHmd2"}, false, false, 12}))), std::nullopt); // no names at all
	EXPECT_EQ(SupportsVr(Write(Executable({{"libSceHmd2"}, false, false, 4}))), false);         // cut off within it
}

TEST_F(VrSupport, WhichStartMayHaveAHeadset) {
	const auto vr   = Write(Executable({{"libSceHmd2"}}), "vr.bin");
	const auto flat = Write(Executable({{"libkernel"}}), "flat.bin");
	const auto may  = [](bool on, bool automatic, const std::filesystem::path& executable) {
		Config::ConfigOptions options;
		options.vr_enabled      = on;
		options.vr_if_supported = automatic;
		return VrForStart(options, executable);
	};
	EXPECT_FALSE(may(false, false, vr)); // KytyLink off, or the title's setting
	EXPECT_FALSE(may(false, false, flat));
	EXPECT_TRUE(may(false, true, vr));
	EXPECT_FALSE(may(false, true, flat));
	EXPECT_FALSE(may(false, true, m_dir / "none"));
	EXPECT_TRUE(may(true, false, vr)); // Automatic, chosen
	EXPECT_TRUE(may(true, false, flat));
	EXPECT_TRUE(may(true, true, flat));
}

// The executable the title will get: the app overlay's before the game's own.
TEST_F(VrSupport, TheOverlaysExecutableCounts) {
	Write(R"({"titleId": "PPSA00001"})", "game/sce_sys/param.json");
	Write(Executable({{"libkernel"}}));
	const auto game = m_dir / "game";
	EXPECT_EQ(SupportsVr(Common::AppFile(game, "eboot.bin")), false);
	Write(Executable({{"libSceHmd2"}}), "PPSA00001.overlay/eboot.bin");
	EXPECT_EQ(SupportsVr(Common::AppFile(game, "eboot.bin")), true);
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
