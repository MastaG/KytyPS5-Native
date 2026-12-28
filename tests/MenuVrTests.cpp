#include "graphics/presentation/menuVr.h"

#include <gtest/gtest.h>

#include <fstream>
#include <tuple>
#include <unistd.h>

namespace MV = Libs::Graphics::MenuVr;

namespace {
std::filesystem::path TempRoot() {
	auto p = std::filesystem::temp_directory_path() / ("kyty-menuvr-" + std::to_string(::getpid()));
	std::filesystem::remove_all(p);
	std::filesystem::create_directories(p / "menu");
	return p;
}
} // namespace

TEST(MenuVr, FileIsBesideTheMenuFolder) {
	EXPECT_EQ(MV::FileFor("/c/KytyPS5-Native/menu/PPSA00001"), std::filesystem::path("/c/KytyPS5-Native/vr/PPSA00001"));
	EXPECT_TRUE(MV::FileFor(nullptr).empty());
	EXPECT_TRUE(MV::FileFor("").empty());
	EXPECT_TRUE(MV::FileFor("/c/KytyPS5-Native/menu/").empty());
	EXPECT_TRUE(MV::FileFor("/c/KytyPS5-Native/other/PPSA00001").empty());
}

TEST(MenuVr, OffStaysAChoice) {
	const auto root = TempRoot();
	const auto file = MV::FileFor((root / "menu" / "PPSA00001").c_str());
	const auto line = [&file] {
		std::ifstream in(file);
		std::string   l;
		std::getline(in, l);
		return l;
	};
	EXPECT_EQ(MV::Read(file), MV::Choice::None);
	ASSERT_TRUE(MV::Write(file, true));
	EXPECT_EQ(MV::Read(file), MV::Choice::Automatic);
	EXPECT_EQ(line(), "automatic");
	ASSERT_TRUE(MV::Write(file, false));
	EXPECT_EQ(MV::Read(file), MV::Choice::Off);
	EXPECT_EQ(line(), "off");
	EXPECT_FALSE(std::filesystem::exists(file.string() + ".tmp"));
	std::filesystem::remove_all(root);
}

TEST(MenuVr, WithoutAChoiceATitleThatSupportsVrIsOnAutomatic) {
	for (const bool supports: {false, true}) {
		EXPECT_EQ(MV::IsAutomatic(MV::Choice::None, supports), supports);
		EXPECT_TRUE(MV::IsAutomatic(MV::Choice::Automatic, supports));
		EXPECT_FALSE(MV::IsAutomatic(MV::Choice::Off, supports));
	}
}

// What the run script tells of a start, and what it leaves out.
TEST(MenuVr, WhatAStartWasGiven) {
	using enum MV::Choice;
	const auto same = [](const MV::Start& s, MV::Choice setting, bool link, bool launcher) {
		return s.setting == setting && s.link == link && s.launcher == launcher;
	};
	EXPECT_TRUE(same(MV::Started(false, nullptr, nullptr, nullptr), None, false, false)); // KytyLink off
	EXPECT_TRUE(same(MV::Started(false, "", "", nullptr), None, false, false));
	EXPECT_TRUE(same(MV::Started(false, "automatic", nullptr, nullptr), Automatic, false, false));
	EXPECT_TRUE(same(MV::Started(false, "off", nullptr, nullptr), Off, true, false)); // KytyLink on
	EXPECT_TRUE(same(MV::Started(false, nullptr, "1", nullptr), None, true, false));  // a title without VR
	EXPECT_TRUE(same(MV::Started(true, nullptr, "1", nullptr), None, true, false));
	EXPECT_TRUE(same(MV::Started(true, "automatic", "0", nullptr), Automatic, true, false));
	// --vr in the launcher's arguments, or by hand
	EXPECT_TRUE(same(MV::Started(true, nullptr, nullptr, nullptr), None, false, true));
	EXPECT_TRUE(same(MV::Started(true, "automatic", nullptr, nullptr), Automatic, false, true));
	EXPECT_TRUE(same(MV::Started(true, "off", nullptr, nullptr), Off, true, true));
	EXPECT_TRUE(same(MV::Started(true, "automatic", "1", "1"), Automatic, true, true));
}

