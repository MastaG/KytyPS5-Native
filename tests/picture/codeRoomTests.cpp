// loader/codeRoom: who has the room behind a title's code, and how Kyty's three changes share it on the code of both shipped versions.
#include "loader/codeRoom.h"

#include "graphics/picture/titles/profileReader.h"
#include "loader/fadePattern.h"
#include "loader/noiseOrder.h"
#include "loader/taaJitterOrder.h"
#include "picture/check.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <functional>
#include <set>
#include <sys/mman.h>
#include <vector>

using namespace Loader;
using Pieces = CodeRoom::Pieces;

namespace {
constexpr uint32_t kPage = CodeRoom::kPage;

struct Room { // behind a code of `bytes`, up to `end`
	Room(uint64_t bytes, uint64_t end): image(end), title {.text = image.data(), .bytes = bytes, .spare = end - bytes, .room = &room, .image = end} {}
	std::vector<uint8_t> image;
	CodeRoom             room;
	LoadedCode           title;
};

// An executable whose code ends where the version's does, with the bytes there that the profile's entries name, and the table of the pattern.
class Title {
public:
	Title(const Picture::Facts::Taa& taa, uint64_t bytes): bytes_(bytes), image_(uint64_t {std::max(taa.fade_pattern->indexes[0], taa.fade_pattern->indexes[1])} + kPage) {
		const auto map = [this] { return static_cast<uint8_t*>(::mmap(nullptr, image_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0)); };
		text = map(), file_ = map();
		CHECK(text != MAP_FAILED && file_ != MAP_FAILED);
		const auto put = [this](uint32_t at, const void* from, size_t n) { std::memcpy(text + at, from, n), std::memcpy(file_ + at, from, n); };
		for (const auto& patch: {taa.jitter_order->code, taa.jitter_order->places->code, taa.noise_step->at, taa.fade_pattern->frame}) put(patch.rva, patch.from, patch.len);
		for (const uint32_t at: taa.fade_pattern->reads) {
			const uint8_t  lea[] = {0x48, 0x8d, 0x05};
			const uint32_t way   = taa.fade_pattern->table - (at + 7);
			put(at, lea, 3), put(at + 3, &way, 4), put(at + 7, taa.fade_pattern->after_read.from, taa.fade_pattern->after_read.len);
		}
		uint16_t table[FadePattern::Pattern::kLevels];
		for (uint32_t i = 0; i < std::size(table); i++) table[i] = static_cast<uint16_t>(i < 6 ? 0 : i < 13 ? 0x000f : i < 19 ? 0xf00f : i < 26 ? 0xf0ff : 0xffff);
		put(taa.fade_pattern->table, table, sizeof(table));
	}
	~Title() { ::munmap(text, image_), ::munmap(file_, image_); }
	Title(const Title&)            = delete;
	Title& operator=(const Title&) = delete;

	LoadedCode Code() {
		return {.text      = text,
		        .bytes     = bytes_,
		        .spare     = 0x4000 - bytes_ % 0x4000,
		        .room      = &room,
		        .image     = image_,
		        .read_file = [this](uint32_t at, uint8_t* to, uint32_t n) { std::memcpy(to, file_ + at, n); },
		        .flush     = [this](uint32_t at, uint32_t n) {
                    for (uint32_t page = at / kPage; page <= (at + n - 1) / kPage; page++) code_pages.insert(page);
                    if (at >= bytes_) pieces++;
                    return true;
                }};
	}
	[[nodiscard]] std::vector<uint8_t> Behind() const { return {text + bytes_, text + bytes_ + 0x4000 - bytes_ % 0x4000}; }
	[[nodiscard]] uint64_t             Bytes() const { return bytes_; }

	uint8_t*           text = nullptr;
	CodeRoom           room;
	std::set<uint32_t> code_pages; // where something is run
	int                pieces = 0; // of code, behind the title's

private:
	uint64_t bytes_, image_;
	uint8_t* file_ = nullptr;
};
} // namespace

