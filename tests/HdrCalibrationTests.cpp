#include "libs/hdrCalibration.h"
#include "libs/hdrCalibrationStore.h"

#include <unistd.h>

#include <gtest/gtest.h>

namespace Hdr = Libs::SystemService::HdrCalibration;

TEST(HdrCalibration, UnsetIsThePs5UnadjustedAnswer) {
	std::string notes;
	const auto  l = Hdr::Resolve(nullptr, "", nullptr, &notes);
	EXPECT_FALSE(l.set);
	EXPECT_EQ(l.peak, 981.145996f);
	EXPECT_EQ(l.frame, 637.318970f);
	EXPECT_EQ(l.min, 0.124935f);
	EXPECT_TRUE(notes.empty());
}

TEST(HdrCalibration, PqCodesOfTheDefaults) {
	// The console keeps the adjustment as 10-bit PQ codes; the two defaults are codes 0x2ff and 0x2cf.
	EXPECT_NEAR(Hdr::NitsOfPqCode(0x2ff), 981.146, 0.05);
	EXPECT_NEAR(Hdr::NitsOfPqCode(0x2cf), 637.319, 0.05);
	EXPECT_EQ(Hdr::PqCodeOfNits(981.146), 0x2ffu);
	EXPECT_EQ(Hdr::PqCodeOfNits(637.319), 0x2cfu);
	EXPECT_EQ(Hdr::PqCodeOfNits(0.0), 0u);
	EXPECT_EQ(Hdr::PqCodeOfNits(10000.0), 1023u);
	EXPECT_EQ(Hdr::PqCodeOfNits(400.0), 668u);
	EXPECT_EQ(Hdr::PqCodeOfNits(1500.0), 814u);
	EXPECT_NEAR(Hdr::NitsOfPqCode(1023), 10000.0, 0.01);
	EXPECT_EQ(Hdr::NitsOfPqCode(0), 0.0);
}

TEST(HdrCalibration, ValuesInRangeAreUsed) {
	std::string notes;
	const auto  l = Hdr::Resolve("1500", "1000.5", "0.01", &notes);
	EXPECT_TRUE(l.set);
	EXPECT_EQ(l.peak, 1500.0f);
	EXPECT_EQ(l.frame, 1000.5f);
	EXPECT_EQ(l.min, 0.01f);
	EXPECT_TRUE(notes.empty());
	EXPECT_EQ(Hdr::Resolve("100", "100", "0").frame, 100.0f);
	EXPECT_EQ(Hdr::Resolve("10000", nullptr, "1").peak, 10000.0f);
}

TEST(HdrCalibration, OutOfRangeIsRefusedWithANote) {
	std::string notes;
	auto        l = Hdr::Resolve("99", "50", "2", &notes);
	EXPECT_FALSE(l.set);
	EXPECT_EQ(l.peak, 981.145996f);
	EXPECT_EQ(l.frame, 637.318970f);
	EXPECT_EQ(l.min, 0.124935f);
	EXPECT_NE(notes.find("KYTY_HDR_PEAK_NITS=99 not used"), std::string::npos);
	EXPECT_NE(notes.find("KYTY_HDR_FRAME_NITS=50 not used"), std::string::npos);
	EXPECT_NE(notes.find("KYTY_HDR_MIN_NITS=2 not used"), std::string::npos);
	notes.clear();
	l = Hdr::Resolve("10001", "-1", "-0.1", &notes);
	EXPECT_FALSE(l.set);
	notes.clear();
	l = Hdr::Resolve("abc", "600nits", "nan", &notes);
	EXPECT_FALSE(l.set);
	EXPECT_NE(notes.find("KYTY_HDR_PEAK_NITS=abc not used: not a number"), std::string::npos);
	EXPECT_NE(notes.find("KYTY_HDR_FRAME_NITS=600nits not used: not a number"), std::string::npos);
	EXPECT_NE(notes.find("KYTY_HDR_MIN_NITS=nan not used: not a number"), std::string::npos);
}

