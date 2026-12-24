// The search for a display buffer's writer on made-up passes: what it names, what it says when it finds nothing, and that it stays within its bounds.
#include "graphics/picture/gpu/codeCreated.h"
#include "graphics/picture/ledger/writerSearch.h"
#include "picture/check.h"
#include "picture/guideWorld.h"
#include "picture/images.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace Picture;
using namespace PictureTests;
using Kind = WriterSearch::Kind;

namespace {
constexpr uint64_t kDisplay = 0x1125f00000, kOther = 0x1127ee0000, kBytes = 0x1fe0000;
constexpr uint64_t kTable = 0x1000000, kInner = 0x700000000, kShader = 0x4000, kSecond = 0x90000000; // (kSecond: another mapping of kDisplay, and of what lies behind it)

struct Game { // guest memory in blocks, shaders by address, and what is mapped where
	std::map<uint64_t, std::vector<uint32_t>> memory;
	std::map<uint64_t, ShaderStores>          shaders;
	uint32_t                                  reads = 0, places = 0;
};
Game* g_game;
size_t ReadGame(uint64_t va, void* dst, size_t n) {
	g_game->reads++;
	for (const auto& [at, words]: g_game->memory) {
		if (va < at || va + n > at + words.size() * 4) continue;
		std::memcpy(dst, reinterpret_cast<const uint8_t*>(words.data()) + (va - at), n);
		return n;
	}
	return 0;
}
bool StoresGame(uint64_t shader, ShaderStores* out) {
	const auto it = g_game->shaders.find(shader);
	if (it == g_game->shaders.end()) return false;
	*out = it->second;
	return true;
}
WriterSearch::Place PlaceGame(uint64_t va) {
	g_game->places++;
	if (va >= kDisplay && va < kDisplay + kBytes) return {true, 0x5000000 + (va - kDisplay)};
	if (va >= kSecond && va < kSecond + kBytes + 0x100000) return {true, 0x5000000 + (va - kSecond)};
	if (va >= kOther && va < kOther + kBytes) return {true, std::nullopt}; // (memory without a backing of its own)
	return {va < 0xf0000000, va + 0x100000000000};
}
ShaderStores Stores(uint64_t hash, std::vector<DescriptorPath> through, uint32_t unknown = 0, uint32_t raw = 0) {
	return {.hash = hash, .images = static_cast<uint32_t>(through.size()) + unknown, .buffers = 0, .raw = raw, .unknown = unknown, .through = std::move(through)};
}
struct World {
	KeepLog      log;
	Game         game;
	WriterSearch search {{.read = ReadGame, .stores = StoresGame, .place = PlaceGame}};
	World() {
		g_game = &game;
		game.memory[kTable].assign(256, 0);
		game.shaders[kShader] = Stores(0xabc, {{.ud = 12, .depth = 1, .off = {288, 0}}});
	}
	bool Flip(bool seen) {
		const bool begins = search.Flip(seen);
		if (begins) search.Begin({{kDisplay, kBytes}, {kOther, kBytes}});
		return begins;
	}
	void UntilItLooks() {
		for (uint32_t i = 0; i < WriterSearch::kPatience; i++) Flip(false);
		CHECK(search.Looks());
	}
	void UntilItEnds() {
		for (uint32_t i = 0; i < WriterSearch::kFlips; i++) Flip(false);
		CHECK(!search.Looks());
	}
	void Pass(uint64_t shader = kShader, uint64_t table = kTable, Kind kind = Kind::Dispatch, bool graphics = true) {
		uint32_t ud[16] {};
		ud[12] = static_cast<uint32_t>(table);
		ud[13] = static_cast<uint32_t>(table >> 32u);
		search.Look({.kind = kind, .graphics = graphics, .shader = shader, .ud = ud, .count = 16});
	}
	void Put(uint64_t block, uint32_t byte, const Gpu::Texture& t) { std::memcpy(game.memory[block].data() + byte / 4, t.fields, 32); }
	static std::string Lines(const char* event) {
		std::string all;
		for (const auto& line: g_lines) {
			if (line.find(std::string("\"") + event + "\"") != std::string::npos) all += line + "\n";
		}
		return all;
	}
};
bool Has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }
} // namespace

