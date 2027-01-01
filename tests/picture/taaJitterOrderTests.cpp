// loader/taaJitterOrder: the order of jitters that a title's profile has for an upscaler, what stands in its way, the round's length that follows who makes the
// picture, and what the shipped ones make of the title's.
#include "loader/codeRoom.h"
#include "loader/taaJitterOrder.h"

#include "graphics/picture/adapters/taa/jitter.h"
#include "graphics/picture/titles/profileReader.h"
#include "picture/check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <sys/mman.h>
#include <thread>

using namespace Loader;
using namespace Loader::TaaJitterOrder;
using Json = nlohmann::json;

namespace {
constexpr Start kStart {.wanted = true, .pssr_route = false, .pro_mode = false};

constexpr uint32_t kBytes = 8192 + 100, kSpare = 3 * 4096 - 100, kLine = (kBytes + 63) / 64 * 64, kWord = kBytes + kSpare - 4096 - 64; // where Kyty's code comes to lie, and its word (the last page stays free for a patch: codeRoom.h)

// An executable of zeros, but for the bytes that the change expects, with what a page has left behind them.
struct Title {
	explicit Title(const Order& order): file(kBytes + kSpare) {
		std::memcpy(file.data() + order.code.rva, order.code.from, order.code.len);
		loaded = file;
	}
	LoadedCode Code() {
		return {.text      = loaded.data(),
		        .bytes     = kBytes,
		        .spare     = spare,
		        .room      = &room,
		        .read_file = [this](uint32_t at, uint8_t* to, uint32_t n) { std::memcpy(to, file.data() + at, n); },
		        .flush     = [this](uint32_t, uint32_t) { return ++flushes > 0 && !flush_fails; }};
	}
	Result Run(const Order& order, Start start = kStart) { return Apply(order, start, Code()); }
	[[nodiscard]] bool Untouched() const { return loaded == file && flushes == 0; }

