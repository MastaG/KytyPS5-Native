// The search for a display buffer's writer on made-up passes: which are candidates, what is said of them, and that it stays within its bounds.
#include "graphics/picture/ledger/writerSearch.h"
#include "picture/check.h"
#include "picture/images.h"
#include "picture/guideWorld.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace Picture;
using namespace PictureTests;
using Kind = WriterSearch::Kind;

namespace {
constexpr uint64_t kDisplay = 0x1125f00000, kBytes = 0x1fe0000;
constexpr uint64_t kTable = 0x1000000, kInner = 0x2000000, kShader = 0x4000;

struct Game { // guest memory in blocks, and shaders by address
	std::map<uint64_t, std::vector<uint32_t>> memory;
	std::map<uint64_t, ShaderStores>          shaders;
	uint32_t                                  reads = 0;
};
Game* g_game;
size_t ReadGame(uint64_t va, void* dst, size_t n) {
	g_game->reads++;
	const auto it = g_game->memory.find(va);
	if (it == g_game->memory.end() || it->second.size() * 4 < n) return 0;
	std::memcpy(dst, it->second.data(), n);
	return n;
}
bool StoresGame(uint64_t shader, ShaderStores* out) {
	const auto it = g_game->shaders.find(shader);
	if (it == g_game->shaders.end()) return false;
	*out = it->second;
	return true;
}
struct World {
	KeepLog      log;
	Game         game;
	WriterSearch search {{.read = ReadGame, .stores = StoresGame}};
	World() {
		g_game = &game;
		game.memory[kTable].assign(256, 0);
		game.shaders[kShader] = {.hash = 0xabc, .images = 1, .through = {{.ud = 12, .depth = 1, .off = {288, 0}}}};
	}
	bool Flip(bool seen) {
		const bool begins = search.Flip(seen);
		if (begins) search.Begin({{kDisplay, kBytes}});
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
	void Pass(Kind kind = Kind::Dispatch, bool graphics = true, uint64_t shader = kShader, uint64_t table = kTable) {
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
	w.Pass();
	w.search.Copy(true, kDisplay, kDisplay + 4);
	CHECK(w.game.reads == 0 && World::Lines("frame_ledger_writer").empty()); // nothing is looked at outside a look
}

PICTURE_TEST(WriterSearchNamesTheStore) {
	World w;
	w.Put(kTable, 0, Image(2560, 1440, kRgba16f, 0x90000000));
	w.Put(kTable, 288, Image(3840, 2160, 50, kDisplay));
	w.UntilItLooks();
	w.Pass(), w.Pass();
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"pass\":\"dispatch\",\"ring\":\"graphics\",\"hash\":\"0xabc\",\"at\":[12,288],\"stored\":1,\"is\":\"image\",\"base\":\"0x1125f00000\",\"size\":[3840,2160],\"format\":50"));
	CHECK(Has(s, "\"times\":2,\"table\":[[0,2560,1440,71],[288,3840,2160,50]]"));
	CHECK(Has(World::Lines("frame_ledger_writers"), "\"found\":1,\"dropped\":0,\"passes\":2,\"storing\":2,"));
}

PICTURE_TEST(WriterSearchTellsAReader) { // it reaches the display buffer, and stores through another descriptor
	World w;
	w.Put(kTable, 32, Image(3840, 2160, 50, kDisplay));
	w.UntilItLooks();
	w.Pass(Kind::Draw, true), w.Pass(Kind::Dispatch, false);
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"pass\":\"draw\",\"ring\":\"graphics\",\"hash\":\"0xabc\",\"at\":[12,32],\"stored\":0") && Has(s, "\"ring\":\"compute\"") && !Has(s, "\"stored\":1"));
}