PICTURE_TEST(WriterSearchWaits) { // for many flips in a row, for a few flips, a few times
	World w;
	for (int round = 0; round < 3; round++) {
		for (uint32_t i = 0; i + 1 < WriterSearch::kPatience; i++) CHECK(!w.Flip(false));
		CHECK(!w.Flip(true));
	}
	for (uint32_t look = 0; look < WriterSearch::kLooks; look++) w.UntilItLooks(), w.UntilItEnds();
	for (uint32_t i = 0; i < 4 * WriterSearch::kPatience; i++) CHECK(!w.Flip(false));
	const uint32_t places = w.game.places;
	w.Pass();
	w.search.Copy(true, kDisplay, kDisplay + 4);
	CHECK(w.game.reads == 0 && w.game.places == places && World::Lines("frame_ledger_writer").empty()); // nothing is looked at outside a look
}

PICTURE_TEST(WriterSearchNamesTheStore) {
	World w;
	w.Put(kTable, 0, Image(3840, 2160, 50, kDisplay)); // (the pass reads this one)
	w.UntilItLooks();
	w.Put(kTable, 288, Image(3840, 2160, 50, 0x80000000));
	w.Pass();
	w.Put(kTable, 288, Image(2560, 1440, 50, kDisplay + 0x100));
	w.Pass(), w.Pass();
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"pass\":\"dispatch\",\"ring\":\"graphics\",\"hash\":\"0xabc\",\"at\":[12,288],\"is\":\"image\",\"base\":\"0x1125f00100\",\"size\":[2560,1440],\"format\":50,"
	             "\"display\":\"0x1125f00000\",\"second_mapping\":0,\"times\":2"));
	CHECK(!Has(s, "0x80000000") && Has(World::Lines("frame_ledger_writers"), "\"found\":1,\"dropped\":0,\"passes\":3,\"storing\":3,\"unknown\":0,"));
}

PICTURE_TEST(WriterSearchForgetsReplacedCode) { // the game loads another shader to an address that is known, between two looks or in one
	World w;
	w.Put(kTable, 160, Image(2560, 1440, 50, kDisplay));
	w.UntilItLooks();
	w.Pass();
	CHECK(w.game.reads != 0);
	w.UntilItEnds();
	CHECK(World::Lines("frame_ledger_writer").empty());
	w.UntilItLooks();
	w.Pass(); // (known from the look before)
	w.game.shaders[kShader] = Stores(0xdef, {{.ud = 12, .depth = 1, .off = {160, 0}}});
	Gpu::CodeCreated(kShader);
	w.Pass();
	w.UntilItEnds();
	CHECK(Has(World::Lines("frame_ledger_writer"), "\"hash\":\"0xdef\",\"at\":[12,160]"));
}

PICTURE_TEST(WriterSearchSecondMapping) { // the same memory under another address: a store, a draw's target, a large copy
	World w;
	w.Put(kTable, 288, Image(3840, 2160, 50, kSecond));
	const uint64_t targets[8] = {0, kSecond + 0x1000, 0x80000000};
	const uint32_t ud[32] {};
	w.UntilItLooks();
	w.Pass(kShader, kTable, Kind::Dispatch, false);
	w.search.Look({.kind = Kind::Draw, .ud = ud, .count = 32, .targets = targets});
	w.search.Copy(true, kSecond - 0x1000, kSecond + 0x10000), w.search.Copy(true, kSecond, kSecond + 64), w.search.Copy(true, kSecond + kBytes, kSecond + kBytes + 0x10000);
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"ring\":\"compute\",\"hash\":\"0xabc\",\"at\":[12,288],\"is\":\"image\",\"base\":\"0x90000000\"") && Has(s, "\"is\":\"target\",\"base\":\"0x90001000\""));
	CHECK(!Has(s, "\"second_mapping\":0") && !Has(s, "\"pass\":\"copy\"")); // (that copy begins before it: only the first byte is looked up)
	CHECK(Has(World::Lines("frame_ledger_writers"), "\"displays\":[[\"0x1125f00000\",33423360,\"0x5000000\"],[\"0x1127ee0000\",33423360,null]]"));
}