	std::vector<uint8_t> file, loaded;
	uint64_t             spare       = kSpare;
	int                  flushes     = 0;
	bool                 flush_fails = false;
	CodeRoom             room;
};
Order SomeOrder() {
	return {.code = {.rva = 31, .len = 6, .from = {0x49, 0xff, 0xc0, 0x48, 0xf7, 0xf7}}, .own = 8};
}
constexpr Steps Kytys(uint32_t frames) { return {.frames = frames, .spread = true}; }
constexpr Steps Games(uint32_t frames) { return {.frames = frames}; }
// The shipped profiles with such an entry, by their file's name; and how many have none.
std::map<std::string, Order> Shipped(int* without = nullptr) {
	std::map<std::string, Order> out;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
		const std::string name = e.path().filename().string();
		if (!name.ends_with(".json") || name.ends_with(".calibration.json") || name.ends_with(".pssr.json") || name.find("-render-") != std::string::npos) continue;
		const auto p = Picture::Titles::LoadProfile(e.path().string());
		if (p.taa && p.taa->jitter_order) out.emplace(name, *p.taa->jitter_order);
		else if (without != nullptr) ++*without;
	}
	return out;
}
// PPSA38500's instructions with what stands round them, as code that can be run and that the change is made in: the count of frames, in r8, divided by the number that
// the title has stored when it set its TAA up. Where they are in a page is as in the title's memory.
class Division {
public:
	explicit Division(const Order& order, bool changes = true)
	    : order_(order), page_(::mmap(nullptr, kBytes + kSpare, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) {
		CHECK(page_ != MAP_FAILED);
		text_           = static_cast<uint8_t*>(page_);
		order_.code.rva = order.code.rva % 4096 + 4096;
		if (order_.places) { // mov eax, esi; mov edx, [rdi + 0x1b0]; what the entry names; mov eax, edx; shl rax, 32; mov ecx, ecx; or rax, rcx; ret
			std::vector<uint8_t> all = {0x89, 0xf0, 0x8b, 0x97, 0xb0, 1, 0, 0};
			order_.places->code.rva  = 64 + static_cast<uint32_t>(all.size());
			all.insert(all.end(), order_.places->code.from, order_.places->code.from + order_.places->code.len);
			for (const uint8_t b: {0x89, 0xd0, 0x48, 0xc1, 0xe0, 0x20, 0x89, 0xc9, 0x48, 0x09, 0xc8, 0xc3}) all.push_back(b);
			std::memcpy(text_ + 64, all.data(), all.size());
		}
		// push rbx; push r14; mov r14, r8; mov [rsp-16], rcx (in the red zone); mov rbx, rsp; mov r8, rdi; mov rax, r8; mov edi, esi; mov rsi, rdx; xor edx, edx
		std::vector<uint8_t> all = {0x53, 0x41, 0x56, 0x4d, 0x89, 0xc6, 0x48, 0x89, 0x4c, 0x24, 0xf0, 0x48, 0x89, 0xe3, 0x49, 0x89, 0xf8, 0x4c, 0x89, 0xc0, 0x89, 0xf7, 0x48, 0x89, 0xd6, 0x31, 0xd2};
		begin_                   = text_ + order_.code.rva - all.size();
		all.insert(all.end(), order.code.from, order.code.from + order.code.len);
		// mov [rsi], r8; mov [rsi+8], rcx; mov rcx, [rsp-16]; mov [rsi+16], rcx; sub rbx, rsp; mov [rsi+24], rbx; mov eax, edx; pop r14; pop rbx; ret
		for (const uint8_t b: {0x4c, 0x89, 0x06, 0x48, 0x89, 0x4e, 0x08, 0x48, 0x8b, 0x4c, 0x24, 0xf0, 0x48, 0x89, 0x4e, 0x10, 0x48, 0x29, 0xe3, 0x48, 0x89, 0x5e, 0x18, 0x89, 0xd0, 0x41, 0x5e, 0x5b, 0xc3}) all.push_back(b);
		std::memcpy(begin_, all.data(), all.size());
		file_.assign(text_, text_ + kBytes);
		if (!changes) return;
		auto r = Apply(order_, kStart,
		               {.text      = text_,
		                .bytes     = kBytes,
		                .spare     = kSpare,
		                .room      = &room_,
		                .read_file = [this](uint32_t at, uint8_t* to, uint32_t n) { std::memcpy(to, file_.data() + at, n); },
		                .flush     = [](uint32_t, uint32_t) { return true; }});
		CHECK(r.outcome == Outcome::Written);
		round = r.round;
	}
	~Division() { ::munmap(page_, kBytes + kSpare); }
	Division(const Division&)            = delete;
	Division& operator=(const Division&) = delete;

	// The step of frame `n`. Whatever else the code uses is as the title left it, but for its count, which is one more.
	uint32_t operator()(uint64_t n, uint32_t stored = 8, int32_t kind = 3) const {
		const Object   taa {.kind = kind};
		uint64_t       after[4] {};
		constexpr auto kKept = 0x123456789abcdef0ull;
		const auto     step  = reinterpret_cast<uint32_t (*)(uint64_t, uint32_t, uint64_t*, uint64_t, const Object*)>(begin_)(n, stored, after, kKept, &taa);
		CHECK(after[0] == n + 1 && after[1] == kKept && after[2] == kKept && after[3] == 0);
		return step;
	}
	// Which sequence the title's function goes on with for a step of its object, and the step that it has for it.
	std::pair<int32_t, uint32_t> PlaceOf(int32_t kind, uint32_t step) const {
		const Object taa {.kind = kind, .steps = {~step, step}};
		const auto   both = reinterpret_cast<uint64_t (*)(const Object*, uint32_t)>(text_ + 64)(&taa, 1);
		return {static_cast<int32_t>(both >> 32), static_cast<uint32_t>(both)};
	}
	Round round;

private:
	struct Object { // the title's TAA, as far as this code reads it
		uint8_t  before[0x1b0] {};
		int32_t  kind = 0;
		uint32_t steps[2] {};
	};
	Order                order_;
	void*                page_;
	uint8_t *            text_ = nullptr, *begin_ = nullptr;
	std::vector<uint8_t> file_;
	CodeRoom             room_;
};
// The title's place in frame `n` of its count (R2).
Picture::Adapters::Taa::Jitter Place(uint64_t n, Steps steps) {
	const auto i    = static_cast<float>(Step(n, steps));
	const auto part = [i](float step) { const float v = i * step + 0.5f; return v - std::floor(v) - 0.5f; };
	return {part(0.754878f), part(0.56984f)};
}
bool Same(const Picture::Adapters::Taa::Jitter& a, const Picture::Adapters::Taa::Jitter& b) { return a.x == b.x && a.y == b.y; }
} // namespace

