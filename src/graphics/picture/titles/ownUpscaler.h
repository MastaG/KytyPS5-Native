#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

#include "graphics/picture/facts/titleProfile.h"

// What the title makes its picture with when Kyty leaves that to it, for the player to read.
namespace Picture::Titles {

enum class OwnUpscaler : uint8_t {
	NotKnown,
	Taa,
	Fsr3,
	None, // its PSSR packets are the route: without one of Kyty's its picture is only stretched
};
// By the title's profile, which exists only for titles that were looked at. Whether this executable is the very one the profile was made from does not matter here:
// a title has the same upscaler in every region.
[[nodiscard]] OwnUpscaler FindOwnUpscaler(const Facts::TitleProfile& profile, bool pssr_route);

// "own_upscaler" of the title-defaults file (the README there): the name for a title without a profile, or where the profile's word is not right.
// Empty without it; `problem` says why one that is there is not used.
[[nodiscard]] std::string ReadOwnUpscaler(const std::filesystem::path& title_defaults, std::string* problem);

// "TAA (game)", as the menu, the overlay and Decky name it. `said`: ReadOwnUpscaler, which wins. Empty: not known, or it has none.
[[nodiscard]] std::string OwnUpscalerLabel(OwnUpscaler found, const std::string& said);

} // namespace Picture::Titles