PICTURE_TEST(WriterSearchElsewhere) { // descriptors in the registers and behind a second pointer, and a buffer's; not one that lies beside the display buffer
	World w;
	w.game.shaders[kShader] = Stores(0xabc, {{.ud = 4}, {.ud = 12, .depth = 2, .off = {16, 64}}, {.ud = 12, .depth = 1, .off = {160, 0}}, {.ud = 12, .depth = 1, .off = {512, 0}}});
	w.game.memory[kInner].assign(64, 0);
	w.Put(kInner, 64, Image(3840, 2160, 50, kDisplay));
	w.game.memory[kTable][5]   = static_cast<uint32_t>(kInner >> 32u);
	const uint32_t buffer[4] = {static_cast<uint32_t>(kDisplay), static_cast<uint32_t>(kDisplay >> 32u) | (4u << 16u), 100, 0x24fac};
	std::memcpy(w.game.memory[kTable].data() + 40, buffer, 16);
	w.Put(kTable, 512, Image(3840, 2160, 50, kOther + kBytes));
	uint32_t ud[16] {};
	std::memcpy(ud + 4, Image(3840, 2160, 50, kOther).fields, 32);
	ud[12] = static_cast<uint32_t>(kTable);
	w.UntilItLooks();
	w.search.Look({.shader = kShader, .ud = ud, .count = 16});
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"at\":[4],\"is\":\"image\",\"base\":\"0x1127ee0000\"") && Has(s, "\"at\":[12,16,64],\"is\":\"image\"") && Has(s, "\"at\":[12,160],\"is\":\"buffer\""));
	CHECK(!Has(s, "[12,512]"));
}

PICTURE_TEST(WriterSearchListsTheLargeStores) { // found or not: where the last large images went, in the order they came last
	World w;
	w.game.shaders[0x5000] = Stores(0xdef, {{.ud = 12, .depth = 1, .off = {0, 0}}, {.ud = 12, .depth = 1, .off = {64, 0}}});
	w.Put(kTable, 0, Image(2560, 1440, 71, 0x80000000)), w.Put(kTable, 64, Image(1279, 720, 71, 0x81000000)); // (one is small)
	w.Put(kTable, 288, Image(1280, 720, 50, 0x82000000));
	w.UntilItLooks();
	w.Pass(0x5000), w.Pass(), w.Pass(0x5000);
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_store");
	const auto a = s.find("\"hash\":\"0xabc\",\"at\":[12,288],\"is\":\"image\",\"base\":\"0x82000000\",\"size\":[1280,720],\"format\":50,\"backing\":\"0x100082000000\",\"times\":1");
	const auto d = s.find("\"hash\":\"0xdef\",\"at\":[12,0],\"is\":\"image\",\"base\":\"0x80000000\",\"size\":[2560,1440],\"format\":71,\"backing\":\"0x100080000000\",\"times\":2");
	CHECK(a != std::string::npos && d != std::string::npos && a < d && !Has(s, "0x81000000") && World::Lines("frame_ledger_writer").empty());
	w.UntilItLooks();
	for (uint32_t i = 0; i < 40; i++) w.Put(kTable, 288, Image(1280, 720, 50, 0xa0000000 + 0x100000 * i)), w.Pass();
	const size_t before = g_lines.size();
	w.UntilItEnds();
	CHECK(g_lines.size() - before == WriterSearch::kStores + 1 && Has(g_lines[g_lines.size() - 2], "0xa2700000")); // (the last ones stay)
}

