#include "graphics/presentation/menuUserName.h"

#include <gtest/gtest.h>

#include <fstream>
#include <unistd.h>

namespace MU = Libs::Graphics::MenuUserName;

namespace {
std::filesystem::path TempRoot() {
	auto p = std::filesystem::temp_directory_path() / ("kyty-menuuser-" + std::to_string(::getpid()));
	std::filesystem::remove_all(p);
	std::filesystem::create_directories(p / "menu");
	return p;
}
} // namespace

TEST(MenuUserName, FolderIsAboveTheMenuFolder) {
	EXPECT_EQ(MU::FolderFor("/c/KytyPS5-Native/menu/PPSA00001"), std::filesystem::path("/c/KytyPS5-Native"));
	EXPECT_TRUE(MU::FolderFor(nullptr).empty());
	EXPECT_TRUE(MU::FolderFor("/c/KytyPS5-Native/other/PPSA00001").empty());
}

TEST(MenuUserName, NothingThereIsKyty) {
	const auto root = TempRoot();
	const auto s    = MU::Read(root);
	EXPECT_EQ(s.mode, MU::Mode::Kyty);
	EXPECT_TRUE(s.custom.empty());
	EXPECT_FALSE(MU::Set(root, MU::Mode::Custom)); // no name typed yet
	EXPECT_EQ(MU::Read(root).mode, MU::Mode::Kyty);
	std::filesystem::remove_all(root);
}

TEST(MenuUserName, SwitchesAndKeepsTheTypedName) {
	const auto root = TempRoot();
	std::ofstream(root / "user-name") << "  Vad\x01 \nsecond line\n";
	auto s = MU::Read(root);
	EXPECT_EQ(s.mode, MU::Mode::Custom);
	EXPECT_EQ(s.custom, "Vad");

	ASSERT_TRUE(MU::Set(root, MU::Mode::Steam));
	s = MU::Read(root);
	EXPECT_EQ(s.mode, MU::Mode::Steam);
	EXPECT_EQ(s.custom, "Vad"); // set aside
	EXPECT_FALSE(std::filesystem::exists(root / "user-name"));
	EXPECT_TRUE(std::filesystem::exists(root / "user-name-steam"));

	ASSERT_TRUE(MU::Set(root, MU::Mode::Kyty));
	s = MU::Read(root);
	EXPECT_EQ(s.mode, MU::Mode::Kyty);
	EXPECT_EQ(s.custom, "Vad");
	EXPECT_FALSE(std::filesystem::exists(root / "user-name-steam"));

	ASSERT_TRUE(MU::Set(root, MU::Mode::Custom));
	s = MU::Read(root);
	EXPECT_EQ(s.mode, MU::Mode::Custom);
	EXPECT_EQ(s.custom, "Vad");
	EXPECT_FALSE(std::filesystem::exists(root / "user-name.off"));
	std::filesystem::remove_all(root);
}

TEST(MenuUserName, TheTypedNameWinsOverTheSteamFile) {
	const auto root = TempRoot();
	std::ofstream(root / "user-name") << "Vad\n";
	std::ofstream(root / "user-name-steam");
	EXPECT_EQ(MU::Read(root).mode, MU::Mode::Custom);
	ASSERT_TRUE(MU::Set(root, MU::Mode::Kyty));
	EXPECT_EQ(MU::Read(root).mode, MU::Mode::Kyty);
	std::filesystem::remove_all(root);
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
