#include "graphics/presentation/menuLanguage.h"

#include <gtest/gtest.h>

#include <fstream>
#include <unistd.h>

namespace ML = Libs::Graphics::MenuLanguage;

namespace {
std::filesystem::path TempRoot() {
	auto p = std::filesystem::temp_directory_path() / ("kyty-menulang-" + std::to_string(::getpid()));
	std::filesystem::remove_all(p);
	std::filesystem::create_directories(p / "menu");
	return p;
}
} // namespace

TEST(MenuLanguage, FileIsBesideTheMenuFolder) {
	EXPECT_EQ(ML::FileFor("/c/KytyPS5-Native/menu/PPSA00001"), std::filesystem::path("/c/KytyPS5-Native/language/PPSA00001"));
	EXPECT_TRUE(ML::FileFor(nullptr).empty());
	EXPECT_TRUE(ML::FileFor("").empty());
	EXPECT_TRUE(ML::FileFor("/c/KytyPS5-Native/other/PPSA00001").empty());
}

TEST(MenuLanguage, WritesReadsAndRemoves) {
	const auto root = TempRoot();
	const auto file = ML::FileFor((root / "menu" / "PPSA00001").c_str());
	EXPECT_EQ(ML::Read(file), -1);
	ASSERT_TRUE(ML::Write(file, 30));
	EXPECT_EQ(ML::Read(file), 30);
	std::ifstream in(file);
	std::string   line;
	std::getline(in, line);
	EXPECT_EQ(line, "uk-UA");
	ASSERT_TRUE(ML::Write(file, 0));
	EXPECT_EQ(ML::Read(file), 0);
	EXPECT_FALSE(ML::Write(file, 31));
	EXPECT_EQ(ML::Read(file), 0);
	ASSERT_TRUE(ML::Write(file, -1));
	EXPECT_FALSE(std::filesystem::exists(file));
	EXPECT_TRUE(ML::Write(file, -1)); // (no file: nothing to remove)
	std::filesystem::remove_all(root);
}

TEST(MenuLanguage, AWordThatIsNoLanguageIsNotAChoice) {
	const auto root = TempRoot();
	const auto file = ML::FileFor((root / "menu" / "PPSA00001").c_str());
	std::filesystem::create_directories(file.parent_path());
	std::ofstream(file) << "klingon\n";
	EXPECT_EQ(ML::Read(file), -1);
	std::ofstream(file) << "de-DE  \n";
	EXPECT_EQ(ML::Read(file), 4);
	std::filesystem::remove_all(root);
}

TEST(MenuLanguage, OrderMatchesTheConsoleNumbers) {
	EXPECT_EQ(ML::kLanguages[0].code, "ja-JP");
	EXPECT_EQ(ML::kLanguages[1].code, "en-US");
	EXPECT_EQ(ML::kLanguages[18].code, "en-GB");
	EXPECT_EQ(ML::kLanguages[30].code, "uk-UA");
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
