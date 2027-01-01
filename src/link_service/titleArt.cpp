#include "link_service/titleArt.h"

#include "common/appOverlay.h"
#include "common/archive.h"
#include "common/file.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <malloc.h>
#include <memory>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace Libs::LinkService {

namespace fs = std::filesystem;
using KytyLink::ArtKind;
using KytyLink::ArtLack;
using KytyLink::ArtSize;

namespace {

// By ArtKind less 1. The third is what a PS5 draws over the second, and over the fourth while the title starts: its name in many.
constexpr auto NAMES = std::to_array<const char*>({"sce_sys/icon0", "sce_sys/pic0", "sce_sys/pic2", "sce_sys/pic1"});
static_assert(NAMES.size() == KytyLink::ART_KINDS);
constexpr auto ENDINGS = std::to_array<const char*>({".png", ".dds"}); // the first one that is there counts; many titles have some only as the second
constexpr size_t LAYER = static_cast<size_t>(ArtKind::Logo) - 1;

struct Root {
	fs::path host; // what lies on the disk: the folder or the archive
	fs::path at;   // where its files are, in either
	bool     archive = false;
};
Root RootOf(const ListedTitle& title) {
	std::error_code ignored;
	const bool      archive = !fs::is_directory(title.path, ignored);
	return {title.path, archive ? Common::MakeArchivePath(title.path) : title.path, archive};
}

struct OwnFile {
	fs::path file; // empty: there is none
	size_t   ending = 0;
	bool     over   = false; // it is not the title's own, but lies over its files
};
// As the title would see its files: what lies over them is among them, so a PNG of its own goes before a DDS from there.
OwnFile OwnFileOf(const Root& root, const ListedTitle& title, size_t index) {
	const auto over = Common::AppOverlaySwitch() != 0 ? Common::AppOverlayDir(root.at, title.id.data()) : fs::path();
	for (size_t ending = 0; ending < ENDINGS.size(); ending++) {
		const auto name = std::string(NAMES[index]) + ENDINGS[ending];
		if (auto file = Common::AppOverlayFile(over, name); !file.empty()) {
			return {std::move(file), ending, true};
		}
		if (auto file = root.at / name; Common::File::IsFileExisting(file)) {
			return {std::move(file), ending, false};
		}
	}
	return {};
}

// `mark`: of the file, or of the archive that it is in, which is the same for all that is in there. So which file it is has to be in it as well; and that a layer is sent whole, for before that
// (2026-12-30) it was cut out, and those copies are of no use to an app.
uint64_t StampOf(uint64_t mark, size_t index, size_t ending) {
	return Mixed(mark, (index + 1) | ending << 8u | (index == LAYER ? 1u << 16u : 0u)) | 1u;
}

std::string Start(const KytyLink::TitleId& id, ArtKind kind, ArtSize size, uint64_t stamp) {
	std::array<char, 17> digits {};
	(void)std::snprintf(digits.data(), digits.size(), "%016llx", static_cast<unsigned long long>(stamp));
	return std::string(id.data()) + "." + std::to_string(static_cast<int>(kind)) + "." + (size == ArtSize::Small ? "s." : "l.") + digits.data() + ".";
}

bool WriteWhole(const fs::path& file, std::span<const uint8_t> bytes) {
	const fs::path made = file.string() + ".new";
	const int      fd   = open(made.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	size_t         done = 0;
	while (fd >= 0 && done < bytes.size()) {
		const ssize_t put = write(fd, bytes.data() + done, bytes.size() - done);
		if (put <= 0 && errno != EINTR) {
			break;
		}
		done += static_cast<size_t>(std::max<ssize_t>(put, 0));
	}
	const bool ok = fd >= 0 && close(fd) == 0 && done == bytes.size() && rename(made.c_str(), file.c_str()) == 0;
	if (!ok) {
		(void)unlink(made.c_str());
	}
	return ok;
}

} // namespace

std::array<uint64_t, KytyLink::ART_KINDS> TitleArt::Stamps(const ListedTitle& title) {
	std::array<uint64_t, KytyLink::ART_KINDS> stamps {};
	const auto     root = RootOf(title);
	const auto     over = Common::AppOverlaySwitch() != 0 ? Common::AppOverlayDir(root.at, title.id.data()) / "sce_sys" : fs::path();
	const uint64_t mark = Mixed(MarkOfFile(root.archive ? root.host : root.at / "sce_sys"), over.empty() ? 0 : MarkOfFile(over));
	const auto     path = title.path.string();
	if (const auto it = m_known.find(path); it != m_known.end() && it->second.mark == mark) {
		return it->second.stamps;
	}
	std::shared_ptr<Common::ArchiveReader> open; // (kept meanwhile: its index is read once)
	if (root.archive) {
		open = Common::OpenArchive(root.host);
	}
	for (size_t i = 0; i < stamps.size(); i++) {
		if (const auto own = OwnFileOf(root, title, i); !own.file.empty()) {
			stamps[i] = StampOf(MarkOfFile(root.archive && !own.over ? root.host : own.file), i, own.ending);
		}
	}
	if (m_known.size() >= 2 * KytyLink::MOST_TITLES) { // (paths of lists that were before)
		m_known.clear();
	}
	m_known[path] = {mark, stamps};
	return stamps;
}

// `none`: it is known that there is nothing to show.
bool TitleArt::Find(const std::string& start, bool jpeg, KytyLink::TitlesHere::ArtCopy& copy, bool& none) const {
	std::error_code error;
	for (fs::directory_iterator it(m_folder, error), end; !error && it != end; it.increment(error)) {
		const auto name = it->path().filename().string();
		if (!name.starts_with(start) || name.ends_with(".new")) {
			continue;
		}
		const std::string_view rest = std::string_view(name).substr(start.size());
		if (rest == "none") {
			none = true;
			return false;
		}
		const char* const last  = rest.data() + rest.size();
		auto              width = std::from_chars(rest.data(), last, copy.width);
		if (width.ec != std::errc {} || width.ptr == last || *width.ptr != 'x') {
			continue;
		}
		const auto height = std::from_chars(width.ptr + 1, last, copy.height);
		const std::string_view kind(height.ptr, static_cast<size_t>(last - height.ptr));
		if (height.ec != std::errc {} || (kind != ".png" && (kind != ".jpg" || !jpeg))) {
			continue;
		}
		copy.coding = kind == ".png" ? KytyLink::ArtCoding::Png : KytyLink::ArtCoding::Jpeg;
		copy.file   = it->path();
		(void)utimensat(AT_FDCWD, copy.file.c_str(), nullptr, 0); // (it was asked for now)
		return true;
	}
	return false;
}

void TitleArt::MakeRoom(uint64_t bytes) const {
	struct Copy {
		fs::path           file;
		uint64_t           size = 0;
		fs::file_time_type asked;
	};
	std::vector<Copy> all;
	uint64_t          kept = 0;
	std::error_code   error, ignored;
	for (fs::directory_iterator it(m_folder, error), end; !error && it != end; it.increment(error)) {
		if (it->is_regular_file(ignored)) {
			all.push_back({it->path(), it->file_size(ignored), it->last_write_time(ignored)});
			kept += all.back().size;
		}
	}
	std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.asked < b.asked; });
	for (auto it = all.begin(); it != all.end() && kept + bytes > m_most; ++it) {
		if (fs::remove(it->file, ignored)) {
			kept -= it->size;
		}
	}
}

