#ifndef EMULATOR_SRC_LINK_SERVICE_STEAMART_H_
#define EMULATOR_SRC_LINK_SERVICE_STEAMART_H_

#include "link_service/titleArt.h"
#include "protocol/library.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace Libs::LinkService {

// The pictures of the entry "Steam" (steamHere.h), put together from Steam's own as they lie on this machine: its sign, its ground and its name. Kyty brings none of them. Where one is not
// there, or is another one after an update of Steam, the app shows the entry without it.
class SteamArt {
public:
	explicit SteamArt(const std::filesystem::path& steam); // the folder that Steam is in

	[[nodiscard]] uint64_t                                  Mark() const; // another number when one of them is another. Three calls of the system
	[[nodiscard]] std::array<uint64_t, KytyLink::ART_KINDS> Stamps() const; // TitleFacts::art
	TitleArt::Made                                          Make(KytyLink::ArtKind kind, PictureSize within, bool jpeg, SmallPicture& made, std::string& why) const;

private:
	const std::filesystem::path m_ground, m_sign, m_name;
};

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_STEAMART_H_