TEST(HdrCalibration, FullFrameNeverAboveThePeak) {
	std::string notes;
	// A full-frame value above the peak given is refused, and the default then follows the lower peak.
	auto l = Hdr::Resolve("400", "600", nullptr, &notes);
	EXPECT_EQ(l.peak, 400.0f);
	EXPECT_EQ(l.frame, 400.0f);
	EXPECT_NE(notes.find("KYTY_HDR_FRAME_NITS=600 not used"), std::string::npos);
	EXPECT_NE(notes.find("full frame follows the peak"), std::string::npos);
	notes.clear();
	// Peak alone, below the full-frame default.
	l = Hdr::Resolve("500", nullptr, nullptr, &notes);
	EXPECT_EQ(l.frame, 500.0f);
	EXPECT_NE(notes.find("full frame follows the peak"), std::string::npos);
	notes.clear();
	// Peak alone, above it: the default stays.
	l = Hdr::Resolve("1500", nullptr, nullptr, &notes);
	EXPECT_EQ(l.frame, 637.318970f);
	EXPECT_TRUE(notes.empty());
	// Full frame alone is judged against the default peak.
	EXPECT_EQ(Hdr::Resolve(nullptr, "900", nullptr).frame, 900.0f);
	EXPECT_EQ(Hdr::Resolve(nullptr, "990", nullptr).frame, 637.318970f);
}

TEST(HdrCalibrationStore, FileIsAboveTheMenuFolder) {
	EXPECT_EQ(Hdr::Store::FileFor("/c/KytyPS5-Native/menu/PPSA00001"), std::filesystem::path("/c/KytyPS5-Native/hdr-calibration"));
	EXPECT_TRUE(Hdr::Store::FileFor(nullptr).empty());
	EXPECT_TRUE(Hdr::Store::FileFor("/c/KytyPS5-Native/other/PPSA00001").empty());
}

TEST(HdrCalibrationStore, SavesLoadsAndRemoves) {
	const auto root = std::filesystem::temp_directory_path() / ("kyty-hdrstore-" + std::to_string(::getpid()));
	std::filesystem::remove_all(root);
	std::filesystem::create_directories(root / "menu");
	const auto file = Hdr::Store::FileFor((root / "menu" / "PPSA00001").c_str());
	EXPECT_FALSE(Hdr::Store::Load(file).set);
	Hdr::Luminance l;
	l.peak  = 1500.0f;
	l.frame = 800.0f;
	l.min   = 0.01f;
	ASSERT_TRUE(Hdr::Store::Save(file, l));
	const auto back = Hdr::Store::Load(file);
	EXPECT_TRUE(back.set);
	EXPECT_NEAR(back.peak, 1500.0f, 0.01f);
	EXPECT_NEAR(back.frame, 800.0f, 0.01f);
	EXPECT_NEAR(back.min, 0.01f, 0.0001f);
	{
		std::FILE* f = std::fopen(file.c_str(), "w");
		std::fputs("peak=50\nframe=abc\n", f); // below the limit, not a number: not used
		std::fclose(f);
	}
	std::string notes;
	const auto  bad = Hdr::Store::Load(file, &notes);
	EXPECT_FALSE(bad.set);
	EXPECT_FALSE(notes.empty());
	EXPECT_NEAR(bad.peak, 981.146f, 0.01f);
	ASSERT_TRUE(Hdr::Store::Remove(file));
	EXPECT_FALSE(Hdr::Store::Load(file).set);
	std::filesystem::remove_all(root);
}

TEST(HdrCalibrationStore, LiveValuesOnlyAfterAChange) {
	Hdr::Luminance l;
	uint32_t       generation = 99;
	EXPECT_FALSE(Hdr::Store::Live(&l, &generation));
	EXPECT_EQ(generation, 0u);
	Hdr::Luminance set;
	set.peak = 1200.0f;
	Hdr::Store::SetLive(set);
	EXPECT_TRUE(Hdr::Store::Live(&l, &generation));
	EXPECT_EQ(generation, 1u);
	EXPECT_NEAR(l.peak, 1200.0f, 0.01f);
}

