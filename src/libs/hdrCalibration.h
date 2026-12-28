#ifndef LIBS_HDRCALIBRATION_H_
#define LIBS_HDRCALIBRATION_H_

// The three brightness values a PS5 keeps from "Adjust HDR" and hands to a game through
// sceSystemServiceGetHdrToneMapLuminance, and Kyty's settings for them. Header-only and free of emulator state, so
// tests/HdrCalibrationTests.cpp covers it without the emulator.
//
//   KYTY_HDR_PEAK_NITS   brightest small highlight the display shows      100 .. 10000   default 981.146
//   KYTY_HDR_FRAME_NITS  brightest level it holds over the whole screen   100 .. peak    default 637.319
//   KYTY_HDR_MIN_NITS    darkest level above black                        0 .. 1         default 0.124935
//
// Unset: the defaults, which are a PS5's own answer before its HDR was adjusted (10-bit PQ codes 0x2ff and 0x2cf).
// A value that is not a number or outside its range is not used; Resolve says so in `notes`, never silently.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

namespace Libs::SystemService::HdrCalibration {

struct Luminance {
	float peak  = 981.145996f;
	float frame = 637.318970f;
	float min   = 0.124935f;
	bool  set   = false; // any setting was used

	bool operator==(const Luminance&) const = default;
};

inline constexpr float kPeakLow = 100.0f, kPeakHigh = 10000.0f, kFrameLow = 100.0f, kMinLow = 0.0f, kMinHigh = 1.0f;

// SMPTE ST 2084 (PQ): a full-range 10-bit code as nits, and back.
inline double NitsOfPqCode(unsigned code) {
	constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
	constexpr double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
	const double     p  = std::pow(static_cast<double>(code > 1023u ? 1023u : code) / 1023.0, 1.0 / m2);
	const double     n  = p - c1 > 0.0 ? p - c1 : 0.0;
	return 10000.0 * std::pow(n / (c2 - c3 * p), 1.0 / m1);
}

inline unsigned PqCodeOfNits(double nits) {
	constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
	constexpr double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
	const double     y  = std::pow((nits < 0.0 ? 0.0 : nits > 10000.0 ? 10000.0 : nits) / 10000.0, m1);
	return static_cast<unsigned>(std::lround(1023.0 * std::pow((c1 + c2 * y) / (1.0 + c3 * y), m2)));
}

// A plain decimal number, nothing after it; nullopt for anything else (empty, text, inf, nan).
inline std::optional<float> ParseNits(const char* text) {
	if (text == nullptr || text[0] == '\0') {
		return std::nullopt;
	}
	char*       end   = nullptr;
	const float value = std::strtof(text, &end);
	if (end == text || *end != '\0' || !std::isfinite(value)) {
		return std::nullopt;
	}
	return value;
}

// The answer for the three settings (each nullptr or empty when unset). `notes` gets one sentence per value that was
// given but not used, and one when the full-frame default had to follow a lower peak.
inline Luminance Resolve(const char* peak, const char* frame, const char* min, std::string* notes = nullptr) {
	Luminance  l;
	const auto note = [notes](const char* name, const char* text, const char* why) {
		if (notes != nullptr) {
			*notes += std::string(notes->empty() ? "" : "; ") + name + "=" + text + " not used: " + why;
		}
	};
	const auto given = [](const char* text) { return text != nullptr && text[0] != '\0'; };
	char       range[64];

	if (given(peak)) {
		if (const auto v = ParseNits(peak); !v) {
			note("KYTY_HDR_PEAK_NITS", peak, "not a number");
		} else if (*v < kPeakLow || *v > kPeakHigh) {
			note("KYTY_HDR_PEAK_NITS", peak, "outside 100 to 10000");
		} else {
			l.peak = *v;
			l.set  = true;
		}
	}
	bool frame_set = false;
	if (given(frame)) {
		if (const auto v = ParseNits(frame); !v) {
			note("KYTY_HDR_FRAME_NITS", frame, "not a number");
		} else if (*v < kFrameLow || *v > l.peak) {
			std::snprintf(range, sizeof(range), "outside 100 to the peak (%g)", static_cast<double>(l.peak));
			note("KYTY_HDR_FRAME_NITS", frame, range);
		} else {
			l.frame   = *v;
			l.set     = true;
			frame_set = true;
		}
	}
	if (!frame_set && l.frame > l.peak) {
		// A peak below the full-frame default: a display cannot hold more over the whole screen than in a highlight.
		l.frame = l.peak;
		if (notes != nullptr) {
			*notes += std::string(notes->empty() ? "" : "; ") + "full frame follows the peak (no usable KYTY_HDR_FRAME_NITS)";
		}
	}
	if (given(min)) {
		if (const auto v = ParseNits(min); !v) {
			note("KYTY_HDR_MIN_NITS", min, "not a number");
		} else if (*v < kMinLow || *v > kMinHigh) {
			note("KYTY_HDR_MIN_NITS", min, "outside 0 to 1");
		} else {
			l.min = *v;
			l.set = true;
		}
	}
	return l;
}

} // namespace Libs::SystemService::HdrCalibration

#endif /* LIBS_HDRCALIBRATION_H_ */