ArtLack TitleArt::Get(const ListedTitle& title, ArtKind kind, ArtSize size, bool jpeg, bool title_runs, KytyLink::TitlesHere::ArtCopy& copy, std::string& why) {
	const auto index = static_cast<size_t>(kind) - 1;
	if (index >= NAMES.size()) {
		return ArtLack::NoArt;
	}
	const auto make = [&](PictureSize within, SmallPicture& made, std::string& lacks) {
		const auto   own = OwnFileOf(RootOf(title), title, index).file;
		Common::File file;
		bool         is = false;
		if (own.empty() || !file.Open(own, Common::File::Mode::Read)) {
			lacks = own.string() + " cannot be opened";
			return Made::Later;
		}
		if (file.Size() > MOST_PICTURE_BYTES) {
			lacks = "too many bytes";
		} else {
			is = MakeSmall(
			    [&file](uint8_t* into, size_t most) {
				    uint32_t got = 0;
				    file.Read(into, static_cast<uint32_t>(most), &got);
				    return size_t {got};
			    },
			    within, index == LAYER ? Is::Layer : Is::Picture, jpeg, KytyLink::MOST_ART_BYTES, made, lacks);
		}
		file.Close();
		if (!lacks.empty()) {
			lacks = own.string() + " is not shown: " + lacks;
		}
		return is ? Made::Yes : Made::None;
	};
	return Copy(title.id, kind, size, jpeg, title_runs, Stamps(title)[index], make, copy, why);
}

ArtLack TitleArt::Copy(const KytyLink::TitleId& id, ArtKind kind, ArtSize size, bool jpeg, bool title_runs, uint64_t stamp, const Making& make, KytyLink::TitlesHere::ArtCopy& copy, std::string& why) {
	if (stamp == 0) {
		return ArtLack::NoArt;
	}
	size             = size == ArtSize::Small ? size : ArtSize::Large;
	copy.stamp       = stamp;
	const auto start = Start(id, kind, size, stamp);
	bool       none  = false;
	if (Find(start, jpeg, copy, none)) {
		return ArtLack::Comes;
	}
	if (none) {
		return ArtLack::NoArt;
	}
	if (title_runs) {
		return ArtLack::ArtLater;
	}
	const PictureSize within = kind == ArtKind::Icon ? (size == ArtSize::Small ? PictureSize {256, 256} : PictureSize {512, 512})
	                                                 : (size == ArtSize::Small ? PictureSize {1280, 720} : PictureSize {1920, 1080});
	SmallPicture      made;
	const Made        how = make(within, made, why);
	if (how == Made::Later) {
		return ArtLack::ArtLater;
	}
	const bool is = how == Made::Yes;
	(void)malloc_trim(0); // (some 70 MB of it were needed for this moment)
	std::error_code error;
	fs::create_directories(m_folder, error);
	// Copies of what this picture was before go, and those of the same one in the other coding stay.
	const auto before = start.substr(0, start.size() - 17);
	for (fs::directory_iterator it(m_folder, error), end; !error && it != end; it.increment(error)) {
		const auto name = it->path().filename().string();
		if (std::error_code ignored; name.starts_with(before) && !name.starts_with(start)) {
			fs::remove(it->path(), ignored);
		}
	}
	MakeRoom(made.bytes.size());
	const auto file = m_folder / (start + (is ? std::to_string(made.size.width) + "x" + std::to_string(made.size.height) + (made.jpeg ? ".jpg" : ".png") : std::string("none")));
	if (!WriteWhole(file, made.bytes)) {
		why = file.string() + " cannot be written: " + std::strerror(errno);
		return is ? ArtLack::ArtLater : ArtLack::NoArt;
	}
	if (!is) {
		return ArtLack::NoArt;
	}
	copy.coding = made.jpeg ? KytyLink::ArtCoding::Jpeg : KytyLink::ArtCoding::Png;
	copy.width  = made.size.width;
	copy.height = made.size.height;
	copy.file   = file;
	return ArtLack::Comes;
}

} // namespace Libs::LinkService