// The even frames go through the first half of the steps and the odd ones through the second; every step comes once.
PICTURE_TEST(StepsOfKytysOrder) {
	const auto all = [](Steps steps) {
		std::vector<uint32_t> out;
		for (uint64_t n = 0; n < steps.frames; n++) out.push_back(Step(n, steps));
		return out;
	};
	using List = std::vector<uint32_t>;
	CHECK((all(Kytys(8)) == List {0, 4, 1, 5, 2, 6, 3, 7} && all(Games(8)) == List {0, 1, 2, 3, 4, 5, 6, 7}));
	CHECK((all(Kytys(9)) == List {0, 5, 1, 6, 2, 7, 3, 8, 4} && all(Kytys(1)) == List {0} && all(Kytys(2)) == List {0, 1}));
	for (uint32_t frames = 1; frames <= Order::kLongest; frames++) {
		const auto steps = all(Kytys(frames));
		CHECK(std::set<uint32_t>(steps.begin(), steps.end()).size() == frames && *std::ranges::max_element(steps) == frames - 1);
		CHECK(Step(uint64_t {frames} * 1000003 + 1, Kytys(frames)) == steps[1 % frames]);
	}
	// What it is for: sideways, no part of a pixel that is wider than a third of it is seen by one half only. In the title's order that is so in every even round.
	const auto widest = [](Steps steps, uint64_t parity) {
		std::vector<float> x;
		for (uint64_t n = parity; n < steps.frames; n += 2) x.push_back(Place(n, steps).x);
		std::ranges::sort(x);
		float gap = x.front() + 1 - x.back();
		for (size_t i = 1; i < x.size(); i++) gap = std::max(gap, x[i] - x[i - 1]);
		return gap;
	};
	for (const uint32_t frames: {8u, 14u, 18u, 26u, 32u}) {
		for (const uint64_t parity: {0, 1}) CHECK(widest(Kytys(frames), parity) < 0.27f && widest(Games(frames), parity) > 0.37f);
	}
}

// The title begins with its own steps. Then one word, and nothing else, has what it is told, as often as that changes.
PICTURE_TEST(JitterOrderFollowsTheUpscaler) {
	const auto order = SomeOrder();
	Title      t(order);
	auto       r = t.Run(order);
	CHECK(r.outcome == Outcome::Written && t.flushes == 2 && r.line.find("KYTY_TAA_JITTER_ORDER=0") != std::string::npos);
	for (uint32_t at = 0; at < t.loaded.size(); at++) CHECK(t.loaded[at] == t.file[at] || (at >= order.code.rva && at < order.code.rva + order.code.len) || at >= kLine);
	const auto first = t.loaded;
	const auto Told  = [&] { uint32_t v = 0; return std::memcpy(&v, t.loaded.data() + kWord, sizeof(v)), v; };
	CHECK(Told() == Round::kOwn);
	const auto apart = [&] { // from what it was, in those four bytes only
		auto now = t.loaded;
		std::memcpy(now.data() + kWord, first.data() + kWord, 4);
		return now == first;
	};
	CHECK(r.round.Own() == 8 && r.round.Set(Games(8), "why").empty() && t.loaded == first);
	for (const uint32_t frames: {32u, 18u, 72u, 8u}) {
		CHECK(r.round.Set(Kytys(frames), "for a trial") == std::to_string(frames) + " steps in Kyty's order, for a trial" && Told() == Round::Value(Kytys(frames)) && apart());
		CHECK(r.round.Set(Kytys(frames), "for a trial").empty() && r.round.Set({}, "none").empty() && r.round.Set(Kytys(Round::kSpread), "").empty() && Told() == Round::Value(Kytys(frames)));
	}
	CHECK(r.round.Set(Games(8), "for the game's own TAA") == "the game's own steps, for the game's own TAA" && t.loaded == first);
	CHECK(t.flushes == 2 && r.round.Own() == 8);

	t.loaded[kWord] = 7; // by somebody else, while the title runs: it is his from then on
	const auto his = t.loaded;
	CHECK(!r.round.Set(Kytys(18), "").empty() && t.loaded == his && r.round.Own() == 0);
	t.loaded[kWord] = 0;
	CHECK(r.round.Set(Kytys(18), "").empty() && t.loaded == first);
}

