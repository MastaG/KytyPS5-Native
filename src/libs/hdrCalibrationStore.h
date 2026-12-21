#ifndef LIBS_HDRCALIBRATIONSTORE_H_
#define LIBS_HDRCALIBRATIONSTORE_H_

#include "libs/hdrCalibration.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

// Where the result of the Home menu's "Adjust HDR" page is kept (BC250 gaps.md G86): the file
// ~/.config/KytyPS5-Native/hdr-calibration (peak=, frame=, min= in nits, one per line), for every game, found from
// the menu file's path (KYTY_MENU_SETTINGS = <that folder>/menu/<title id>). SystemServiceGetHdrToneMapLuminance
// answers, in this order: the KYTY_HDR_*_NITS settings when any is set; the values the page saved in this run
// (Live); the file; the PS5's unadjusted numbers. Header only.
namespace Libs::SystemService::HdrCalibration::Store {

[[nodiscard]] inline std::filesystem::path FileFor(const char* menu_settings) {
	if (menu_settings == nullptr || menu_settings[0] == '\0') return {};
	const std::filesystem::path menu(menu_settings);
	if (!menu.has_filename() || menu.parent_path().filename() != "menu") return {};
	return menu.parent_path().parent_path() / "hdr-calibration";
}

// The file's values through the same limits as the settings (Resolve); `set` false: no file or nothing usable in it.
[[nodiscard]] inline Luminance Load(const std::filesystem::path& file, std::string* notes = nullptr) {
	if (file.empty()) return {};
	std::FILE* f = std::fopen(file.c_str(), "r");
	if (f == nullptr) return {};
	char        line[64];
	std::string peak, frame, min;
	for (int i = 0; i < 8 && std::fgets(line, sizeof(line), f) != nullptr; i++) {
		line[std::strcspn(line, "\r\n")] = '\0';
		if (std::strncmp(line, "peak=", 5) == 0) peak = line + 5;
		if (std::strncmp(line, "frame=", 6) == 0) frame = line + 6;
		if (std::strncmp(line, "min=", 4) == 0) min = line + 4;
	}
	std::fclose(f);
	return Resolve(peak.c_str(), frame.c_str(), min.c_str(), notes);
}

inline bool Save(const std::filesystem::path& file, const Luminance& l) {
	if (file.empty()) return false;
	std::error_code             ec;
	const std::filesystem::path tmp = file.string() + ".tmp";
	std::FILE*                  f   = std::fopen(tmp.c_str(), "w");
	if (f == nullptr) return false;
	const bool ok = std::fprintf(f, "peak=%.2f\nframe=%.2f\nmin=%.4f\n", static_cast<double>(l.peak), static_cast<double>(l.frame),
	                             static_cast<double>(l.min)) > 0;
	if (std::fclose(f) != 0 || !ok) {
		std::filesystem::remove(tmp, ec);
		return false;
	}
	std::filesystem::rename(tmp, file, ec);
	return !ec;
}

inline bool Remove(const std::filesystem::path& file) {
	if (file.empty()) return false;
	std::error_code ec;
	std::filesystem::remove(file, ec);
	return !ec;
}

// The values the page saved (or set back to the defaults) while this game runs: a game that keeps asking gets them at
// its next call. generation 0: nothing changed in this run.
inline std::atomic<uint32_t> g_generation {0};
inline std::atomic<float>    g_peak {0.0f}, g_frame {0.0f}, g_min {0.0f};
inline std::atomic<bool>     g_set {false}; // (false: set back to the defaults)

inline void SetLive(const Luminance& l) noexcept {
	g_peak.store(l.peak, std::memory_order_relaxed);
	g_frame.store(l.frame, std::memory_order_relaxed);
	g_min.store(l.min, std::memory_order_relaxed);
	g_set.store(l.set, std::memory_order_relaxed);
	g_generation.fetch_add(1, std::memory_order_release);
}

// False: nothing changed in this run (use the start values).
[[nodiscard]] inline bool Live(Luminance* l, uint32_t* generation = nullptr) noexcept {
	const uint32_t g = g_generation.load(std::memory_order_acquire);
	if (generation != nullptr) *generation = g;
	if (g == 0) return false;
	l->peak  = g_peak.load(std::memory_order_relaxed);
	l->frame = g_frame.load(std::memory_order_relaxed);
	l->min   = g_min.load(std::memory_order_relaxed);
	l->set   = g_set.load(std::memory_order_relaxed);
	return true;
}

// True when a KYTY_HDR_*_NITS setting is given: it wins over the page's result.
[[nodiscard]] inline bool PinnedBySettings() noexcept {
	for (const char* name: {"KYTY_HDR_PEAK_NITS", "KYTY_HDR_FRAME_NITS", "KYTY_HDR_MIN_NITS"}) {
		if (const char* v = std::getenv(name); v != nullptr && v[0] != '\0') return true;
	}
	return false;
}

// What a game is answered right now (the order above), without logging.
[[nodiscard]] inline Luminance Current() {
	if (PinnedBySettings()) {
		return Resolve(std::getenv("KYTY_HDR_PEAK_NITS"), std::getenv("KYTY_HDR_FRAME_NITS"), std::getenv("KYTY_HDR_MIN_NITS"));
	}
	Luminance l;
	if (Live(&l)) return l;
	return Load(FileFor(std::getenv("KYTY_MENU_SETTINGS")));
}

// KYTY_HDR_METADATA=1 (off unless set; read once): the HDR10 swapchain carries the calibration as HDR metadata
// (mastering peak and minimum, content peak and frame average), which gamescope forwards to the display in place of
// its own default. gamescope changes no pixel with it; what the display does with it is the display's business.
[[nodiscard]] inline bool MetadataWanted() noexcept {
	static const bool wanted = [] {
		const char* v = std::getenv("KYTY_HDR_METADATA");
		return v != nullptr && v[0] == '1' && v[1] == '\0';
	}();
	return wanted;
}

} // namespace Libs::SystemService::HdrCalibration::Store

#endif /* LIBS_HDRCALIBRATIONSTORE_H_ */
