// loader/taaJitterOrder: the order of jitters that a title's profile has for an upscaler, what stands in its way, the round's length that follows who makes the
// picture, and what the shipped ones make of the title's.
#include "loader/taaJitterOrder.h"

#include "graphics/picture/adapters/taa/jitter.h"
#include "graphics/picture/titles/profileReader.h"
#include "picture/check.h"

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

// An executable of zeros, but for the bytes that the change expects.
struct Title {
	explicit Title(const Order& order): file(order.code.rva + order.code.len + 16) {
		std::memcpy(file.data() + order.code.rva, order.code.from, order.code.len);
		loaded = file;
	}
	LoadedCode Code() {
		return {.text      = loaded.data(),
		        .bytes     = loaded.size(),
		        .read_file = [this](uint32_t at, uint8_t* to, uint32_t n) { std::memcpy(to, file.data() + at, n); },
		        .flush     = [this](uint32_t, uint32_t) { return ++flushes > 0 && !flush_fails; }};
	}
	Result Run(const Order& order, Start start = kStart) { return Apply(order, start, Code()); }
	[[nodiscard]] bool Untouched() const { return loaded == file && flushes == 0; }
	[[nodiscard]] std::vector<uint8_t> With(const Order& order, uint32_t length) const { // the file with the change, and this length in it
		auto all = file;
		std::memcpy(all.data() + order.code.rva, order.code.to, order.code.len);
		std::memcpy(all.data() + order.code.rva + order.number_at, &length, sizeof(length));
		return all;
	}

	std::vector<uint8_t> file, loaded;
	int                  flushes     = 0;
	bool                 flush_fails = false;
};
Order SomeOrder() {
	return {.code = {.rva = 31, .len = 6, .from = {1, 2, 3, 4, 5, 6}, .to = {0xb8, 0, 0, 0, 0, 6}}, .number_at = 1, .own = 8};
}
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
// PPSA38500's instruction with what stands round it, as code that can be run: what a frame's count is divided by, where the title has stored `stored` when it set its TAA
// up. It lies on the page as it does in the title's memory, so that its number is as aligned.
class Divisor {
public:
	explicit Divisor(const uint8_t (&code)[BytePatch::kMost], uint32_t len, uint32_t rva)
	    : page_(::mmap(nullptr, 8192, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) {
		CHECK(page_ != MAP_FAILED);
		std::vector<uint8_t> all = {0x41, 0x56, 0x49, 0x89, 0xfe}; // push r14; mov r14, rdi
		const size_t         in  = all.size();
		all.insert(all.end(), code, code + len);
		for (const uint8_t b: {0x89, 0xf8, 0x41, 0x5e, 0xc3}) all.push_back(b); // mov eax, edi; pop r14; ret
		at_    = static_cast<uint8_t*>(page_) + rva % 4096 + (rva % 4096 < in ? 4096 : 0);
		begin_ = at_ - in;
		std::memcpy(begin_, all.data(), all.size());
	}
	~Divisor() { ::munmap(page_, 8192); }
	Divisor(const Divisor&)            = delete;
	Divisor& operator=(const Divisor&) = delete;

	uint32_t operator()(uint32_t stored) const {
		uint32_t object[0x1c0 / 4 + 1] {};
		object[0x1c0 / 4] = stored;
		return reinterpret_cast<uint32_t (*)(void*)>(begin_)(object);
	}
	[[nodiscard]] uint8_t* Code() const { return at_; }

private:
	void*    page_;
	uint8_t *at_ = nullptr, *begin_ = nullptr;
};
// The title's place in frame `n` of its count, in a round of `round` (R2).
Picture::Adapters::Taa::Jitter Place(uint64_t n, uint64_t round) {
	const auto i    = static_cast<float>(n % round);
	const auto part = [i](float step) { const float v = i * step + 0.5f; return v - std::floor(v) - 0.5f; };
	return {part(0.754878f), part(0.56984f)};
}
bool Same(const Picture::Adapters::Taa::Jitter& a, const Picture::Adapters::Taa::Jitter& b) { return a.x == b.x && a.y == b.y; }
} // namespace