// With another sequence of places in the title's code, there is a second jump, and the same word for both. What does not fit there stops all of it.
PICTURE_TEST(JitterOrderWithOtherPlaces) {
	auto order = SomeOrder();
	order.places = Order::Places {.code = {.rva = 200, .len = 6, .from = {0x8b, 0x8f, 0xb4, 1, 0, 0}}, .own = 3, .halton = 2, .first = 1, .object = 14, .kind_at = 0x1b0};
	const auto title = [&] {
		Title t(order);
		std::memcpy(t.file.data() + 200, order.places->code.from, 6);
		t.loaded = t.file;
		return t;
	};
	Title t = title();
	auto  r = Apply(order, kStart, t.Code());
	CHECK(r.outcome == Outcome::Written && t.loaded[200] == 0xe9 && t.loaded[205] == 0x90 && t.loaded[order.code.rva] == 0xe9 && t.flushes == 3);
	const auto first = t.loaded;
	CHECK(r.round.Set(Kytys(32), "why") == "32 steps in Kyty's order at Halton's places, why" && t.loaded != first && t.flushes == 3);
	CHECK(!r.round.Set(Games(8), "").empty() && t.loaded == first);

	Title other = title();
	other.file[202] = other.loaded[202] = 9;
	CHECK(Apply(order, kStart, other.Code()).line == "the game's own steps stay: its code is another one at 0xc8" && other.Untouched());
}

PICTURE_TEST(JitterOrderWithoutAnEntry) {
	Title t(SomeOrder());
	auto  r = Apply(std::nullopt, kStart, t.Code());
	CHECK(r.outcome == Outcome::Nothing && r.line.empty() && r.round.Own() == 0 && r.round.Set(Kytys(18), "").empty() && t.Untouched());
}

PICTURE_TEST(JitterOrderThatIsNotForThisStart) {
	const auto why = [](Start start) {
		Title t(SomeOrder());
		auto  r = t.Run(SomeOrder(), start);
		CHECK(r.outcome == Outcome::Own && r.round.Own() == 0 && r.round.Set(Kytys(18), "").empty() && t.Untouched() && r.line.starts_with("the game's own steps stay: "));
		return r.line.substr(r.line.find(": ") + 2);
	};
	CHECK(why({.wanted = false, .pssr_route = false, .pro_mode = false}) == "KYTY_TAA_JITTER_ORDER=0");
	CHECK(why({.wanted = true, .pssr_route = true, .pro_mode = false}) == "the upscaler gets the game's PSSR inputs, not those of its TAA");
	CHECK(why({.wanted = true, .pssr_route = false, .pro_mode = true}) == "on a PS5 Pro its rounds have other lengths");
}

// Nothing is written, then or later.
PICTURE_TEST(JitterOrderAndOtherBytes) {
	const auto order   = SomeOrder();
	const auto refused = [&](Title& t, const Order& o, const char* why) {
		const auto before = t.loaded;
		auto       r      = t.Run(o);
		CHECK(r.outcome == Outcome::Own && r.line == std::string("the game's own steps stay: ") + why);
		CHECK(r.round.Own() == 0 && r.round.Set(Kytys(18), "").empty() && t.loaded == before && t.flushes == 0);
	};
	Title other(order);
	other.file[33] = other.loaded[33] = 9;
	refused(other, order, "its code is another one at 0x1f");

	Title patched(order); // by a plan of the player's, say
	patched.loaded[33] = 9;
	refused(patched, order, "another patch changed the code at 0x1f");

	Title made_to_fit(order); // the bytes of the entry, but not those of the file
	made_to_fit.file[33] = 9;
	refused(made_to_fit, order, "another patch changed the code at 0x1f");

	for (const bool full: {false, true}) { // no line left, or something in it
		Title t(order);
		if (full) t.file[kLine + 40] = t.loaded[kLine + 40] = 1;
		else t.spare = 63;
		refused(t, order, "there is no room behind its code");
	}
	auto small = order; // no room for a jump
	std::memcpy(small.code.from, small.code.from + 2, small.code.len = 4);
	Title tight(small);
	refused(tight, small, "there is no room for a jump in its code");

	Title players(order); // a patch of the player's keeps something in the room, though it is zero now
	CHECK(players.room.TakeForPlayer());
	refused(players, order, "a patch of the player's uses the room behind its code");

	Title behind(order); // of a smaller executable
	auto  far     = order;
	far.code.rva  = kBytes - 3;
	CHECK(behind.Run(far).outcome == Outcome::Own && behind.Untouched());
	far.code.rva = ~0u;
	CHECK(behind.Run(far).outcome == Outcome::Own && behind.Untouched());
	CHECK(Apply(order, kStart, {}).outcome == Outcome::Own); // no code at all
}

PICTURE_TEST(JitterOrderThatCannotBeFlushed) {
	Title t(SomeOrder());
	t.flush_fails = true;
	CHECK(t.Run(SomeOrder()).outcome == Outcome::Failed);
}