// What the row shows, and what Restart game counts.
TEST(MenuVr, AStartWithoutVrWaitsForTheNext) {
	using enum MV::Choice;
	const auto look = [](MV::Choice chosen, MV::Choice started, bool supports) { return MV::Look(chosen, {started, true, false, false}, supports, true); };
	for (const auto [chosen, started, supports, automatic, waits]: {
	         std::tuple {None, None, true, true, false},
	         std::tuple {Off, None, true, false, true},
	         std::tuple {Automatic, None, true, true, false},
	         std::tuple {Off, Off, true, false, false},
	         std::tuple {Automatic, Off, true, true, true},
	         std::tuple {None, Off, true, true, true}, // the file was removed
	         std::tuple {Off, Automatic, true, false, true},
	         std::tuple {None, None, false, false, false}, // the headset's library only in a module of the title
	         std::tuple {Automatic, None, false, true, true},
	         std::tuple {Automatic, Automatic, false, true, false},
	     }) {
		const auto now = look(chosen, started, supports);
		EXPECT_EQ(now.automatic, automatic) << static_cast<int>(chosen) << static_cast<int>(started) << supports;
		EXPECT_EQ(now.waits, waits) << static_cast<int>(chosen) << static_cast<int>(started) << supports;
		// With KytyLink off the next start is the same, whatever is chosen.
		const auto off = MV::Look(chosen, {started, false, false, false}, supports, true);
		EXPECT_EQ(off.automatic, automatic);
		EXPECT_FALSE(off.waits);
	}
}

TEST(MenuVr, AStartWithVrShowsWhatIsPluggedIn) {
	using enum MV::Choice;
	for (const auto started: {None, Automatic}) {
		for (const bool plugged: {false, true}) {
			for (const auto chosen: {None, Off, Automatic}) {
				const auto now = MV::Look(chosen, {started, true, true, false}, true, plugged);
				EXPECT_EQ(now.automatic, plugged);
				// The row writes what it does: only a change in Decky, or a file that could not be written, waits.
				EXPECT_EQ(now.waits, (chosen != Off) != plugged) << static_cast<int>(chosen) << plugged;
			}
		}
	}
	// --vr in the launcher's arguments: it is there at the next start, too, whatever is chosen.
	for (const auto started: {None, Off, Automatic}) {
		for (const auto chosen: {None, Off, Automatic}) {
			for (const bool plugged: {false, true}) {
				const auto theirs = MV::Look(chosen, {started, true, true, true}, true, plugged);
				EXPECT_EQ(theirs.automatic, plugged);
				EXPECT_EQ(theirs.waits, !plugged);
			}
		}
	}
}

TEST(MenuVr, AnotherWordIsNoChoice) {
	const auto root = TempRoot();
	const auto file = MV::FileFor((root / "menu" / "PPSA00001").c_str());
	std::filesystem::create_directories(file.parent_path());
	for (const char* word: {"", "1\n", "On\n", "onward\n", "Automatic\n", "automatically\n"}) {
		std::ofstream(file) << word;
		EXPECT_EQ(MV::Read(file), MV::Choice::None) << word;
	}
	for (const char* word: {"on  \r\n", "automatic \r\n", "automatic"}) {
		std::ofstream(file) << word;
		EXPECT_EQ(MV::Read(file), MV::Choice::Automatic) << word;
	}
	std::filesystem::remove_all(root);
}

TEST(MenuVr, AFileThatCannotBeWrittenIsSaid) {
	const auto root = TempRoot();
	std::ofstream(root / "vr") << "a file where the folder belongs";
	EXPECT_FALSE(MV::Write(MV::FileFor((root / "menu" / "PPSA00001").c_str()), true));
	EXPECT_FALSE(MV::Write({}, true));
	std::filesystem::remove_all(root);
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
