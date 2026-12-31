// The Home menu's and Decky's "Render resolution" choice (loader/renderResolution.h): parsing, steps, the mapping onto
// Ghost of Yotei's level table and PPSA38500's continuous scale, labels.
#include "loader/liveRenderScale.h"
#include "loader/pssrUnlock.h"
#include "loader/renderDrsBounds.h"
#include "loader/renderFixedTier.h"
#include "loader/renderModeTable.h"
#include "loader/renderResolution.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
int g_failed = 0;
void Check(bool condition, const char* text, int line) {
	if (!condition) {
		std::fprintf(stderr, "RenderResolutionTests:%d: %s\n", line, text);
		g_failed++;
	}
}
#define CHECK(x) Check((x), #x, __LINE__)

// loader/renderModeTable.h: PPSA01341's render size in play. A stand-in for its image, with the bytes that are looked at, and for the frame's walk through it: the output
// status call, the choice of the mode, the setter.
struct ModeTableGame {
	static constexpr uint64_t kObject = 0x2f0a988, kWants = 0x2f14870, kReturn = 0x90acb0;
	std::vector<uint64_t>     image = std::vector<uint64_t>(0x2f15000 / 8);
	std::vector<uint32_t>     object = std::vector<uint32_t>(64); // the display object: the mode at +0x3c, the count of builds at +0xa8
	uint32_t                  width = 0, height = 0;              // of its targets
	bool                      builds = true;

	[[nodiscard]] uint64_t Base() const { return reinterpret_cast<uint64_t>(image.data()); }
	template <class T>
	T& At(uint64_t at) { return *reinterpret_cast<T*>(Base() + at); }
	void Put(uint64_t at, std::initializer_list<uint8_t> bytes) { std::copy(bytes.begin(), bytes.end(), reinterpret_cast<uint8_t*>(Base() + at)); }

	ModeTableGame() {
		Put(0x24f9550, {0x00, 0x0a, 0, 0, 0xa0, 0x05, 0, 0}), Put(0x24f4830, {0x00, 0x0f, 0, 0, 0x70, 0x08, 0, 0});
		const uint32_t rows[4][5] = {{1600, 1920, 2560, 3840, 2688}, {900, 1080, 1440, 2160, 1512}, {1920, 1920, 3840, 3840, 3840}, {1080, 1080, 2160, 2160, 2160}};
		std::memcpy(&At<uint8_t>(0x250eb48), rows, sizeof(rows));
		Put(0x250eb14, {0x65, 0xbb, 0x3f, 0xfe}), Put(0x250eb28, {0xb6, 0xc6, 0x3f, 0xfe});
		for (const uint64_t at: {0x90a66d, 0x90b1d2}) { // mode 4's two cases: vmovsd xmm0, [0x24f4830]
			Put(at, {0xc5, 0xfb, 0x10, 0x05});
			At<int32_t>(at + 4) = static_cast<int32_t>(0x24f4830 - (at + 8));
		}
		Put(0x90a6ab, {0x48, 0xb9, 0x00, 0x0f, 0x00, 0x00, 0x70, 0x08, 0x00, 0x00}), Put(0x90b210, {0x4c, 0x8b, 0x35, 0xa9, 0x70, 0xdc, 0x01});
		Put(0x90a61b, {0x39, 0x77, 0x3c, 0x0f, 0x84, 0xf0, 0x00, 0x00, 0x00}), Put(0x90acab, {0xe8, 0x10, 0xb0, 0x56, 0x01});
		Put(0x9fe68e, {0xe8, 0xed, 0xc5, 0xf0, 0xff}), Put(0x9fe6b2, {0xe8, 0x49, 0xbf, 0xf0, 0xff});
	}
	void Starts(const char* choice) {
		setenv("KYTY_RENDER_RESOLUTION", choice, 1);
		Loader::RenderModeTable::Setup(Base(), image.size() * 8);
	}
	uint32_t& Mode() { return object[0x3c / 4]; }
	uint32_t  Builds() const { return object[0xa8 / 4]; }
	bool      Frame() { // true: a choice is in effect since the last one
		const bool     changed = Loader::RenderModeTable::AtOutputStatus(Base() + kReturn);
		const uint32_t mode    = At<uint32_t>(kWants) != 0 ? At<uint32_t>(kWants) : 3;
		if (At<uint64_t>(kObject) == 0 || Mode() == mode || !builds) return changed;
		Mode() = mode;
		object[0xa8 / 4]++;
		// Mode 4's size comes from where the setter's jump goes: its own case, mode 3's, or Kyty's stub, which reads its second operand's place.
		uint64_t   from = mode == 3 ? 0x24f9550 : 0x24f4830;
		const auto to   = 0x250eb08 + static_cast<int64_t>(At<int32_t>(0x250eb14));
		if (mode == 4 && to == 0x90a677) from = 0x24f9550;
		if (mode == 4 && to == 0x1e7bf00) from = static_cast<uint64_t>(to + 16 + At<int32_t>(static_cast<uint64_t>(to) + 12));
		width = At<uint32_t>(from), height = At<uint32_t>(from + 4);
		const uint64_t row = mode == 3 ? 0x250eb50 : 0x250eb54; // (its views ask the getter)
		CHECK(At<uint32_t>(row) == width && At<uint32_t>(row + 0x14) == height);
		return changed;
	}
	void Boots() {
		At<uint64_t>(kObject) = reinterpret_cast<uint64_t>(object.data());
		Mode()                = 2;
		CHECK(!Frame() && Mode() == 3);
	}
};
void TestModeTableInPlay() {
	namespace Table = Loader::RenderModeTable;
	const auto ask  = [](RenderResolution::Kind kind, int value) { Table::Request(static_cast<int>(kind), value); };
	using enum RenderResolution::Kind;
	for (const char* start: {"", "fixed:1080", "scale:75"}) {
		ModeTableGame game;
		game.Starts(start);
		CHECK(Table::State().live);
		ask(Fixed, 720);
		CHECK(!Table::AtOutputStatus(game.Base() + ModeTableGame::kReturn)); // (no renderer yet: it waits)
		const uint32_t started = start[0] != '\0' ? 1080 : 1440;
		CHECK(game.At<uint32_t>(0x24f9554) == started);
		game.Boots();
		CHECK(game.height == started && !Table::AtOutputStatus(game.Base() + 0x90ad4b)); // (nor before it is in one of its 4K modes, nor at another call)
		CHECK(!game.Frame() && game.height == 720 && game.Frame() && Table::State().height == 720 && Table::State().every_mode);
		CHECK(!game.Frame() && game.Builds() == 2);

		ask(Scale, 75); // the present mode's targets again, and it has its own number back
		CHECK(!game.Frame() && game.Mode() == 3 && game.Builds() == 3 && game.width == 1920 && game.height == 1080);
		CHECK(game.Frame() && Table::State().width == 1920 && Table::State().every_mode); // (a line of before the table: 1080 lines, in both modes)
		game.At<uint32_t>(ModeTableGame::kWants) = 4; // the game's own change to the Cinematic mode
		CHECK(!game.Frame() && game.height == 1080);
		ask(Fixed, 1440), ask(Fixed, 1800); // (the last one counts)
		CHECK(!game.Frame() && game.Frame() && game.Mode() == 4 && game.width == 3200 && game.height == 1800);
		ask(Game, 0);
		CHECK(!game.Frame() && game.height == 2160 && game.Frame() && Table::State().height == 0 && Table::State().width == 0);
		const uint32_t builds = game.Builds();
		ask(Scale, 100); // (each mode's own size, as before: nothing is built)
		CHECK(!game.Frame() && game.Frame() && game.Builds() == builds);
		game.At<uint32_t>(ModeTableGame::kWants) = 0;
		CHECK(!game.Frame() && game.height == 1440);

		ask(Fixed, 1080), game.builds = false; // the setter does not do what is expected of it: said once, and no other change is tried
		CHECK(!game.Frame() && !game.Frame() && !Table::State().live && Table::State().height == 0);
		game.Mode() = 3, game.builds = true;
		ask(Fixed, 720);
		CHECK(!game.Frame() && !game.Frame() && game.Mode() == 3 && game.height == 1440);
	}
	ModeTableGame other; // (one byte of the setter differs: at start only)
	other.At<uint8_t>(0x90a61d) = 0x40;
	other.Starts("fixed:1080");
	CHECK(!Table::State().live && Table::State().height == 1080);
	ask(Fixed, 720);
	other.Boots();
	CHECK(other.height == 1080);
}