// PPSA38500, both versions: its code divides each frame's count by the number that it stored when its TAA was set up, for which it chose a sequence of places too. With its own
// TAA both are what they are without the change, whatever it stored. For an upscaler the changed code takes the step that it is told to, from the next frame on: the title
// does not set its TAA up again when one starts. And Halton's places stand in for R2's (3) alone: a table of 8 (1) has none for more steps, and no jitter (-1) stays none.
PICTURE_TEST(ShippedJitterOrders) {
	int        without = 0;
	const auto shipped = Shipped(&without);
	CHECK(shipped.size() == 2 && shipped.contains("PPSA38500-01.002.001-4a8b2d1dc72d.json") && shipped.contains("PPSA38500-01.003.001-a8a89fac5b24.json"));
	CHECK(without >= 6); // the other titles stay as they are
	CHECK(shipped.begin()->second.code.rva == 0x62ecb68 && shipped.rbegin()->second.code.rva == 0x61fb688);
	CHECK(shipped.begin()->second.places->code.rva == 0x62eabb6 && shipped.rbegin()->second.places->code.rva == 0x61f96d6);
	constexpr uint64_t kLate = uint64_t {1} << 40;
	for (const auto& [name, order]: shipped) {
		CHECK(order.code.len == 6 && order.own == 8 && order.places);
		const std::vector<uint8_t> from(order.places->code.from, order.places->code.from + order.places->code.len);
		CHECK((from == std::vector<uint8_t> {0x8b, 0x8c, 0x87, 0xb4, 1, 0, 0})); // mov ecx, [rdi + rax * 4 + 0x1b4]
		CHECK(order.places->own == 3 && order.places->halton == 2 && order.places->first == 1 && order.places->object == 14 && order.places->kind_at == 0x1b0);
		const Division own(order, false);
		Division       now(order);
		for (const uint64_t n: {uint64_t {0}, uint64_t {7}, uint64_t {33}, kLate + 5}) CHECK(own(n, 8) == n % 8 && own(n, 32) == n % 32);
		const auto check = [&](Steps told) {
			for (const int32_t kind: {-1, 1, 2, 3}) {
				const bool kytys = told.spread && kind == 3;
				for (const uint32_t stored: {8u, 18u, 32u, 72u}) {
					for (uint64_t n = 0; n < 150; n++) {
						for (const uint64_t f: {n, kLate + n}) CHECK(now(f, stored, kind) == (kytys ? Step(f, told) + 1 : static_cast<uint32_t>(f % stored)));
					}
				}
				for (uint32_t step = 0; step <= 72; step++) {
					CHECK(own.PlaceOf(kind, step) == std::pair(kind, step));
					CHECK(now.PlaceOf(kind, step) == std::pair(kytys && step != 0 ? 2 : kind, step)); // (0: from before, or of a set-up)
				}
			}
		};
		check(Games(8));
		for (const Steps told: {Kytys(32), Games(8), Kytys(18), Kytys(72), Kytys(8), Kytys(19), Kytys(1), Games(8)}) {
			CHECK(!now.round.Set(told, "").empty());
			check(told);
		}
	}
}

// The steps change while another thread runs the code: it takes each step by the old number and order or by the new ones, never by a mixture, and by the last ones soon.
PICTURE_TEST(JitterOrderChangesUnderTheRunningTitle) {
	auto order = Shipped().begin()->second;
	order.places.reset();
	Division   code(order);
	const auto own = Games(8), upscaled = Kytys(18);
	uint64_t   n = 0; // whose steps are four different ones: 18 in the title's order, and 8 in Kyty's, are what a mixture would give
	while (std::set<uint32_t> {Step(n, own), Step(n, upscaled), Step(n, Games(18)), Step(n, Kytys(8))}.size() != 4) n++;
	std::atomic<bool>     ends {false};
	std::atomic<uint32_t> last {0}, others {0};
	std::atomic<uint64_t> runs {0};
	std::thread           title([&] {
        while (!ends) {
            const uint32_t step = code(n);
            if (step != Step(n, own) && step != Step(n, upscaled)) others++;
            last = step;
            runs++;
        }
    });
	const auto seen = [&](Steps steps) {
		for (int i = 0; i < 5000 && last != Step(n, steps); i++) std::this_thread::sleep_for(std::chrono::microseconds(200));
		return last == Step(n, steps);
	};
	CHECK(seen(own));
	for (int i = 0; i < 200; i++) {
		(void)code.round.Set(upscaled, "");
		CHECK(seen(upscaled));
		(void)code.round.Set(own, "");
		CHECK(seen(own));
	}
	for (int i = 0; i < 200000; i++) (void)code.round.Set(i % 2 == 0 ? upscaled : own, "");
	ends = true;
	title.join();
	CHECK(others == 0 && runs > 400);
}

