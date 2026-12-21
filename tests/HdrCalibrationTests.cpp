#include "libs/hdrCalibration.h"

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

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