// PPSA01317's: its render thread builds the targets again when a byte is set. A stand-in for the bytes that are looked at, and for that thread.
struct DirtyByteGame {
	static constexpr uint64_t kSize = 0xc7d96c, kFrame = 0x25b32a, kTargets = 0x67cfc88, kScreen = 0x6bfc168, kDirty = 0x66f22ae, kVr = 0x6317150;
	static constexpr uint8_t  kFrameCode[28] = {0xff, 0x50, 0x50, 0x48, 0x8b, 0x3b, 0x41, 0x89, 0xc6, 0x48, 0x8b, 0x07, 0xff, 0x50,
	                                            0x58, 0x8b, 0x53, 0x48, 0x8b, 0x4b, 0x4c, 0x48, 0x8b, 0x7b, 0x20, 0x41, 0x89, 0xc7};
	std::vector<uint64_t> image = std::vector<uint64_t>(0x6bfd000 / 8), targets = std::vector<uint64_t>(0x1800 / 8), screen = std::vector<uint64_t>(0x200 / 8);
	bool                  builds = true;

	[[nodiscard]] uint64_t Base() const { return reinterpret_cast<uint64_t>(image.data()); }
	template <class T>
	T& At(uint64_t at) { return *reinterpret_cast<T*>(Base() + at); }
	void Put(uint64_t at, std::initializer_list<uint8_t> bytes) { std::copy(bytes.begin(), bytes.end(), reinterpret_cast<uint8_t*>(Base() + at)); }
	uint32_t* Size() { return reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(targets.data()) + 0x17e8); }
	uint8_t&  ScreenState() { return reinterpret_cast<uint8_t*>(screen.data())[0x190]; }

	explicit DirtyByteGame(const char* choice) {
		Put(kSize, {0x41, 0x69, 0xc6, 0x80, 0x07, 0x00, 0x00, 0x41, 0x69, 0xce, 0x38, 0x04, 0x00, 0x00});
		std::copy(std::begin(kFrameCode), std::end(kFrameCode), &At<uint8_t>(kFrame));
		Put(0x118b2e, {0x85, 0xf6, 0x75, 0x47, 0x0f, 0xb6, 0x87, 0x66, 0x01, 0x00, 0x00, 0x84, 0xc0, 0x75, 0x40}), Put(0x118b99, {0xc6, 0x83, 0x66, 0x01, 0x00, 0x00, 0x00});
		Put(0xc7d8fd, {0x48, 0x8b, 0x1d, 0x84, 0x23, 0xb5, 0x05}), Put(0xc7d91d, {0x80, 0xb9, 0xe2, 0x17, 0x00, 0x00, 0x00});
		setenv("KYTY_RENDER_RESOLUTION", choice, 1);
		Loader::RenderModeTable::Setup(Base(), image.size() * 8);
		Build();
	}
	void Build() { Size()[0] = At<uint32_t>(kSize + 3) * 2, Size()[1] = At<uint32_t>(kSize + 10) * 2; }
	void Boots() { At<uint64_t>(kTargets) = reinterpret_cast<uint64_t>(targets.data()), At<uint64_t>(kScreen) = reinterpret_cast<uint64_t>(screen.data()); }
	bool Frames(int height) { // until State() has it; the worker waits a quarter of a second at its first change
		for (int i = 0; i < 300; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			if (std::atomic_ref dirty(At<uint8_t>(kDirty)); dirty.load() != 0) {
				if (builds) Build();
				dirty.store(0);
			}
			if (Loader::RenderModeTable::State().height == height && (height == 0 ? 2160u : static_cast<uint32_t>(height)) == Size()[1]) return true;
		}
		return false;
	}
};
void TestDirtyByteInPlay() {
	namespace Table = Loader::RenderModeTable;
	using enum RenderResolution::Kind;
	const auto     ask  = [](RenderResolution::Kind kind, int value) { Table::Request(static_cast<int>(kind), value); };
	static auto&   game = *new DirtyByteGame(""); // (Kyty's thread stays for as long as the process)
	const uint8_t* code = &game.At<uint8_t>(DirtyByteGame::kFrame);
	const uint8_t* page = nullptr;
	CHECK(Table::State().live && code[0] == 0xff && code[1] == 0x25 && game.Size()[1] == 2160);
	std::memcpy(&page, code + 6, sizeof(page));
	const auto byte = [page] { return page + 7 + *reinterpret_cast<const int32_t*>(page + 2); };
	CHECK(std::equal(std::begin(DirtyByteGame::kFrameCode), std::end(DirtyByteGame::kFrameCode), page + 9) && *byte() == 0); // (the game's own, until a size is asked for)
	ask(Fixed, 1440);
	std::this_thread::sleep_for(std::chrono::milliseconds(400));
	CHECK(game.At<uint32_t>(DirtyByteGame::kSize + 3) == 1920 && *byte() == 1); // (no renderer yet)
	game.Boots();
	CHECK(game.Frames(1440) && game.Size()[0] == 2560);
	ask(Scale, 80);
	CHECK(game.Frames(1800) && game.Size()[0] == 3200); // (1728 lines: of two heights as near the larger one)
	game.ScreenState() = 3; // (its output changes meanwhile)
	ask(Fixed, 1080), ask(Game, 0);
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	CHECK(game.Size()[1] == 1800 && game.At<uint8_t>(DirtyByteGame::kDirty) == 0);
	game.ScreenState() = 0;
	CHECK(game.Frames(0) && game.Size()[0] == 3840 && *byte() == 1); // (the other frames may still be of the smaller size)
	game.At<uint8_t>(DirtyByteGame::kVr) = 1;
	CHECK(!Table::State().live);
	game.At<uint8_t>(DirtyByteGame::kVr) = 0;
	game.builds                          = false; // told once, and what was there before is put back
	ask(Fixed, 1080);
	CHECK(!game.Frames(1080) && !Table::State().live && game.At<uint32_t>(DirtyByteGame::kSize + 10) == 1080 && Table::State().height == 0);
}

