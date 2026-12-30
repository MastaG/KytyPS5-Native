#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_DLSSSETUP_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_DLSSSETUP_H_

#include <cctype>
#include <string>
#include <string_view>

// HLX DLSS is built on this PC, once, before a start of the game and never beside it (kytyps5-run.sh, helix_dlss_first_start): beside PPSA38500 it took
// 25 minutes and more instead of 5, and the frames of the game. The Home menu offers it all the same: the choice orders it for the next start and
// offers that start at once. What such a start would build, and the words for it. Header only, no emulator state: tested alone.
namespace Libs::Graphics::DlssSetup {

// What the run script says of the next start (KYTY_MENU_DLSS_SETUP): "<time>|<time with the Vulkan kernels>[|auto]", or why it cannot build it, as a reason
// code of the image options. The times are words ("about 5 minutes") from kytyps5-setup-progress.py, which tells the time left of the set-up too: what it
// took on this PC the last time, else on a BC-250. auto: it is built at the next start without being asked for.
struct Offer {
	bool        here = false, by_itself = false;
	std::string time, vulkan_time;
	std::string why; // not here
};
[[nodiscard]] inline Offer Parse(const char* text) {
	const std::string_view v = text != nullptr ? text : "";
	if (v.empty() || v.starts_with("missing:")) return {.why = v.empty() ? "missing:hlx_dlss" : std::string(v)}; // (nothing said: Kyty was started without the run script)
	Offer        o {.here = true};
	const size_t first = v.find('|'), second = first == v.npos ? v.npos : v.find('|', first + 1);
	o.time             = v.substr(0, first);
	if (first != v.npos) o.vulkan_time = v.substr(first + 1, second == v.npos ? v.npos : second - first - 1);
	o.by_itself = second != v.npos && v.substr(second + 1) == "auto";
	return o;
}

struct Facts {
	bool library_missing = false; // HLX DLSS is not built here
	bool dlss_wanted     = false; // the next start's upscaler
	bool vulkan_wanted   = false; // the next start's backend
	bool vulkan_built    = false;
	[[nodiscard]] bool VulkanDue() const { return vulkan_wanted && !vulkan_built; }
};
enum class Due { Nothing, Dlss, Vulkan };
// What the player's choices bring.
[[nodiscard]] inline Due Ordered(const Offer& o, const Facts& f) {
	if (!o.here) return Due::Nothing;
	return f.library_missing && f.dlss_wanted ? Due::Dlss : f.VulkanDue() ? Due::Vulkan : Due::Nothing;
}
// Whether the next start builds something, chosen here or not.
[[nodiscard]] inline bool Builds(const Offer& o, const Facts& f) {
	return Ordered(o, f) != Due::Nothing || (o.here && o.by_itself && f.library_missing);
}
// "About 5 minutes, once. Needs internet."
[[nodiscard]] inline std::string Takes(const Offer& o, const Facts& f) {
	std::string t = f.VulkanDue() ? o.vulkan_time : o.time;
	if (t.empty()) return "It is done once. Needs internet.";
	t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
	return t + ", once. Needs internet.";
}

} // namespace Libs::Graphics::DlssSetup

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_DLSSSETUP_H_
