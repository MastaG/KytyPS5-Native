#ifndef EMULATOR_LIBS_SYSTEMPARAMS_H_
#define EMULATOR_LIBS_SYSTEMPARAMS_H_

// The console settings sceSystemServiceParamGetInt answers from the host (KYTY_SYSPARAM_HOST=0 turns it off): date format,
// time format, time zone and daylight saving. Without the switch they are the fixed answers of before (DD/MM/YYYY,
// 24-hour, UTC+3, no daylight saving), whatever the host's zone: the clock (sceRtcGetCurrentClockLocalTime) follows
// the host already, so the two disagree wherever the host is not at UTC+3.
// Pure functions, no host calls: libSystemService.cpp feeds them the host's locale strings and tm fields.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace Libs::SystemService::HostParams {

constexpr int DATE_YYYYMMDD = 0;
constexpr int DATE_DDMMYYYY = 1;
constexpr int DATE_MMDDYYYY = 2;

constexpr int TIME_12HOUR = 0;
constexpr int TIME_24HOUR = 1;

// The conversion character of the strftime specification starting at fmt[at] == '%' (flags, a width and the E / O
// modifiers skipped), or 0 at the end of the string.
inline char ConversionAt(std::string_view fmt, size_t at, size_t* end) {
	size_t i = at + 1;
	while (i < fmt.size() && (fmt[i] == '-' || fmt[i] == '_' || fmt[i] == '^' || fmt[i] == '#' || fmt[i] == 'E' || fmt[i] == 'O' ||
	                          (fmt[i] >= '0' && fmt[i] <= '9'))) {
		i++;
	}
	*end = i;
	return i < fmt.size() ? fmt[i] : '\0';
}

// The console's date format for a strftime date format (the locale's D_FMT): the order in which day, month and year
// first appear. Nothing for a format without all three or in an order the console has no setting for.
inline std::optional<int> DateFormatOf(std::string_view fmt) {
	long day = -1, month = -1, year = -1;
	const auto first = [](long& field, long at) {
		if (field < 0) {
			field = at;
		}
	};
	for (size_t i = 0; i < fmt.size(); i++) {
		if (fmt[i] != '%') {
			continue;
		}
		size_t     end = i;
		const char c   = ConversionAt(fmt, i, &end);
		const long at  = static_cast<long>(i) * 4; // room for the three fields of %D and %F
		switch (c) {
			case 'd':
			case 'e': first(day, at); break;
			case 'm':
			case 'b':
			case 'B':
			case 'h': first(month, at); break;
			case 'y':
			case 'Y': first(year, at); break;
			case 'D': // %m/%d/%y
				first(month, at);
				first(day, at + 1);
				first(year, at + 2);
				break;
			case 'F': // %Y-%m-%d
				first(year, at);
				first(month, at + 1);
				first(day, at + 2);
				break;
			default: break;
		}
		i = end;
	}
	if (day < 0 || month < 0 || year < 0) {
		return std::nullopt;
	}
	if (year < month && month < day) {
		return DATE_YYYYMMDD;
	}
	if (day < month && month < year) {
		return DATE_DDMMYYYY;
	}
	if (month < day && day < year) {
		return DATE_MMDDYYYY;
	}
	return std::nullopt;
}

// The console's time format for a strftime time format (the locale's T_FMT): its first hour conversion decides.
inline std::optional<int> TimeFormatOf(std::string_view fmt) {
	for (size_t i = 0; i < fmt.size(); i++) {
		if (fmt[i] != '%') {
			continue;
		}
		size_t     end = i;
		const char c   = ConversionAt(fmt, i, &end);
		switch (c) {
			case 'I':
			case 'l':
			case 'r':
			case 'p':
			case 'P': return TIME_12HOUR;
			case 'H':
			case 'k':
			case 'R':
			case 'T': return TIME_24HOUR;
			default: break;
		}
		i = end;
	}
	return std::nullopt;
}

struct Zone {
	int minutes;    // east of UTC, standard time (the daylight-saving hour is not in it)
	int summertime; // 1 while daylight saving is in effect
};

// From a broken-down local time's tm_gmtoff (seconds east of UTC, daylight saving included) and tm_isdst.
// The console keeps the zone and the daylight-saving state as two settings; that the zone is the standard-time
// offset in minutes is an inference (the fixed answer of before, +180, is UTC+3 in minutes), not a documented fact.
// Daylight saving is taken as one hour, which holds everywhere but Lord Howe Island (30 minutes).
inline Zone ZoneOf(long gmtoff_seconds, int isdst) {
	const bool dst = isdst > 0;
	return {static_cast<int>((gmtoff_seconds - (dst ? 3600 : 0)) / 60), dst ? 1 : 0};
}

// The value of KEY in the text of a locale.conf (systemd's /etc/locale.conf, or ~/.config/locale.conf): lines of
// KEY=value, the value optionally in quotes, # comments. Empty when the key is not there.
inline std::string LocaleConfValue(std::string_view text, std::string_view key) {
	std::string found;
	while (!text.empty()) {
		const auto       nl   = text.find('\n');
		std::string_view line = text.substr(0, nl);
		text                  = nl == std::string_view::npos ? std::string_view {} : text.substr(nl + 1);
		const auto trim = [](std::string_view& s) {
			while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
				s.remove_prefix(1);
			}
			while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
				s.remove_suffix(1);
			}
		};
		trim(line);
		if (line.empty() || line.front() == '#' || !line.starts_with(key) || line.size() <= key.size() || line[key.size()] != '=') {
			continue;
		}
		std::string_view value = line.substr(key.size() + 1);
		trim(value);
		if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front()) {
			value = value.substr(1, value.size() - 2);
		}
		found = std::string(value); // the last one wins, as in a shell
	}
	return found;
}

// The locale name the time formats come from. The environment as the C library reads it (LC_ALL, then LC_TIME), then
// LC_TIME of the locale.conf files, then LANG of the environment, then LANG of the files: a game session often carries
// LANG alone (gamescope's on the BC-250 does), while the player's LC_TIME is in /etc/locale.conf only. Empty for
// none, C or POSIX: their formats (%m/%d/%y) say nothing about the player, and the fixed answers stay.
inline std::string_view TimeLocaleOf(std::string_view lc_all, std::string_view lc_time, std::string_view conf_lc_time,
                                     std::string_view lang, std::string_view conf_lang) {
	for (const std::string_view name: {lc_all, lc_time, conf_lc_time, lang, conf_lang}) {
		if (!name.empty()) {
			if (name == "C" || name == "POSIX" || name.starts_with("C.")) {
				return {};
			}
			return name;
		}
	}
	return {};
}

} // namespace Libs::SystemService::HostParams

#endif
