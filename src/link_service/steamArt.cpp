#include "link_service/steamArt.h"

#include "link_service/titleList.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace Libs::LinkService {

namespace fs = std::filesystem;
using KytyLink::ArtKind;
using Made = TitleArt::Made;

namespace {

constexpr uint64_t    WAY        = 1; // how they are put together: another number when that changes, so that no app keeps what it has
constexpr PictureSize SHAPE      = {16, 9};
constexpr PictureSize LAYER      = {1920, 1080}; // what the name lies on: it stays as large as it is
constexpr uint32_t    SIGN_SHARE = 72;           // of the icon's side, in hundredths

uint64_t Stamp(ArtKind kind, std::initializer_list<const fs::path*> files) {
	uint64_t stamp = Mixed(WAY, static_cast<uint64_t>(kind));
	for (const auto* file: files) {
		std::error_code error;
		if (!fs::is_regular_file(*file, error)) {
			return 0;
		}
		stamp = Mixed(stamp, MarkOfFile(*file));
	}
	return stamp | 1u;
}

bool Read(const fs::path& file, WholePicture& out, std::string& why) {
	std::ifstream in(file, std::ios::binary);
	const bool    is = in && Unpack(
	                          [&in](uint8_t* into, size_t size) {
		                          in.read(reinterpret_cast<char*>(into), static_cast<std::streamsize>(size));
		                          return static_cast<size_t>(in.gcount());
	                          },
	                          out, why);
	if (!is) {
		why = file.string() + " is not shown: " + (why.empty() ? "it cannot be opened" : why);
	}
	return is;
}

// The largest piece of this shape, from the left and as far down as up: Steam's ground is lit from the left.
void Cut(WholePicture& p, PictureSize shape) {
	const PictureSize own = p.size;
	const auto        by  = [](uint32_t side, uint32_t to, uint32_t from) { return std::max<uint32_t>(1, static_cast<uint32_t>(uint64_t {side} * to / from)); };
	p.size                = {std::min(own.width, by(own.height, shape.width, shape.height)), std::min(own.height, by(own.width, shape.height, shape.width))};
	const size_t top = (own.height - p.size.height) / 2, line = size_t {p.size.width} * 4;
	for (size_t y = 0; y < p.size.height; y++) {
		std::memmove(&p.rgba[y * line], &p.rgba[(top + y) * own.width * 4], line);
	}
	p.rgba.resize(line * p.size.height);
}

// Lays the one in the middle of the other, which is no smaller.
void LayOn(WholePicture& under, const WholePicture& over) {
	const size_t left = (under.size.width - over.size.width) / 2, top = (under.size.height - over.size.height) / 2;
	for (size_t y = 0; y < over.size.height; y++) {
		const uint8_t* from = &over.rgba[y * over.size.width * 4];
		uint8_t*       to   = &under.rgba[((top + y) * under.size.width + left) * 4];
		for (size_t x = 0; x < over.size.width; x++, from += 4, to += 4) {
			for (size_t c = 0; c < 3; c++) {
				to[c] = static_cast<uint8_t>((uint32_t {from[3]} * from[c] + (255u - from[3]) * to[c] + 127) / 255);
			}
		}
	}
}

} // namespace

SteamArt::SteamArt(const fs::path& steam)
    : m_ground(steam / "steamui/images/defaultAppHero.jpg"), m_sign(steam / "resource/icon_steam_vr.png"), // (Steam's sign, whatever its name says)
      m_name(steam / "resource/steam_splash_fallback.tga") {}

uint64_t SteamArt::Mark() const {
	return Mixed(Mixed(MarkOfFile(m_ground), MarkOfFile(m_sign)), MarkOfFile(m_name));
}

std::array<uint64_t, KytyLink::ART_KINDS> SteamArt::Stamps() const {
	std::array<uint64_t, KytyLink::ART_KINDS> stamps {};
	const auto                                of = [&stamps](ArtKind kind) -> uint64_t& { return stamps[static_cast<size_t>(kind) - 1]; };
	of(ArtKind::Icon)                            = Stamp(ArtKind::Icon, {&m_ground, &m_sign});
	of(ArtKind::Background)                      = Stamp(ArtKind::Background, {&m_ground});
	of(ArtKind::Logo)                            = Stamp(ArtKind::Logo, {&m_name});
	return stamps; // (without one for the start the app shows the background and the name then)
}

Made SteamArt::Make(ArtKind kind, PictureSize within, bool jpeg, SmallPicture& made, std::string& why) const {
	const auto small = [&](const WholePicture& p, Is what) { return MakeSmall(p, within, what, jpeg, KytyLink::MOST_ART_BYTES, made, why) ? Made::Yes : Made::None; };
	if (kind == ArtKind::Background) {
		WholePicture ground;
		if (!Read(m_ground, ground, why)) {
			return Made::None;
		}
		Cut(ground, SHAPE);
		return small(ground, Is::Picture);
	}
	if (kind == ArtKind::Icon) { // the sign is clear around it, and the app's cards are not: so it lies on the ground, as large as it is
		WholePicture ground, sign;
		if (!Read(m_ground, ground, why) || !Read(m_sign, sign, why)) {
			return Made::None;
		}
		Cut(ground, {1, 1});
		const uint32_t side = std::max(sign.size.width, sign.size.height) * 100 / SIGN_SHARE;
		ground              = Resized(ground, {side, side});
		LayOn(ground, sign);
		return small(ground, Is::Picture);
	}
	if (kind == ArtKind::Logo) {
		WholePicture name;
		if (!Read(m_name, name, why)) {
			return Made::None;
		}
		if (name.size.width > LAYER.width || name.size.height > LAYER.height) {
			why = m_name.string() + " is not shown: it is too large";
			return Made::None;
		}
		WholePicture layer {.size = LAYER, .rgba = std::vector<uint8_t>(size_t {LAYER.width} * LAYER.height * 4)};
		const size_t left = (LAYER.width - name.size.width) / 2, top = (LAYER.height - name.size.height) / 2, line = size_t {name.size.width} * 4;
		for (size_t y = 0; y < name.size.height; y++) {
			std::memcpy(&layer.rgba[((top + y) * LAYER.width + left) * 4], &name.rgba[y * line], line);
		}
		return small(layer, Is::Layer);
	}
	return Made::None;
}

} // namespace Libs::LinkService
