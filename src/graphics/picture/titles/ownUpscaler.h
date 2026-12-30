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
// By the title's profile, which exists only for titles that were looked at. `proven`: this run has shown that it is the profile's executable (its TAA shader came by,
// or its code is the same: run/title.h, Code::Profiled). Before that the profile is only what somebody wrote down.
[[nodiscard]] OwnUpscaler FindOwnUpscaler(const Facts::TitleProfile& profile, bool proven, bool pssr_route);

// "own_upscaler" of the title-defaults file (the README there): the name for a title without a profile, or where the profile's word is not right.
// Empty without it; `problem` says why one that is there is not used.
[[nodiscard]] std::string ReadOwnUpscaler(const std::filesystem::path& title_defaults, std::string* problem);

} // namespace Picture::Titles
