#ifndef EMULATOR_SRC_LINK_SERVICE_TITLEART_H_
#define EMULATOR_SRC_LINK_SERVICE_TITLEART_H_

#include "link_service/smallPicture.h"
#include "link_service/titleList.h"
#include "session/linkService.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>

// The titles' own pictures, from sce_sys of their folder or archive or of what lies over it (common/appOverlay.h), and small copies of them on the disk.
namespace Libs::LinkService {

class TitleArt {
public:
	static constexpr uint64_t MOST_KEPT_BYTES = uint64_t {256} << 20u; // of copies: those that were not asked for longest go

	// `folder`: for the copies; made with the first one.
	explicit TitleArt(std::filesystem::path folder, uint64_t most_kept = MOST_KEPT_BYTES): m_folder(std::move(folder)), m_most(most_kept) {}

	// TitleFacts::art. An archive is looked into once for as long as it stays the same.
	[[nodiscard]] std::array<uint64_t, KytyLink::ART_KINDS> Stamps(const ListedTitle& title);
	// TitlesHere::Art
	KytyLink::ArtLack Get(const ListedTitle& title, KytyLink::ArtKind kind, KytyLink::ArtSize size, bool jpeg, bool title_runs, KytyLink::TitlesHere::ArtCopy& copy, std::string& why);

	enum class Made : uint8_t { Yes, None, Later }; // None: it is known that there is nothing to show. Later: perhaps then
	using Making = std::function<Made(PictureSize within, SmallPicture& made, std::string& why)>;
	// The copy of one that `make` makes when there is none yet. `stamp`: another number when it would be another picture; 0: there is none.
	KytyLink::ArtLack Copy(const KytyLink::TitleId& id, KytyLink::ArtKind kind, KytyLink::ArtSize size, bool jpeg, bool title_runs, uint64_t stamp, const Making& make, KytyLink::TitlesHere::ArtCopy& copy,
	                       std::string& why);

private:
	struct Known {
		uint64_t                                  mark = 0; // of the archive or its folder
		std::array<uint64_t, KytyLink::ART_KINDS> stamps {};
	};
	bool Find(const std::string& start, bool jpeg, KytyLink::TitlesHere::ArtCopy& copy, bool& none) const;
	void MakeRoom(uint64_t bytes) const;

	const std::filesystem::path            m_folder;
	const uint64_t                         m_most;
	std::unordered_map<std::string, Known> m_known; // by the title's path; as many as there are titles
};

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_TITLEART_H_