// Every render size of the title: no plan that fixes one touches the code of the order, so each gets it.
PICTURE_TEST(ShippedJitterOrdersAreApartFromTheStartPlans) {
	int seen = 0;
	for (const auto& [name, order]: Shipped()) {
		const std::string version = name.substr(0, name.rfind('-')); // <title id>-<version>
		for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
			if (!e.path().filename().string().starts_with(version + "-render-")) continue;
			std::ifstream in(e.path());
			const Json    plan = Json::parse(in);
			for (const auto& mod: plan["mods"]) {
				for (const auto& change: mod["memory"]) {
					const uint64_t from = std::stoull(change["offset"].get<std::string>(), nullptr, 16), to = from + change["on"].get<std::string>().size() / 2;
					CHECK(to <= order.code.rva || from >= order.code.rva + order.code.len);
					CHECK(to <= order.places->code.rva || from >= order.places->code.rva + order.places->code.len);
				}
			}
			seen++;
		}
	}
	CHECK(seen == 12);
}

// The places of a calculated round are the title's, and the one that could not be read is known, up to the longest round.
PICTURE_TEST(JitterOfTheCalculatedRounds) {
	for (const uint32_t frames: {8u, 9u, 18u, 32u, 50u, 72u}) {
		const auto                             steps = Kytys(frames);
		const uint64_t                         round = frames;
		Picture::Adapters::Taa::JitterSequence s;
		for (uint64_t f = 0; f < 2 * round; f++) s.Add(f, Place(f, steps));
		CHECK(!s.Predict(2 * round)); // the frame before the first is not known: two rounds, and one frame
		s.Add(2 * round, Place(2 * round, steps));
		for (uint64_t f = 2 * round + 1; f < 4 * round; f++) {
			const auto known = s.Predict(f);
			CHECK(known && Same(*known, Place(f, steps)));
		}
	}
}

// The title goes to another round by itself, in every frame of both, both ways. A jitter that could not be read is then the title's or not known, and never one of the
// former round once a frame has shown the new one; two rounds later it is known again.
PICTURE_TEST(JitterOverAChangeOfTheOrder) {
	for (const auto& [from, to]: {std::pair {8u, 19u}, {19u, 8u}}) {
		for (uint64_t change = 100; change < 100 + 8 * 19; change++) {
			const auto place = [&](uint64_t f) { return Place(f, Games(f < change ? from : to)); };
			uint64_t   shown = change; // the first frame whose place is not the one it would have had
			while (Same(Place(shown, Games(from)), Place(shown, Games(to)))) shown++;
			for (uint64_t missing = shown + 1; missing < shown + 60; missing++) {
				Picture::Adapters::Taa::JitterSequence s;
				for (uint64_t f = change - 90; f < missing; f++) s.Add(f, place(f));
				const auto known = s.Predict(missing);
				CHECK(!known || Same(*known, place(missing)));
				CHECK(known.has_value() == (missing >= shown + 2 * to));
			}
		}
	}
}

// Kyty changes the round, and the title's frames follow some later. The former one is forgotten before: a jitter that could not be read is never one of it, not in the
// first frame of the new round either.
PICTURE_TEST(JitterOverAChangeOfKytys) {
	for (const auto& [from, to]: {std::pair {Games(8), Kytys(32)}, {Kytys(32), Kytys(18)}, {Kytys(18), Kytys(72)}, {Kytys(72), Kytys(8)}, {Kytys(32), Games(8)}}) {
		for (const uint64_t later: {0, 1, 3}) { // frames that were on their way
			for (uint64_t change = 400; change < 400 + from.frames; change++) {
				const auto place = [&](uint64_t f) { return Place(f, f < change + later ? from : to); };
				for (const uint64_t missing: {change, change + later, change + later + 1, change + later + to.frames, change + later + 2 * to.frames + 1}) {
					Picture::Adapters::Taa::JitterSequence s;
					for (uint64_t f = change - 2 * from.frames - 1; f < missing; f++) {
						if (f == change) s.Forget();
						s.Add(f, place(f));
					}
					if (missing == change) s.Forget();
					const auto known = s.Predict(missing);
					CHECK(known.has_value() == (missing == change + later + 2 * to.frames + 1) && (!known || Same(*known, place(missing))));
				}
			}
		}
	}
}