// The screen of KytyLink's app: after what is set by hand, before all that was adjusted here, and only while it is there.
TEST(HdrCalibrationStore, TheAppsScreenComesBeforeWhatWasAdjusted) {
	using Hdr::Store::From;
	Hdr::Luminance file {.peak = 1500.0f, .frame = 800.0f, .min = 0.01f, .set = true}, page {.peak = 1200.0f, .frame = 700.0f, .min = 0.02f, .set = true},
	    app {.peak = 600.0f, .frame = 300.0f, .min = 0.05f, .set = true}, hand {.peak = 2000.0f, .frame = 900.0f, .min = 0.0f, .set = true};
	Hdr::Store::SetApp(std::nullopt);
	Hdr::Store::SetLive(page);
	EXPECT_EQ(Hdr::Store::AnswerNow(file).l, page);
	EXPECT_EQ(Hdr::Store::AnswerNow(file).from, From::Page);
	Hdr::Store::SetApp(app);
	EXPECT_EQ(Hdr::Store::AnswerNow(file).l, app);
	EXPECT_EQ(Hdr::Store::AnswerNow(file).from, From::App);
	EXPECT_EQ(Hdr::Store::Current(), app);
	EXPECT_EQ(Hdr::Store::Adjusted(), page); // what the page itself begins with
	EXPECT_EQ(Hdr::Store::AppForNext(), "600.0000,300.0000,0.0500");
	::setenv("KYTY_HDR_PEAK_NITS", "2000", 1);
	EXPECT_EQ(Hdr::Store::AnswerNow(hand).l, hand);
	EXPECT_EQ(Hdr::Store::AnswerNow(hand).from, From::Settings);
	EXPECT_FALSE(Hdr::Store::App().has_value());
	EXPECT_TRUE(Hdr::Store::AppForNext().empty());
	::unsetenv("KYTY_HDR_PEAK_NITS");
	EXPECT_EQ(Hdr::Store::AnswerNow(file).from, From::App);
	Hdr::Store::SetApp(std::nullopt);
	EXPECT_EQ(Hdr::Store::AnswerNow(file).l, page);

	// What the game was given: another only when it is another.
	uint32_t count = 0;
	EXPECT_FALSE(Hdr::Store::Given(&count).has_value());
	EXPECT_EQ(count, 0u);
	EXPECT_TRUE(Hdr::Store::Give(app));
	EXPECT_FALSE(Hdr::Store::Give(app));
	EXPECT_TRUE(Hdr::Store::Give(page));
	EXPECT_EQ(*Hdr::Store::Given(&count), page);
	EXPECT_EQ(count, 2u);
}

// What the program before this one has left (LoadExec), and nonsense in its place.
TEST(HdrCalibrationStore, TheNextProgramHasTheAppsScreenFromItsFirstCall) {
	::setenv(Hdr::Store::AppVariable, "600.0000,300.0000,0.0500", 1);
	{
		Hdr::Store::AppScreen next;
		ASSERT_TRUE(next.now.has_value());
		EXPECT_EQ(next.now->peak, 600.0f);
		EXPECT_EQ(next.now->frame, 300.0f);
		EXPECT_LT(next.until, Hdr::Store::AppScreen::Clock::now() + std::chrono::seconds(11));
	}
	for (const char* wrong: {"", "600", "600,300", "50,40,0", "600,700,0", "600,300,2", "nan,nan,nan", "a,b,c"}) {
		::setenv(Hdr::Store::AppVariable, wrong, 1);
		EXPECT_FALSE(Hdr::Store::AppScreen().now.has_value()) << wrong;
	}
	::unsetenv(Hdr::Store::AppVariable);
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