PICTURE_TEST(WriterSearchElsewhere) { // in the registers, behind a second pointer, as a buffer; and not one that lies beside the display buffer
	World      w;
	const auto image = Image(3840, 2160, 50, kDisplay + 0x100);
	w.game.shaders[kShader].through = {{.ud = 4}, {.ud = 12, .depth = 2, .off = {16, 64}}};
	w.game.memory[kInner].assign(64, 0);
	w.Put(kInner, 64, image);
	w.game.memory[kTable][4] = static_cast<uint32_t>(kInner);
	w.game.memory[kTable][5] = 0; // (below 4 GiB: not taken for a pointer)
	w.UntilItLooks();
	w.Pass();
	CHECK(w.game.reads == 1);
	const uint64_t high = 0x700000000;
	w.game.memory[high] = w.game.memory[kInner];
	w.game.memory[kTable][4] = 0, w.game.memory[kTable][5] = 7;
	w.Pass();
	uint32_t ud[16] {};
	std::memcpy(ud + 4, image.fields, 32);
	w.search.Look({.shader = kShader, .ud = ud, .count = 16});
	const uint32_t buffer[4] = {static_cast<uint32_t>(kDisplay), static_cast<uint32_t>(kDisplay >> 32u) | (4u << 16u), 100, 0x24fac};
	std::memcpy(w.game.memory[kTable].data() + 40, buffer, 16);
	w.Put(kTable, 512, Image(3840, 2160, 50, kDisplay + kBytes));
	w.Pass();
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"at\":[12,16,64],\"stored\":1") && Has(s, "\"at\":[4],\"stored\":1") && Has(s, "\"at\":[12,160],\"stored\":0,\"is\":\"buffer\""));
	CHECK(!Has(s, "[12,512],\"stored\""));
}

PICTURE_TEST(WriterSearchSaysWhatItCouldNotSee) {
	World w;
	w.game.shaders[0x5000] = {.hash = 0xdef, .raw = 2, .through = {}};
	w.game.shaders[0x6000] = {.hash = 0x123, .through = {}};
	w.UntilItLooks();
	w.Pass(Kind::Dispatch, true, 0x5000), w.Pass(Kind::Dispatch, true, 0x6000), w.Pass(Kind::Dispatch, true, 0x7000); // by address; stores nothing; unreadable
	w.Pass(Kind::Dispatch, true, kShader, 0x3000000);                                                                 // a table that cannot be read
	uint32_t ud[16] {};
	w.search.Look({.kind = Kind::Draw, .shader = 0x6000, .ud = ud, .count = 16, .target = 0xaa00});
	w.search.Copy(true, kDisplay - 0x100, kDisplay);
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writers");
	CHECK(Has(s, "\"found\":0,\"dropped\":0,\"passes\":5,\"storing\":2,\"raw\":1,\"unread\":2,\"copies\":1,\"cut_short\":0"));
	CHECK(Has(s, "\"last_storing\":[\"0xdef\",\"0xabc\"],\"last_targets\":[\"0xaa00\"]"));
}

PICTURE_TEST(WriterSearchSeesCopies) {
	World w;
	w.UntilItLooks();
	w.search.Copy(true, kDisplay - 0x100, kDisplay + 0x100), w.search.Copy(false, kDisplay + kBytes - 4, kDisplay + kBytes);
	w.UntilItEnds();
	const auto s = World::Lines("frame_ledger_writer");
	CHECK(Has(s, "\"pass\":\"copy\",\"ring\":\"graphics\",\"bytes\":512,\"times\":1") && Has(s, "\"ring\":\"compute\",\"bytes\":4,"));
}

PICTURE_TEST(WriterSearchIsBounded) {
	World w;
	w.UntilItLooks();
	for (uint32_t i = 0; i < 4 * WriterSearch::kPerShader; i++) w.Pass();
	CHECK(w.game.reads == WriterSearch::kPerShader);
	for (uint32_t s = 0; s < 200; s++) {
		w.game.shaders[0x100000 + s] = {.hash = s + 1, .images = 1, .through = {}};
		for (uint32_t i = 0; i < WriterSearch::kPerShader; i++) w.Pass(Kind::Dispatch, true, 0x100000 + s, 0x3000000);
	}
	CHECK(w.game.reads == WriterSearch::kReads);
	w.UntilItEnds();
	CHECK(Has(World::Lines("frame_ledger_writers"), "\"cut_short\":1"));
	w.Put(kTable, 288, Image(3840, 2160, 50, kDisplay));
	w.UntilItLooks(); // (a look has all of it again)
	for (uint32_t s = 0; s < 20; s++) w.Pass(Kind::Dispatch, true, 0x100000 + s);
	w.UntilItEnds();
	CHECK(Has(World::Lines("frame_ledger_writers"), "\"look\":2,\"flips\":4,\"found\":16,\"dropped\":4"));
}