PICTURE_TEST(CodeRoomHasOneOwner) {
	Room players(100, 0x4000);
	CHECK(players.room.TakeForPlayer() && players.room.TakeForPlayer() && players.room.Players());
	CHECK(!players.room.Take(players.title, 64, 0) && std::strcmp(players.room.WhyNot(), "a patch of the player's uses the room behind its code") == 0);

	Room says(100, 0x4000); // a patch that uses only what it writes: from its page on, and code and data of Kyty's come before that
	CHECK(says.room.TakeForPlayer(0x3e00) && !says.room.Players() && says.room.TakeForPlayer(0x3f00));
	const auto before = says.room.Take(says.title, 64, 64);
	CHECK(before && before->code == 128 && before->data == 0x3000 - 64 && says.room.TakeForPlayer(0x3e00) && !says.room.TakeForPlayer(0x2e00));
	CHECK(!says.room.Take(says.title, 0x3000, 0) && std::strcmp(says.room.WhyNot(), "a patch of the player's uses the room behind its code") == 0);

	Room kytys(100, 0x4000);
	CHECK(kytys.room.Take(kytys.title, 64, 0) && !kytys.room.TakeForPlayer() && !kytys.room.Players() && kytys.room.Take(kytys.title, 64, 64));
	CHECK(kytys.room.TakeForPlayer(0x3000) && !kytys.room.TakeForPlayer(0x2fff) && !kytys.room.Players() && kytys.room.KytysAt(0x2fff) && !kytys.room.KytysAt(0x3000)); // the last page is a patch's

	Room too_small(100, 0x4000); // what does not fit has taken nothing
	CHECK(!too_small.room.Take(too_small.title, 0x4000, 0) && std::strcmp(too_small.room.WhyNot(), "there is no room behind its code") == 0 && too_small.room.TakeForPlayer());
}

// A block of Kyty's own behind the executable: its changes are in there whatever the player's patches do with the room, which stays theirs, whoever comes first.
PICTURE_TEST(CodeRoomOfKytysOwn) {
	for (const bool player_first: {false, true}) {
		Room r(100, 0x9000);
		r.title.spare = 0x4000 - 100; // (the executable ends there)
		r.room.GiveOwn(0x5000, 0x9000);
		const auto player = [&] {
			CHECK(r.room.TakeForPlayer() && r.room.Players() && r.room.TakeForPlayer(0x200));
			std::fill(r.image.begin() + 100, r.image.begin() + 0x4000, uint8_t {0xcc});
		};
		if (player_first) player();
		const auto one = r.room.Take(r.title, 100, 200), two = r.room.Take(r.title, 64, 0);
		CHECK(one && one->code == 0x5000 && one->data == 0x9000 - 256 && two && two->code == 0x5000 + 128);
		CHECK(!r.room.Kytys() && !r.room.KytysAt(0x200) && !r.room.KytysAt(0x5000));
		if (!player_first) player();
		CHECK(r.room.Take(r.title, 64, 64)->code == 0x5000 + 192);
		CHECK(!r.room.Take(r.title, 0x4000, 0) && std::strcmp(r.room.WhyNot(), "there is no room behind its code") == 0);
		r.room.GiveOwn(0x200, 0x300); // (too late: what is taken stays)
		CHECK(r.room.Take(r.title, 64, 0)->code == 0x5000 + 256);
	}
	Room far(100, 0x4000);
	far.room.GiveOwn(0x7fffc000, 0x80000000ull), far.room.GiveOwn(0x3000, 0x3000); // no jump goes there; nothing
	CHECK(far.room.Take(far.title, 64, 0)->code == 128 && far.room.Kytys());
}

// Code from the front, data from the back, and no page has both.
PICTURE_TEST(CodeRoomKeepsDataFromCode) {
	const auto is = [](const std::optional<Pieces>& p, uint32_t code, uint32_t data) { return p && p->code == code && p->data == data; };
	Room       r(100, 0x4000);
	CHECK(is(r.room.Take(r.title, 100, 200), 128, 0x3000 - 256) && is(r.room.Take(r.title, 64, 0), 256, 0) && is(r.room.Take(r.title, 64, 10), 320, 0x3000 - 320));
	r.image[256 + 64] = 1; // (its own code: only what is still free has to be zero)
	CHECK(!r.room.Take(r.title, 0x2000 - 384 + 1, 0) && !r.room.Take(r.title, 64, 0x2000 - 319)); // the page of the data, and that of the title's code
	r.image[320] = 1, r.image[256 + 64] = 0;
	CHECK(is(r.room.Take(r.title, 64, 0x1000 - 320), 384, 0x2000) && !r.room.Take(r.title, 0x2000, 0) && is(r.room.Take(r.title, 0x2000 - 448, 0), 448, 0));
	for (const uint32_t at: {101u, 0x1800u, 0x2fffu}) { // something is there
		Room used(100, 0x4000);
		used.image[at] = 1;
		CHECK(!used.room.Take(used.title, 64, 64));
	}
	Room one_page(100, 0x1000);
	CHECK(!one_page.room.Take(one_page.title, 64, 64) && one_page.room.Take(one_page.title, 64, 0));
	CHECK(!CodeRoom().Take({}, 64, 0));
}