// The title begins with its own round. Then the number, and nothing else, is the one that it is told, as often as that changes.
PICTURE_TEST(JitterOrderFollowsTheUpscaler) {
	const auto order = SomeOrder();
	Title      t(order);
	auto       r = t.Run(order);
	CHECK(r.outcome == Outcome::Written && t.flushes == 1 && r.line.find("KYTY_TAA_JITTER_ORDER=0") != std::string::npos && t.loaded == t.With(order, 8));
	CHECK(r.round.Own() == 8 && r.round.Set(8, "why").empty() && t.loaded == t.With(order, 8));
	for (const uint32_t length: {33u, 19u, 73u}) {
		CHECK(r.round.Set(length, "for a trial") == "a round of " + std::to_string(length) + " frames, for a trial" && t.loaded == t.With(order, length));
		CHECK(r.round.Set(length, "for a trial").empty() && r.round.Set(0, "none").empty() && t.loaded == t.With(order, length));
	}
	CHECK(r.round.Set(8, "for the game's own TAA") == "a round of 8 frames, for the game's own TAA" && t.loaded == t.With(order, 8));
	CHECK(t.flushes == 1 && r.round.Own() == 8);

	t.loaded[32] = 7; // by somebody else, while the title runs: it is his from then on
	const auto his = t.loaded;
	CHECK(!r.round.Set(19, "").empty() && t.loaded == his && r.round.Own() == 0);
	t.loaded[32] = 8;
	CHECK(r.round.Set(19, "").empty() && t.loaded == t.With(order, 8));
}

PICTURE_TEST(JitterOrderWithoutAnEntry) {
	Title t(SomeOrder());
	auto  r = Apply(std::nullopt, kStart, t.Code());
	CHECK(r.outcome == Outcome::Nothing && r.line.empty() && r.round.Own() == 0 && r.round.Set(19, "").empty() && t.Untouched());
}

PICTURE_TEST(JitterOrderThatIsNotForThisStart) {
	const auto why = [](Start start) {
		Title t(SomeOrder());
		auto  r = t.Run(SomeOrder(), start);
		CHECK(r.outcome == Outcome::Own && r.round.Own() == 0 && r.round.Set(19, "").empty() && t.Untouched() && r.line.starts_with("the game's own order stays: "));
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
		CHECK(r.outcome == Outcome::Own && r.line == std::string("the game's own order stays: ") + why);
		CHECK(r.round.Own() == 0 && r.round.Set(19, "").empty() && t.loaded == before && t.flushes == 0);
	};
	Title other(order);
	other.file[36] = other.loaded[36] = 9;
	refused(other, order, "its code is another one at 0x1f");

	Title patched(order); // by a plan of the player's, say
	patched.loaded[33] = 9;
	refused(patched, order, "another patch changed the code at 0x1f");

	Title made_to_fit(order); // the bytes of the entry, but not those of the file
	made_to_fit.file[33] = 9;
	refused(made_to_fit, order, "another patch changed the code at 0x1f");

	for (const uint32_t length: {8u, 19u}) { // a render plan that has the like of it: its round is the player's choice
		Title before(order);
		before.loaded = before.With(order, length);
		refused(before, order, "another patch changed the code at 0x1f");
	}

	Title behind(order); // of a smaller executable
	auto  far     = order;
	far.code.rva  = static_cast<uint32_t>(behind.file.size());
	CHECK(behind.Run(far).outcome == Outcome::Own && behind.Untouched());
	far.code.rva = ~0u;
	CHECK(behind.Run(far).outcome == Outcome::Own && behind.Untouched());
	CHECK(Apply(order, kStart, {}).outcome == Outcome::Own); // no code at all

	auto aside      = order; // a number that one store could not change as a whole
	aside.number_at = 2;
	Title t(aside);
	CHECK(t.Run(aside).outcome == Outcome::Own && t.Untouched());
}

PICTURE_TEST(JitterOrderThatCannotBeFlushed) {
	Title t(SomeOrder());
	t.flush_fails = true;
	CHECK(t.Run(SomeOrder()).outcome == Outcome::Failed);
}

// PPSA38500, both versions: its code divides each frame's count by the length that it stored when its TAA was set up, 8 on this route. The changed code divides by what
// it is told, from the next frame on, whatever is stored: the title does not set its TAA up again when an upscaler starts.
PICTURE_TEST(ShippedJitterOrders) {
	int        without = 0;
	const auto shipped = Shipped(&without);
	CHECK(shipped.size() == 2 && shipped.contains("PPSA38500-01.002.001-4a8b2d1dc72d.json") && shipped.contains("PPSA38500-01.003.001-a8a89fac5b24.json"));
	CHECK(without >= 6); // the other titles stay as they are
	CHECK(shipped.begin()->second.code.rva == 0x62ecf31 && shipped.rbegin()->second.code.rva == 0x61fb671);
	for (const auto& [name, order]: shipped) {
		CHECK(order.code.len == 7 && order.own == 8);
		const Divisor own(order.code.from, order.code.len, order.code.rva);
		CHECK(own(8) == 8 && own(32) == 32);
		auto changed = order.code;
		std::memcpy(changed.to + order.number_at, &order.own, sizeof(order.own));
		const Divisor now(changed.to, order.code.len, order.code.rva);
		CHECK(now(8) == 8);
		Round round(now.Code() + order.number_at, order.own);
		for (const uint32_t told: {8u, 33u, 8u, 73u, 9u}) {
			(void)round.Set(told, "");
			for (const uint32_t stored: {8u, 18u, 32u, 72u}) CHECK(now(stored) == told);
		}
	}
}

