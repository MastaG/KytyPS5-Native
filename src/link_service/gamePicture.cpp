#include "link_service/gamePicture.h"

#include "common/appOverlay.h"
#include "common/archive.h"
#include "common/file.h"
#include "common/stringUtils.h"
#include "link_service/smallPicture.h"

#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <system_error>

namespace Libs::LinkService {

namespace {

std::optional<PictureSize> SizeOf(std::string_view text) {
	PictureSize       size;
	const char* const last  = text.data() + text.size();
	const auto        width = std::from_chars(text.data(), last, size.width);
	if (width.ec != std::errc {} || width.ptr == last || *width.ptr != 'x') {
		return std::nullopt;
	}
	const auto height = std::from_chars(width.ptr + 1, last, size.height);
	if (height.ec != std::errc {} || height.ptr != last || size.width == 0 || size.height == 0) {
		return std::nullopt;
	}
	return size;
}

} // namespace

int WriteGamePicture(const std::filesystem::path& game, std::string_view file, std::string_view size, std::FILE* out) {
	const auto within = SizeOf(size);
	if (!within) {
		std::fprintf(stderr, "%.*s: no size\n", static_cast<int>(size.size()), size.data());
		return 2;
	}
	const auto   own = Common::AppFile(Common::File::IsDirectoryExisting(game) ? game : Common::MakeArchivePath(game), file);
	std::string  why;
	SmallPicture made;
	bool         is = false;
	if (Common::File from; !Common::File::IsFileExisting(own) || !from.Open(own, Common::File::Mode::Read)) {
		why = "cannot be opened";
	} else {
		is = MakeSmall(
		    [&from](uint8_t* into, size_t most) {
			    uint32_t got = 0;
			    from.Read(into, static_cast<uint32_t>(most), &got);
			    return size_t {got};
		    },
		    *within, Is::Picture, false, std::numeric_limits<size_t>::max(), made, why);
		from.Close();
	}
	if (is && (std::fwrite(made.bytes.data(), 1, made.bytes.size(), out) != made.bytes.size() || std::fflush(out) != 0)) {
		why = "cannot be written";
		is  = false;
	}
	if (!is) {
		std::fprintf(stderr, "%s: %s\n", Common::PathToString(own).c_str(), why.c_str());
	}
	return is ? 0 : 1;
}

} // namespace Libs::LinkService