// All three on each shipped version, whichever comes first, in the room that it has; what is written while the title runs is in no page with code. The shipped patch
// fits beside them. In a room that is another's already all three leave everything as it was.
PICTURE_TEST(CodeRoomOfTheShippedTitles) {
	int versions = 0;
	for (const auto& [name, bytes]: {std::pair {"PPSA38500-01.002.001-4a8b2d1dc72d.json", 0x8f692dcu}, {"PPSA38500-01.003.001-a8a89fac5b24.json", 0x8ec92ccu}}) {
		const auto profile = Picture::Titles::LoadProfile((std::filesystem::path(KYTY_TITLE_PROFILES) / name).string());
		CHECK(profile.taa && profile.taa->jitter_order && profile.taa->jitter_order->places && profile.taa->fade_pattern && profile.taa->noise_step);
		const auto& taa = *profile.taa;
		int         turn[] = {0, 1, 2};
		const std::vector<uint8_t> players(170, 0xcc); // as beta/patches/own/PPSA38500.xml has it there: in the last page, at 0xe00
		const uint32_t             players_at = (bytes / 0x4000 + 1) * 0x4000 - 0x200;
		for (const bool beside: {false, true}) do {
			Title                    title(taa, bytes);
			if (beside) {
				CHECK(title.room.TakeForPlayer(players_at));
				std::copy(players.begin(), players.end(), title.text + players_at);
			}
			TaaJitterOrder::Round    round;
			FadePattern::Follower    fade;
			NoiseOrder::Follower     noise;
			const std::function<bool()> changes[] = {
			    [&] { auto r = TaaJitterOrder::Apply(taa.jitter_order, {}, title.Code()); return round = r.round, r.outcome == TaaJitterOrder::Outcome::Written; },
			    [&] { auto r = FadePattern::Apply(taa.fade_pattern, true, title.Code()); return fade = r.follower, r.outcome == FadePattern::Outcome::Written; },
			    [&] { auto r = NoiseOrder::Apply(taa.noise_step, true, title.Code()); return noise = r.follower, r.outcome == NoiseOrder::Outcome::Written; }};
			for (const int i: turn) CHECK(changes[i]());
			CHECK(title.pieces == 3 && title.room.Kytys());
			const auto before = title.Behind();
			CHECK(!round.Set({.frames = 32, .spread = true}, "").empty() && !fade.Follow(true).empty() && !noise.Follow(true, true).empty());
			const auto after = title.Behind();
			int        written = 0;
			for (size_t i = 0; i < after.size(); i++) {
				if (after[i] == before[i]) continue;
				written++;
				CHECK(!title.code_pages.contains(static_cast<uint32_t>((title.Bytes() + i) / kPage)) && (title.Bytes() + i) / kPage != title.Bytes() / kPage);
			}
			CHECK(written >= 3 && title.room.TakeForPlayer(players_at) && !title.room.TakeForPlayer()); // (the shipped patch fits behind them)
			CHECK(!beside || (std::equal(players.begin(), players.end(), title.text + players_at) && *title.code_pages.rbegin() < players_at / kPage));
			versions++;
		} while (std::next_permutation(turn, turn + 3));

		Title player(taa, bytes);
		CHECK(player.room.TakeForPlayer());
		CHECK(TaaJitterOrder::Apply(taa.jitter_order, {}, player.Code()).outcome == TaaJitterOrder::Outcome::Own && FadePattern::Apply(taa.fade_pattern, true, player.Code()).outcome == FadePattern::Outcome::Own &&
		      NoiseOrder::Apply(taa.noise_step, true, player.Code()).outcome == NoiseOrder::Outcome::Own && player.code_pages.empty());
		// With a block of Kyty's own all three are there beside patches that have every byte of the room.
		Title both(taa, bytes);
		const auto end = static_cast<uint32_t>(both.Code().image / 0x4000 * 0x4000);
		both.room.GiveOwn(end - 0x4000, end);
		CHECK(both.room.TakeForPlayer());
		std::memset(both.text + bytes, 0xcc, both.Behind().size());
		const auto theirs = both.Behind();
		CHECK(TaaJitterOrder::Apply(taa.jitter_order, {}, both.Code()).outcome == TaaJitterOrder::Outcome::Written && FadePattern::Apply(taa.fade_pattern, true, both.Code()).outcome == FadePattern::Outcome::Written &&
		      NoiseOrder::Apply(taa.noise_step, true, both.Code()).outcome == NoiseOrder::Outcome::Written && both.pieces == 3 && both.Behind() == theirs && both.room.TakeForPlayer());
	}
	CHECK(versions == 24);
}