// loader/liveRenderScale.h: the code that Kyty puts its stub in is known by every byte and by the flag that it reads.
void TestFrameCheck() {
	using Loader::LiveRenderScale::IsFrameCheck;
	constexpr uint64_t kAt = 0x8bd27a5, kFlag = 0xe3bdd40; // (the flag is 0x57eb58e behind the compare's end)
	const uint8_t      code[] = {0x41, 0xf6, 0xc6, 0x01, 0x75, 0x1d, 0x80, 0x3d, 0x8e, 0xb5, 0x7e, 0x05, 0x00, 0x75, 0x14};
	static_assert(sizeof(code) == Loader::LiveRenderScale::kFrameCheckBytes);
	CHECK(IsFrameCheck(code, kAt, kFlag));
	CHECK(IsFrameCheck(code, kAt + 0x7f0000000000, kFlag + 0x7f0000000000)); // (wherever the game is loaded)
	CHECK(!IsFrameCheck(code, kAt, kFlag + 1) && !IsFrameCheck(code, kAt + 1, kFlag));
	for (size_t i = 0; i < sizeof(code); i++) {
		uint8_t other[sizeof(code)];
		std::copy(std::begin(code), std::end(code), other);
		other[i] ^= 1;
		CHECK(!IsFrameCheck(other, kAt, kFlag));
	}
}

// loader/liveRenderScale.h: the title's output from the size it renders at, and the size that a scale comes to.
void TestOutputOfALiveScale() {
	using namespace Loader::LiveRenderScale;
	using S = std::pair<uint32_t, uint32_t>;
	CHECK(SizeOf(0.6666667f, 3840, 2160) == S(2560, 1440) && SizeOf(1.0f / 3.0f, 3840, 2160) == S(1280, 720) && SizeOf(0.5f, 3840, 2160) == S(1920, 1080));
	CHECK(SizeOf(0.6666667f * 0.67f, 3840, 2160) == S(1715, 964) && SizeOf(0.6666667f, 1920, 1080) == S(1280, 720));
	// (a third is a hair under 720 lines without it; a scale that means a fraction stays)
	using Loader::LiveRenderScale::SnapScale;
	CHECK(SizeOf(SnapScale(0.3333333f), 3840, 2160) == S(1280, 720) && SnapScale(0.6666667f * 0.67f) == 0.6666667f * 0.67f);
	struct Preset { int height; } constexpr kPresets[] = {{2160}, {1656}, {1440}, {1296}, {1080}, {720}};
	const auto lines = [&](int h) { return RenderResolution::PresetLinesFor(kPresets, h); };
	CHECK(lines(964) == 720 && lines(1080) == 1080 && lines(1439) == 1296 && lines(2160) == 2160 && lines(500) == 720);
	CHECK(OutputOf({1280, 720}, 1.0f / 3.0f) == Output::Is4K && OutputOf({1280, 720}, 0.6666667f) == Output::Is1080);
	// None yet, one half written, and the former one while a request waits: that says nothing of the output.
	CHECK(OutputOf({0, 0}, 0.5f) == Output::NotSeen && OutputOf({1920, 720}, 0.5f) == Output::NotSeen && OutputOf({2560, 1440}, 0.5f) == Output::NotSeen);
}