// The number changes while another thread runs the code: it sees one of the two lengths, and the last one soon.
PICTURE_TEST(JitterOrderChangesUnderTheRunningTitle) {
	const auto order   = Shipped().begin()->second;
	auto       changed = order.code;
	std::memcpy(changed.to + order.number_at, &order.own, sizeof(order.own));
	const Divisor         code(changed.to, order.code.len, order.code.rva);
	constexpr uint32_t    kUpscaled = 33;
	Round                 round(code.Code() + order.number_at, order.own);
	std::atomic<bool>     ends {false};
	std::atomic<uint32_t> last {0}, others {0};
	std::atomic<uint64_t> runs {0};
	std::thread           title([&] {
        while (!ends) {
            const uint32_t length = code(order.own);
            if (length != order.own && length != kUpscaled) others++;
            last = length;
            runs++;
        }
    });
	const auto seen = [&](uint32_t length) {
		for (int i = 0; i < 5000 && last != length; i++) std::this_thread::sleep_for(std::chrono::microseconds(200));
		return last == length;
	};
	CHECK(seen(order.own));
	for (int i = 0; i < 200; i++) {
		(void)round.Set(kUpscaled, "");
		CHECK(seen(kUpscaled));
		(void)round.Set(order.own, "");
		CHECK(seen(order.own));
	}
	for (int i = 0; i < 200000; i++) (void)round.Set(i % 2 == 0 ? kUpscaled : order.own, "");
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
				}
			}
			seen++;
		}
	}
	CHECK(seen == 12);
}

// The places of a calculated round are the title's: each one comes in an even and in an odd frame, which it does not in a round of 8, and the one that could not be read
// is known, up to the longest round.
PICTURE_TEST(JitterOfTheCalculatedRounds) {
	const auto parities = [&](uint64_t round) { // of each place, as a sum: 1 even frames, 2 odd ones
		std::map<std::pair<float, float>, std::set<uint64_t>> frames;
		for (uint64_t f = 0; f < 2 * round; f++) frames[{Place(f, round).x, Place(f, round).y}].insert(f % 2);
		CHECK(frames.size() == round);
		std::set<size_t> kinds;
		for (const auto& [_, parity]: frames) kinds.insert(parity.size());
		return kinds;
	};
	CHECK(parities(8) == std::set<size_t> {1});
	for (const uint64_t round: {9, 19, 33, 51, 73}) {
		CHECK(parities(round) == std::set<size_t> {2});
		Picture::Adapters::Taa::JitterSequence s;
		for (uint64_t f = 0; f < 2 * round; f++) s.Add(f, Place(f, round));
		CHECK(!s.Predict(2 * round)); // the frame before the first is not known: two rounds, and one frame
		s.Add(2 * round, Place(2 * round, round));
		for (uint64_t f = 2 * round + 1; f < 4 * round; f++) {
			const auto known = s.Predict(f);
			CHECK(known && Same(*known, Place(f, round)));
		}
	}
}

// The title goes to another round by itself, in every frame of both, both ways. A jitter that could not be read is then the title's or not known, and never one of the
// former round once a frame has shown the new one; two rounds later it is known again.
PICTURE_TEST(JitterOverAChangeOfTheOrder) {
	for (const auto& [from, to]: {std::pair {8u, 19u}, {19u, 8u}}) {
		for (uint64_t change = 100; change < 100 + 8 * 19; change++) {
			const auto place = [&](uint64_t f) { return Place(f, f < change ? from : to); };
			uint64_t   shown = change; // the first frame whose place is not the one it would have had
			while (Same(Place(shown, from), Place(shown, to))) shown++;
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
	for (const auto& [from, to]: {std::pair {8u, 33u}, {33u, 19u}, {19u, 73u}, {73u, 9u}, {33u, 8u}}) {
		for (const uint64_t later: {0, 1, 3}) { // frames that were on their way
			for (uint64_t change = 400; change < 400 + from; change++) {
				const auto place = [&](uint64_t f) { return Place(f, f < change + later ? from : to); };
				for (const uint64_t missing: {change, change + later, change + later + 1, change + later + to, change + later + 2 * to + 1}) {
					Picture::Adapters::Taa::JitterSequence s;
					for (uint64_t f = change - 2 * from - 1; f < missing; f++) {
						if (f == change) s.Forget();
						s.Add(f, place(f));
					}
					if (missing == change) s.Forget();
					const auto known = s.Predict(missing);
					CHECK(known.has_value() == (missing == change + later + 2 * to + 1) && (!known || Same(*known, place(missing))));
				}
			}
		}
	}
}