PICTURE_TEST(WriterSearchSaysWhyNot) { // a descriptor that could not be read, and a store that has none or none the code shows
	World w;
	w.game.shaders[0x5000] = Stores(0xdef, {}, 0, 2);
	w.game.shaders[0x6000] = Stores(0x123, {}, 1);
	w.game.shaders[0x7000] = {.hash = 0x456, .through = {}};
	w.UntilItLooks();
	w.Pass(0x5000), w.Pass(0x6000), w.Pass(0x7000), w.Pass(0x8000); // by address; origin not shown; stores nothing; code not readable
	w.Pass(kShader, 0), w.Pass(kShader, 0xf8000000), w.Pass(kShader, 0x3000000), w.Pass(kShader, 0x3000000); // no pointer; not mapped; mapped, and not readable now
	w.search.Copy(true, kDisplay - 0x100, kDisplay);
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writers");
	CHECK(Has(s, "\"found\":0,\"dropped\":0,\"passes\":8,\"storing\":6,\"unknown\":1,\"raw\":1,\"unread\":{\"code\":1,\"no_pointer\":1,\"unmapped\":1,\"busy\":2},\"skipped\":0,\"copies\":1"));
	CHECK(Has(s, "\"last_unknown\":[\"0x123\"],\"last_raw\":[\"0xdef\"]"));
}

PICTURE_TEST(WriterSearchSeesCopies) {
	World w;
	w.UntilItLooks();
	w.search.Copy(true, kDisplay - 0x100, kDisplay + 0x100), w.search.Copy(false, kOther + kBytes - 4, kOther + kBytes), w.search.Copy(true, kSecond + 0x100, kSecond + 0x20000);
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"pass\":\"copy\",\"ring\":\"graphics\",\"bytes\":512,\"display\":\"0x1125f00000\",\"second_mapping\":0,\"times\":1"));
	CHECK(Has(s, "\"ring\":\"compute\",\"bytes\":4,\"display\":\"0x1127ee0000\"") && Has(s, "\"bytes\":130816,\"display\":\"0x1125f00000\",\"second_mapping\":1"));
}

PICTURE_TEST(WriterSearchIsBounded) {
	World w;
	w.UntilItLooks();
	for (uint32_t i = 0; i < 4 * WriterSearch::kPerShader; i++) w.Pass();
	CHECK(w.game.reads == WriterSearch::kPerShader);
	for (uint32_t s = 0; s < 300; s++) {
		w.game.shaders[0x100000 + s] = Stores(s + 1, {{.ud = 12, .depth = 1, .off = {288, 0}}});
		for (uint32_t i = 0; i < WriterSearch::kPerShader; i++) w.Pass(0x100000 + s, 0x3000000);
	}
	CHECK(w.game.reads == WriterSearch::kReads);
	w.UntilItEnds();
	CHECK(!Has(World::Lines("frame_ledger_writers"), "\"skipped\":0"));
	w.Put(kTable, 288, Image(3840, 2160, 50, kDisplay));
	w.UntilItLooks(); // (a look has all of it again)
	for (uint32_t s = 0; s < 20; s++) w.Pass(0x100000 + s);
	const uint32_t places = w.game.places;
	for (uint64_t i = 0; i < 2 * WriterSearch::kPlaces; i++) {
		const uint64_t targets[8] = {0x10000000 + 0x100 * i};
		w.search.Look({.kind = Kind::Draw, .targets = targets});
	}
	CHECK(w.game.places - places == WriterSearch::kPlaces);
	w.UntilItEnds();
	CHECK(Has(World::Lines("frame_ledger_writers"), "\"look\":2,\"flips\":4,\"found\":16,\"dropped\":4"));
}