// loader/renderFixedTier.h: the executable is the known one with each of its shipped start plans applied too, and the plan's height is read
// from the code it leaves.
void TestTierCodeWithPlans() {
	using namespace Loader::RenderFixedTier;
	const uint32_t       heights[5] = {1080, 1368, 1368, 1872, 2160};
	std::vector<uint8_t> shipped(kHeights + sizeof(heights));
	std::copy(std::begin(kSelectBytes), std::end(kSelectBytes), shipped.begin() + kSelect);
	std::memcpy(shipped.data() + kHeights, heights, sizeof(heights));
	CHECK(ReadCode(shipped.data(), shipped.size()).known && ReadCode(shipped.data(), shipped.size()).plan_h == 0);
	CHECK(!ReadCode(shipped.data(), shipped.size() - 1).known && !ReadCode(shipped.data(), 0).known);

	const auto bytes = [](const nlohmann::json& hex) {
		const auto           text = hex.get<std::string>();
		std::vector<uint8_t> out;
		for (size_t i = 0; i < text.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(text.substr(i, 2), nullptr, 16)));
		return out;
	};
	const std::pair<const char*, int> plans[] = {{"dlaa", 2160}, {"ultra_quality", 1656}, {"quality", 1440}, {"balanced", 1296}, {"performance", 1080}, {"ultra_performance", 720}};
	for (const auto& [name, height]: plans) {
		std::ifstream file(std::string(KYTY_TITLE_PROFILES "/PPSA21564-render-") + name + ".json");
		const auto    plan  = nlohmann::json::parse(file, nullptr, false);
		auto          image = shipped;
		CHECK(!plan.is_discarded());
		for (const auto& write: plan["mods"][0]["memory"]) {
			const auto at = std::stoull(write["offset"].get<std::string>(), nullptr, 16);
			const auto on = bytes(write["on"]), off = bytes(write["off"]);
			if (at != kSelect + kSelectLoad && at != kHeights) continue; // (the other copies: not in this image)
			CHECK(std::equal(off.begin(), off.end(), image.begin() + static_cast<ptrdiff_t>(at)));
			std::copy(on.begin(), on.end(), image.begin() + static_cast<ptrdiff_t>(at));
		}
		const Code code = ReadCode(image.data(), image.size());
		CHECK(code.known && code.plan_h == height);
	}
	for (size_t i = 0; i < sizeof(kSelectBytes); i++) { // another version: any other byte
		auto other = shipped;
		other[kSelect + i] ^= 0x40;
		CHECK(!ReadCode(other.data(), other.size()).known);
	}
}
} // namespace

// A PSSR route that has written its render scale: the rows are its, and nothing goes on top of it.
void TestRouteSetsTheSize() {
	namespace Route = Loader::PssrUnlock;
	namespace Table = Loader::RenderModeTable;
	Route::Title title;
	title.title_render_size = true;
	title.scale_code        = {.rva = 0, .bytes = 4, .sha256 = {}, .writes = {{0, std::vector<uint8_t>(4)}}, .scale_at = {0}};
	title.scale_of = 2160, title.render_step = 72;
	title.min_render_h = 720, title.max_render_h = 2160, title.default_render_h = 1440, title.output_w = 3840, title.output_h = 2160;
	const Route::Session session {0, &title, 2944, 1656, 0, nullptr};
	Route::g_active.store(&session);
	uint32_t w = 0, h = 0;
	Route::MaxRender(&w, &h);
	CHECK(w == 2944 && h == 1656);
	ModeTableGame game;
	const auto    before = game.image;
	game.Starts("scale:75");
	const auto i = Table::State();
	CHECK(game.image == before);
	CHECK(i.status == 1 && i.decided && !i.live && i.every_mode && !i.two_modes && i.width == 2944 && i.height == 1656 && i.base_h == 2160 && i.game_h == 1440 && i.max_h == 2160);
	Route::g_active.store(nullptr);
	game.Starts("");
	CHECK(Table::State().game_h == 0 && Table::State().base_h == 1440 && Table::State().two_modes);
}

