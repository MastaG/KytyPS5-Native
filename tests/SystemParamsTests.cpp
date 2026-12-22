#include "libs/systemParams.h"

#include <gtest/gtest.h>

// KYTY_SYSPARAM_HOST: the console's date format, time format, time zone and daylight saving from the host's.

namespace {

namespace Host = Libs::SystemService::HostParams;

} // namespace

TEST(SystemParamsHost, DateFormatFollowsFieldOrder) {
	EXPECT_EQ(Host::DateFormatOf("%d.%m.%y"), Host::DATE_DDMMYYYY);   // uk_UA, de_DE
	EXPECT_EQ(Host::DateFormatOf("%d/%m/%Y"), Host::DATE_DDMMYYYY);   // en_GB
	EXPECT_EQ(Host::DateFormatOf("%m/%d/%Y"), Host::DATE_MMDDYYYY);   // en_US
	EXPECT_EQ(Host::DateFormatOf("%Y年%m月%d日"), Host::DATE_YYYYMMDD); // ja_JP
	EXPECT_EQ(Host::DateFormatOf("%Y-%m-%d"), Host::DATE_YYYYMMDD);   // sv_SE
	EXPECT_EQ(Host::DateFormatOf("%-d %b %Y"), Host::DATE_DDMMYYYY);
	EXPECT_EQ(Host::DateFormatOf("%Ey/%Om/%Od"), Host::DATE_YYYYMMDD);
}

TEST(SystemParamsHost, DateFormatCompositeConversions) {
	EXPECT_EQ(Host::DateFormatOf("%D"), Host::DATE_MMDDYYYY);
	EXPECT_EQ(Host::DateFormatOf("%F"), Host::DATE_YYYYMMDD);
	EXPECT_EQ(Host::DateFormatOf("%a %F"), Host::DATE_YYYYMMDD);
}

TEST(SystemParamsHost, DateFormatUnknownLeavesTheFixedAnswer) {
	EXPECT_FALSE(Host::DateFormatOf(""));
	EXPECT_FALSE(Host::DateFormatOf("%d.%m"));
	EXPECT_FALSE(Host::DateFormatOf("%x"));
	EXPECT_FALSE(Host::DateFormatOf("%"));
	EXPECT_FALSE(Host::DateFormatOf("%%d %%m %%y"));
	EXPECT_FALSE(Host::DateFormatOf("%Y %d %m")); // no console setting for year, day, month
	EXPECT_FALSE(Host::DateFormatOf("%m %Y %d"));
}

TEST(SystemParamsHost, TimeFormat) {
	EXPECT_EQ(Host::TimeFormatOf("%T"), Host::TIME_24HOUR);          // uk_UA, de_DE
	EXPECT_EQ(Host::TimeFormatOf("%H:%M:%S"), Host::TIME_24HOUR);
	EXPECT_EQ(Host::TimeFormatOf("%r"), Host::TIME_12HOUR);          // en_US
	EXPECT_EQ(Host::TimeFormatOf("%I:%M:%S %p"), Host::TIME_12HOUR);
	EXPECT_EQ(Host::TimeFormatOf("%p %I:%M"), Host::TIME_12HOUR);
	EXPECT_EQ(Host::TimeFormatOf("%k:%M"), Host::TIME_24HOUR);
	EXPECT_EQ(Host::TimeFormatOf("%-I.%M"), Host::TIME_12HOUR);
	EXPECT_FALSE(Host::TimeFormatOf(""));
	EXPECT_FALSE(Host::TimeFormatOf("%M:%S"));
	EXPECT_FALSE(Host::TimeFormatOf("%%H"));
}

TEST(SystemParamsHost, ZoneIsStandardTimeInMinutes) {
	// Europe/Bucharest: winter UTC+2, summer UTC+3 with daylight saving.
	EXPECT_EQ(Host::ZoneOf(7200, 0).minutes, 120);
	EXPECT_EQ(Host::ZoneOf(7200, 0).summertime, 0);
	EXPECT_EQ(Host::ZoneOf(10800, 1).minutes, 120);
	EXPECT_EQ(Host::ZoneOf(10800, 1).summertime, 1);
	// Moscow: UTC+3, no daylight saving: the fixed answer of before.
	EXPECT_EQ(Host::ZoneOf(10800, 0).minutes, 180);
	// New York, Kolkata, UTC, and an unknown tm_isdst (-1).
	EXPECT_EQ(Host::ZoneOf(-14400, 1).minutes, -300);
	EXPECT_EQ(Host::ZoneOf(-18000, 0).minutes, -300);
	EXPECT_EQ(Host::ZoneOf(19800, 0).minutes, 330);
	EXPECT_EQ(Host::ZoneOf(0, 0).minutes, 0);
	EXPECT_EQ(Host::ZoneOf(3600, -1).minutes, 60);
	EXPECT_EQ(Host::ZoneOf(3600, -1).summertime, 0);
}

TEST(SystemParamsHost, TimeLocalePrecedence) {
	EXPECT_EQ(Host::TimeLocaleOf("de_DE.UTF-8", "uk_UA.UTF-8", "fr_FR.UTF-8", "en_US.UTF-8", "ja_JP.UTF-8"), "de_DE.UTF-8");
	EXPECT_EQ(Host::TimeLocaleOf("", "uk_UA.UTF-8", "fr_FR.UTF-8", "en_US.UTF-8", ""), "uk_UA.UTF-8");
	// The BC-250's game session: LANG alone in the environment, LC_TIME in /etc/locale.conf.
	EXPECT_EQ(Host::TimeLocaleOf("", "", "uk_UA.UTF-8", "en_US.UTF-8", "en_US.UTF-8"), "uk_UA.UTF-8");
	EXPECT_EQ(Host::TimeLocaleOf("", "", "", "en_US.UTF-8", "ja_JP.UTF-8"), "en_US.UTF-8");
	EXPECT_EQ(Host::TimeLocaleOf("", "", "", "", "ja_JP.UTF-8"), "ja_JP.UTF-8");
	EXPECT_TRUE(Host::TimeLocaleOf("", "", "", "", "").empty());
	EXPECT_TRUE(Host::TimeLocaleOf("", "", "", "C", "").empty());
	EXPECT_TRUE(Host::TimeLocaleOf("", "POSIX", "uk_UA.UTF-8", "en_US.UTF-8", "").empty());
	EXPECT_TRUE(Host::TimeLocaleOf("C.UTF-8", "uk_UA.UTF-8", "", "", "").empty());
}

TEST(SystemParamsHost, LocaleConf) {
	const char* conf = "LANG=en_US.UTF-8\n# LC_TIME=de_DE.UTF-8\nLC_TIME=uk_UA.UTF-8\r\n  LC_NUMERIC = x\nLC_TIMEX=no\n";
	EXPECT_EQ(Host::LocaleConfValue(conf, "LC_TIME"), "uk_UA.UTF-8");
	EXPECT_EQ(Host::LocaleConfValue(conf, "LANG"), "en_US.UTF-8");
	EXPECT_EQ(Host::LocaleConfValue(conf, "LC_ALL"), "");
	EXPECT_EQ(Host::LocaleConfValue("LANG=\"ja_JP.UTF-8\"", "LANG"), "ja_JP.UTF-8");
	EXPECT_EQ(Host::LocaleConfValue("LANG='ja_JP.UTF-8'\nLANG=fr_FR.UTF-8", "LANG"), "fr_FR.UTF-8");
	EXPECT_EQ(Host::LocaleConfValue("", "LANG"), "");
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