int main() {
	using namespace RenderResolution;
	TestRouteSetsTheSize();
	TestFrameCheck();
	TestOutputOfALiveScale();
	TestModeTableInPlay();
	TestDirtyByteInPlay();
	TestTierCodeWithPlans();
	// Parse / Key: only the offered values; anything else is no choice (the title default).
	CHECK(Parse(nullptr).kind == Kind::Default);
	CHECK(Parse("").kind == Kind::Default);
	CHECK(Parse("game").kind == Kind::Game);
	CHECK((Parse("scale:75") == Choice {Kind::Scale, 75}));
	CHECK((Parse("fixed:1440") == Choice {Kind::Fixed, 1440}));
	CHECK(Parse("scale:74").kind == Kind::Default);
	CHECK(Parse("fixed:1441").kind == Kind::Default);
	CHECK(Parse("fixed:1440p").kind == Kind::Default);
	CHECK(Parse("scale:").kind == Kind::Default);
	CHECK(Parse("Game").kind == Kind::Default);
	CHECK(Key(Choice {}).empty());
	CHECK(Key(Choice {Kind::Game, 0}) == "game");
	CHECK(Key(Choice {Kind::Scale, 67}) == "scale:67");
	CHECK(Key(Choice {Kind::Fixed, 1080}) == "fixed:1080");
	for (int s: kScaleSteps) CHECK(Parse(Key(Choice {Kind::Scale, s}).c_str()) == (Choice {Kind::Scale, s}));
	for (int h: kFixedHeights) CHECK(Parse(Key(Choice {Kind::Fixed, h}).c_str()) == (Choice {Kind::Fixed, h}));

	// The first row cycles Game -> Scale -> Fixed; the title default steps as Game.
	CHECK(StepKind(Kind::Game, 1, true) == Kind::Scale);
	CHECK(StepKind(Kind::Scale, 1, true) == Kind::Fixed);
	CHECK(StepKind(Kind::Fixed, 1, true) == Kind::Game);
	CHECK(StepKind(Kind::Game, -1, true) == Kind::Fixed);
	CHECK(StepKind(Kind::Default, 1, true) == Kind::Scale);
	for (const int d: {-1, 1}) { // without limits to set: Game and Fixed
		CHECK(StepKind(Kind::Game, d, false) == Kind::Fixed && StepKind(Kind::Default, d, false) == Kind::Fixed && StepKind(Kind::Fixed, d, false) == Kind::Game);
	}

	// The table: 16:9 in whole pixels, in blocks of 128x72. A former percentage is the nearest height, and of two as near the larger one.
	for (int h: kFixedHeights) CHECK(h % kSizeStep == 0 && h * 16 % 9 == 0 && h * 16 / 9 % 128 == 0);
	for (int h: kFloorHeights) CHECK(h % kSizeStep == 0);
	const auto height = [](int percent, double base, int most = 2160) { return AsHeight(Choice {Kind::Scale, percent}, base, most); };
	for (const auto& [percent, lines]: {std::pair {100, 1440}, {90, 1296}, {85, 1296}, {80, 1152}, {75, 1080}, {67, 936}, {60, 864}, {50, 720}, {150, 2160}, {115, 1656}}) {
		CHECK((height(percent, 1440) == Choice {Kind::Fixed, lines}));
	}
	CHECK(height(90, 2160).value == 1800 && height(75, 2160).value == 1656 && height(67, 2160).value == 1440 && height(150, 1440, 1440).value == 1440);
	CHECK(height(50, 720).value == 720 && height(75, 1440, 100).value == 720); // (never under the table)
	CHECK((AsHeight(Choice {Kind::Scale, 100, 576}, 1440, 2160, true) == Choice {Kind::Game, 0, 576}) && AsHeight(Choice {Kind::Scale, 90}, 1440, 2160, true).value == 1296);
	CHECK((AsHeight(Choice {Kind::Fixed, 1872}, 1440) == Choice {Kind::Fixed, 1872}) && (AsHeight(Choice {}, 1440) == Choice {}));

	// Limits and steps (largest first, no wrap).
	const auto fixed_1440 = FixedHeights(1440);
	CHECK(fixed_1440.size() == 8 && fixed_1440.front() == 1440 && fixed_1440.back() == 720);
	const auto steps = ScaleSteps(100);
	CHECK(steps.front() == 100 && steps.back() == 50);
	CHECK(StepValue(steps, 75, 1) == 80);
	CHECK(StepValue(steps, 75, -1) == 67);
	CHECK(StepValue(steps, 100, 1) == 100);
	CHECK(StepValue(steps, 50, -1) == 50);
	CHECK(StepValue(steps, 70, 1) == 75); // a value between steps
	CHECK(StepValue(fixed_1440, 2160, -1) == 1440);
	CHECK(Snap(fixed_1440, 1500) == 1440);
	CHECK(Snap(fixed_1440, 500) == 720);
	CHECK(Snap(steps, 100) == 100);

	// Ghost of Yotei's grid: nearest level not above the asked height.
	CHECK(LevelForHeight(2160) == 0 && LevelForHeight(4000) == 0);
	CHECK(LevelForHeight(1800) == 5);
	CHECK(LevelForHeight(1440) == 10);
	CHECK(LevelForHeight(1439) == 11);
	CHECK(LevelForHeight(1350) == 12); // 1296, not 1368
	CHECK(LevelForHeight(720) == 20);
	CHECK(LevelForHeight(100) == kLevelLowest);
	for (int h: kFixedHeights) CHECK(LevelHeight(LevelForHeight(h)) == h);
	// A former Scale line: a percent of the mode's best level, never above it nor the upscaler's target.
	CHECK(LevelFor(Choice {Kind::Scale, 75}, 5, 0) == LevelForHeight(1350)); // 75 % of 1800 = 1350 -> 1296
	CHECK(LevelFor(Choice {Kind::Scale, 100}, 5, 0) == 5);
	CHECK(LevelFor(Choice {Kind::Scale, 150}, 5, 0) == 5); // the mode's best is the top
	CHECK(LevelFor(Choice {Kind::Fixed, 2160}, 10, 0) == 10);
	CHECK(LevelFor(Choice {Kind::Fixed, 1080}, 10, 0) == 15);
	CHECK(LevelFor(Choice {Kind::Fixed, 2160}, -1, 10) == 10); // HLX at a 1440 output: not above the target
	CHECK(LevelFor(Choice {Kind::Scale, 50}, -1, 0) == 15);    // mode unknown: of 2160
	CHECK(LevelFor(Choice {Kind::Game, 0}, 5, 0) == -1);
	CHECK(LevelFor(Choice {}, 5, 0) == -1);

	// PPSA38500's scale: Fixed at the output, inside [0.2, max].
	const double q = 2.0 / 3.0;
	CHECK(HeightOf(ScaleFor(Choice {Kind::Fixed, 1296}, q, q, 2160), 2160) == 1296);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Fixed, 2160}, q, q, 2160), 2160) == 1440); // the memory plan's limit
	CHECK(HeightOf(ScaleFor(Choice {Kind::Game, 0}, q, q, 2160), 2160) == 1440);
	CHECK(HeightOf(ScaleFor(Choice {}, 0.5, q, 2160), 2160) == 1080);
	CHECK(ScaleFor(Choice {Kind::Fixed, 720}, q, q, 7200) >= 0.2);
	// Every height is that size to the pixel, at both outputs a console has, and none above the limit.
	for (const int out: {2160, 1080}) {
		for (const int h: FixedHeights(out * 2 / 3)) {
			const auto s = Loader::LiveRenderScale::SizeOf(Loader::LiveRenderScale::SnapScale(static_cast<float>(ScaleFor(Choice {Kind::Fixed, h}, q, q, out))), static_cast<uint32_t>(out) * 16 / 9, static_cast<uint32_t>(out));
			CHECK(s.second == static_cast<uint32_t>(h) && s.first * 9 == s.second * 16);
		}
	}
	// G61: a Kyty upscaler's start (setter patched to the ultra_performance preset, 1/3): the rows refer to the PS5's 2/3
	const double up = 1.0 / 3.0, base = BaseScale(up, q, true);
	CHECK(base == q && BaseScale(up, q, false) == up && BaseScale(up, 0, true) == up);
	CHECK(AsHeight(Choice {Kind::Scale, 50}, base * 2160).value == 720 && AsHeight(Choice {Kind::Scale, 100}, base * 2160).value == 1440); // (what runs, and the PS5's)
	CHECK(HeightOf(ScaleFor(Choice {Kind::Game, 0}, base, std::max(q, up), 2160), 2160) == 1440);

	// Labels.
	CHECK(ShareLabel(1080, 1800, false) == "60 % of 1800p" && ShareLabel(1440, 2160, false) == "67 % of 4K" && ShareLabel(2160, 2160, false) == "100 % of 4K");
	CHECK(ShareLabel(1080, 2160, true) == "stretched to 4K" && ShareLabel(2160, 2160, true).empty() && ShareLabel(0, 2160, false).empty() && ShareLabel(1080, 0, false).empty());
	CHECK(ValueLabel(Choice {Kind::Scale, 75}, 936, true, 0, "43 % of 4K") == "75 % \xc2\xb7 up to 936p");
	CHECK(ValueLabel(Choice {Kind::Fixed, 1440}, 1440, false, 1440, "") == "1440p (PS5)");
	CHECK(ValueLabel(Choice {Kind::Fixed, 1440}, 1440, true, 0, "67 % of 4K") == "up to 1440p \xc2\xb7 67 % of 4K");
	CHECK(StatusLine("Quality RT", 1800, false, 1440, 1800, 1350) ==
	      "Game mode: Quality RT \xc2\xb7 PS5: 1800p (1440-1800) \xc2\xb7 now 1350p");
	CHECK(StatusLine("", 1440, false, 0, 0, 1080) == "PS5: 1440p \xc2\xb7 now 1080p");
	CHECK(StatusLine("", 1800, true, 0, 0, 0) == "PS5: up to 1800p");
	CHECK(StatusLine("", 0, false, 1440, 1800, 1620) == "PS5: 1440-1800p \xc2\xb7 now 1620p");
	CHECK(StatusLine("", 0, false, 0, 0, 0).empty());

	// A step table (Wolverine 01.001.005): the settings block seen on the box, 9 6 9 6 0 3 3 5 3 (enable, count DRS off,
	// count sel 0 / 1, base sel 0 / 1, offset DRS off / sel 0 / sel 1). Step s renders row s + 2.
	const StepMode sel0 {0, 9, 5}, sel1 {3, 6, 3};
	CHECK(StepModeOk(sel0) && StepModeOk(sel1));
	CHECK(!StepModeOk(StepMode {3, 7, 0}) && !StepModeOk(StepMode {0, 0, 0}) && !StepModeOk(StepMode {-1, 3, 0}));
	CHECK(StepHeight(3) == 1440 && StepWidth(3) == 2560);
	CHECK(StepHeight(6) == 1080 && StepWidth(6) == 1920);
	CHECK(StepHeight(7) == 1008 && StepWidth(7) == 1792);
	CHECK(StepHeight(8) == 936 && StepWidth(8) == 1664);
	CHECK(StepHeight(0) == 1872 && StepHeight(9) == 0 && StepHeight(-1) == 0);
	CHECK((StepHeightsOf(sel1) == std::vector<int> {1440, 1296, 1152, 1080, 1008, 936}));
	CHECK(StepHeightsOf(sel0).size() == 9 && StepHeightsOf(sel0).front() == 1872 && StepHeightsOf(sel0).back() == 936);
	// The game's own formula on the box: level -3 held step 3 (2560x1440), level 0 step 6 (1920x1080).
	CHECK(StepOfLevel(sel1, -3) == 3);
	CHECK(StepOfLevel(sel1, 0) == 6);
	CHECK(StepOfLevel(sel1, -10) == 3 && StepOfLevel(sel1, 10) == 8); // clamped to the mode's range
	CHECK(StepLevel(sel1, 3) == -3 && StepLevel(sel1, 6) == 0 && StepLevel(sel1, 8) == 2);
	CHECK(StepLevel(sel0, 0) == -5 && StepLevel(sel0, 8) == 3);
	for (const StepMode& m: {sel0, sel1}) { // the level Kyty writes gives back the step it wants, in every step
		for (int st = m.base; st <= StepBottom(m); st++) CHECK(StepOfLevel(m, StepLevel(m, st)) == st);
	}
	// Fixed: the largest height not above the one chosen, in the mode; none that low: the mode's lowest step.
	CHECK(StepForHeight(sel1, 1440) == 3);
	CHECK(StepForHeight(sel1, 2160) == 3); // above the mode: its best
	CHECK(StepForHeight(sel1, 1872) == 3);
	CHECK(StepForHeight(sel1, 1080) == 6);
	CHECK(StepForHeight(sel1, 1100) == 6);
	CHECK(StepForHeight(sel1, 720) == 8); // below every step: the lowest
	CHECK(StepForHeight(sel0, 1872) == 0 && StepForHeight(sel0, 2160) == 0 && StepForHeight(sel0, 1800) == 1);
	CHECK(StepForHeight(StepMode {}, 1440) == -1);
	CHECK((StepFor(Choice {Kind::Fixed, 1080}, sel1) == 6));
	CHECK((StepFor(Choice {Kind::Fixed, 1296}, sel0) == 4));
	// Scale: the nearest step to N % of the mode's best height; above 100 is 100.
	CHECK(StepForScale(sel1, 100) == 3);
	CHECK(StepForScale(sel1, 150) == 3 && StepForScale(sel1, 115) == 3);
	CHECK(StepForScale(sel1, 75) == 6);  // 1080 of 1440
	CHECK(StepForScale(sel1, 90) == 4);  // 1296
	CHECK(StepForScale(sel1, 67) == 8);  // 964.8: 936 (28.8 away) is nearer than 1008 (43.2)
	CHECK(StepForScale(sel1, 50) == 8);  // 720: the lowest, 936
	CHECK(StepForScale(sel0, 100) == 0 && StepForScale(sel0, 50) == 8); // 1872 * 0.5 = 936
	CHECK(StepForScale(sel0, 75) == 3);  // 1404: 1440 (36 away) is nearer than 1296 (108)
	CHECK((StepFor(Choice {Kind::Scale, 80}, sel1) == 5)); // 1152 of 1440
	CHECK((StepFor(Choice {Kind::Game, 0}, sel1) == -1) && (StepFor(Choice {}, sel1) == -1));
	// The table's heights are valid Fixed values (the menu file keeps them); others still are not.
	for (int h: kStepHeights) CHECK(Parse(Key(Choice {Kind::Fixed, h}).c_str()) == (Choice {Kind::Fixed, h}));
	CHECK(Parse("fixed:1500").kind == Kind::Default);

	// A display-mode table (Demon's Souls 01.007.000): Fixed only kFixedHeights; widths 16:9 to a multiple of 8.
	for (int h: kFixedHeights) CHECK(ModeTableHeight(Choice {Kind::Fixed, h}) == h);
	CHECK((ModeTableHeight(Choice {Kind::Fixed, 2016}) == 0)); // a Wolverine step height: not here
	CHECK((ModeTableHeight(Choice {Kind::Game, 0}) == 0) && (ModeTableHeight(Choice {}) == 0) && (ModeTableHeight(Choice {Kind::Scale, 75}) == 0)); // (AsHeight first)
	CHECK((ModeTableHeight(Choice {Kind::Game, 0}, 1440) == 1440) && (ModeTableHeight(Choice {Kind::Fixed, 1296}, 1440) == 1296));
	CHECK(ModeTableWidth(2160) == 3840 && ModeTableWidth(1800) == 3200 && ModeTableWidth(1656) == 2944);
	CHECK(ModeTableWidth(1440) == 2560 && ModeTableWidth(1224) == 2176 && ModeTableWidth(968) == 1720);
	CHECK(ModeTableWidth(864) == 1536 && ModeTableWidth(720) == 1280);
	// GT7: widths to a multiple of 16.
	CHECK(Gt7Width(2160) == 3840 && Gt7Width(1440) == 2560 && Gt7Width(1656) == 2944 && Gt7Width(720) == 1280);
	for (int h: kFixedHeights) CHECK(Gt7Width(h) % 16 == 0 && h % 8 == 0);
	// Astro Bot 01.019.000's tiers: its own three live; the heights between them resize tier 3 at start.
	CHECK(TierNow(2160, 0) == 4 && TierNow(1872, 0) == 3 && TierNow(1368, 0) == 2);
	CHECK(TierNow(1800, 0) == -1 && TierNow(1440, 0) == -1 && TierNow(4000, 0) == -1);
	CHECK(TierNow(1440, 1440) == 3 && TierNow(1872, 1440) == -1 && TierNow(1800, 1440) == -1 && TierNow(2160, 1440) == 4 &&
	      TierNow(1368, 1440) == 2);
	CHECK(TierWidth(4) == 3840 && TierHeight(3) == 1872 && TierWidth(2) == 2432 && TierHeight(5) == 0 && TierWidth(-1) == 0);
	CHECK(TierWidth(3, 1656) == 2944 && TierHeight(3, 1656) == 1656 && TierWidth(4, 1656) == 3840 && TierHeight(2, 1656) == 1368);
	CHECK(TierPatchFor(Choice {Kind::Fixed, 1440}) == 1440 && TierPatchFor(Choice {Kind::Fixed, 1872}) == 0 &&
	      TierPatchFor(Choice {Kind::Fixed, 2160}) == 0 && TierPatchFor(Choice {Kind::Scale, 80}) == 0 &&
	      TierPatchFor(Choice {Kind::Game, 0}) == 0);
	for (int h: kTierOffered) {
		CHECK(Parse(Key(Choice {Kind::Fixed, h}).c_str()) == (Choice {Kind::Fixed, h}));
		// Every offered height is held in a run started with it: a tier of its own, or tier 3 resized.
		CHECK(TierHeight(TierNow(h, TierPatchFor(Choice {Kind::Fixed, h})), TierPatchFor(Choice {Kind::Fixed, h})) == h);
	}
	for (int h: kTierPatchHeights) { // 16:9, whole half and quarter sizes like the game's own rows (W % 128, H % 72)
		CHECK(h * 16 % 9 == 0 && TierWidth(3, h) % 128 == 0 && h % 72 == 0 && h < 2160);
	}

	// Saros 01.005.002's dynamic-resolution bounds (percent of the 2160 output; the game's 41.666 .. 60).
	{
		using Loader::RenderDrsBounds::BoundsFor;
		const auto near = [](double a, double b) { return std::fabs(a - b) < 1e-3; };
		const auto f1440 = BoundsFor(static_cast<int>(Kind::Fixed), 1440, false);
		CHECK(near(f1440.max, 66.667) && near(f1440.min, 41.666));
		const auto f720 = BoundsFor(static_cast<int>(Kind::Fixed), 720, false);
		CHECK(near(f720.max, 33.333) && near(f720.min, 33.333)); // min never above max
		const auto f2160 = BoundsFor(static_cast<int>(Kind::Fixed), 2160, true);
		CHECK(near(f2160.max, 100) && near(f2160.min, 100)); // the lock
		const auto s150 = BoundsFor(static_cast<int>(Kind::Scale), 150, false);
		CHECK(near(s150.max, 90) && near(s150.min, 41.666)); // Scale moves the upper bound only
		const auto s100 = BoundsFor(static_cast<int>(Kind::Scale), 100, false);
		CHECK(near(s100.max, 60) && near(s100.min, 41.666)); // the game's own
		const auto s50 = BoundsFor(static_cast<int>(Kind::Scale), 50, false);
		CHECK(near(s50.max, 30) && near(s50.min, 30)); // the game's floor capped at the upper bound: one size
		const auto s50f = BoundsFor(static_cast<int>(Kind::Scale), 50, false, 432);
		CHECK(near(s50f.max, 30) && near(s50f.min, 20)); // 432p .. 648p
		// A percentage comes to whole steps of 72 lines, the smaller of two as near.
		for (const auto& [percent, lines]: {std::pair {100, 1296}, {90, 1152}, {85, 1080}, {80, 1008}, {75, 936}, {67, 864}, {60, 792}, {50, 648}}) {
			CHECK(near(BoundsFor(static_cast<int>(Kind::Scale), percent, false).max, lines / 21.6));
		}
		for (const auto& [percent, lines]: {std::pair {90, 1944}, {85, 1800}, {80, 1728}, {75, 1584}, {67, 1440}, {60, 1296}}) {
			CHECK(near(BoundsFor(static_cast<int>(Kind::Scale), percent, false, 0, 60.0, 100.0).max, lines / 21.6));
		}
		// What is written: the engine rounds a size up, in floats, and comes to the height itself on both sides.
		using Loader::RenderDrsBounds::Under;
		CHECK(Under(100.0) == 100.0 && Under(0.0) == 0.0 && Under(60.0) < 60.0 && Under(60.0) > 59.999);
		for (const int out: {2160, 1800, 1440, 1080}) {
			for (int h = 432; h <= out; h += 72) {
				const float f = static_cast<float>(Under(100.0 * h / out)) / 100.0f;
				CHECK(static_cast<int>(std::ceil(static_cast<float>(out) * f)) == h && static_cast<int>(std::ceil(static_cast<float>(out * 16 / 9) * f)) == h * 16 / 9);
			}
		}
		const auto f1440f = BoundsFor(static_cast<int>(Kind::Fixed), 1440, false, 1080);
		CHECK(near(f1440f.max, 66.667) && near(f1440f.min, 50)); // a floor above the game's
		const auto f720f = BoundsFor(static_cast<int>(Kind::Fixed), 720, false, 1080);
		CHECK(near(f720f.max, 33.333) && near(f720f.min, 33.333)); // a floor above the upper bound: capped
		const auto gf = BoundsFor(static_cast<int>(Kind::Game), 0, false, 720);
		CHECK(near(gf.max, 60) && near(gf.min, 33.333)); // Game's upper bound with a floor
		// Another title's own bounds (PPSA10112: 60 .. 100): Scale is of its maximum, the game's floor its minimum.
		const auto t67 = BoundsFor(static_cast<int>(Kind::Scale), 67, false, 0, 60.0, 100.0);
		CHECK(near(t67.max, 66.667) && near(t67.min, 60)); // 1440p
		const auto t50 = BoundsFor(static_cast<int>(Kind::Scale), 50, false, 0, 60.0, 100.0);
		CHECK(near(t50.max, 50) && near(t50.min, 50)); // the game's floor capped at the upper bound
		const auto t150 = BoundsFor(static_cast<int>(Kind::Scale), 150, false, 0, 60.0, 100.0);
		CHECK(near(t150.max, 100) && near(t150.min, 60)); // never above the output
		const auto t1440 = BoundsFor(static_cast<int>(Kind::Fixed), 1440, false, 1080, 60.0, 100.0);
		CHECK(near(t1440.max, 66.667) && near(t1440.min, 50));
		const auto tg = BoundsFor(static_cast<int>(Kind::Game), 0, false, 0, 60.0, 100.0);
		CHECK(tg.max == 0 && tg.min == 0); // Game without a floor: none, the game's own
		// The TAA step writing at 1440p (the Upscale to row): the same render heights as percentages of 1440p.
		using Loader::RenderDrsBounds::BoundsAtOutput;
		const auto o67 = BoundsAtOutput(t67, 60.0, 100.0, 1440); // 1296p .. 1440p -> 90 % .. 100 %
		CHECK(near(o67.max, 100) && near(o67.min, 90));
		const auto o50 = BoundsAtOutput(t50, 60.0, 100.0, 1440); // 1080p -> 75 %
		CHECK(near(o50.max, 75) && near(o50.min, 75));
		const auto og = BoundsAtOutput(tg, 60.0, 100.0, 1440); // Game: the game's 1296p .. 2160p -> 90 % .. 100 %
		CHECK(near(og.max, 100) && near(og.min, 90));
		const auto o18 = BoundsAtOutput(BoundsFor(static_cast<int>(Kind::Fixed), 1080, false, 720, 60.0, 100.0), 60.0, 100.0, 1800);
		CHECK(near(o18.max, 60) && near(o18.min, 40)); // 720p .. 1080p of 1800p
		const auto o4k = BoundsAtOutput(t67, 60.0, 100.0, 2160);
		CHECK(near(o4k.max, 66.667) && near(o4k.min, 60)); // the 2160p output: unchanged
		const auto df = BoundsFor(static_cast<int>(Kind::Default), 0, true, 720);
		CHECK(near(df.max, 60) && near(df.min, 60)); // (the lock)
		const auto g = BoundsFor(static_cast<int>(Kind::Game), 0, false);
		CHECK(g.max == 0 && g.min == 0);
	}

	// A title with bounds for each graphics mode (PPSA13195: Balanced 50 .. 66.67, Performance 90 .. 100), ours 44 .. 50.
	{
		using Loader::RenderDrsBounds::ForeignMode;
		const float ours[2][2] = {{44, 44}, {50, 50}}, other[2][2] = {{90, 90}, {100, 100}}, own[2][2] = {{50, 50}, {66.67f, 66.67f}};
		const float half[2][2] = {{90, 44}, {50, 50}}, first[2][2] = {{90, 90}, {50, 50}};
		CHECK(!ForeignMode(ours, 44, 50, 50.0, 66.67));
		CHECK(ForeignMode(other, 44, 50, 50.0, 66.67));
		CHECK(!ForeignMode(own, 44, 50, 50.0, 66.67)); // the known mode again: ours are put back
		CHECK(!ForeignMode(half, 44, 50, 50.0, 66.67) && !ForeignMode(first, 44, 50, 50.0, 66.67)); // not all written yet
		using Loader::RenderDrsBounds::KeepsFsr2Off;
		CHECK(KeepsFsr2Off("fsr3", "p.json") && KeepsFsr2Off("hlx_fsr4", "p.json"));
		CHECK(!KeepsFsr2Off("game", "p.json") && !KeepsFsr2Off("", "p.json") && !KeepsFsr2Off(nullptr, "p.json"));
		CHECK(!KeepsFsr2Off("fsr3", nullptr) && !KeepsFsr2Off("fsr3", ""));
	}

	// The floor in the menu file's value (",min:<H>").
	{
		CHECK((Parse("scale:75,min:576") == Choice {Kind::Scale, 75, 576}));
		for (const auto& [former, now]: {std::pair {900, 936}, {810, 864}, {540, 576}, {450, 432}}) { // (from before they were whole steps)
			CHECK((Parse(("game,min:" + std::to_string(former)).c_str()) == Choice {Kind::Game, 0, now}));
		}
		CHECK((Parse("fixed:1440,min:1080") == Choice {Kind::Fixed, 1440, 1080}));
		CHECK((Parse("game,min:720") == Choice {Kind::Game, 0, 720}));
		CHECK((Parse("scale:75,min:541") == Choice {Kind::Scale, 75, 0})); // not an offered floor: none
		CHECK((Parse("scale:75,min:") == Choice {Kind::Scale, 75, 0}));
		CHECK(Parse("scale:74,min:720").kind == Kind::Default);
		CHECK(Parse(",min:720").kind == Kind::Default);
		CHECK(Parse(",min:720").floor == 0);
		CHECK(Key(Choice {Kind::Scale, 75, 576}) == "scale:75,min:576");
		CHECK(Key(Choice {Kind::Game, 0, 720}) == "game,min:720");
		CHECK(Key(Choice {Kind::Default, 0, 720}) == "game,min:720");
		CHECK((Choice {Kind::Scale, 75, 576} != Choice {Kind::Scale, 75, 0}));
		for (const char* v: {"game", "scale:50", "fixed:1080", "game,min:432", "scale:150,min:1296", "fixed:720,min:648"}) {
			CHECK(Key(Parse(v)) == v);
		}
	}

	if (g_failed != 0) {
		std::fprintf(stderr, "RenderResolutionTests: %d failed\n", g_failed);
		return 1;
	}
	std::printf("RenderResolutionTests: all passed\n");
	return 0;
}
