// loader/drsGrid: the sizes at every output and between all kinds of limits, in the engine's own float steps; and the generated code at both shipped places, run as the
// title runs it: every size, the way down, too long frames, both arrays, a change of the limits; what stays of registers and flags; and what stands in the way.
#include "loader/codeRoom.h"
#include "loader/drsGrid.h"
#include "loader/drsGridFile.h"

#include "picture/check.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <immintrin.h>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <random>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#include <xbyak/xbyak.h>

using namespace Loader;
using namespace Loader::DrsGrid;
using Json = nlohmann::json;

namespace {
constexpr uint64_t kSpare     = 0x2b00; // behind the code: both titles have more
constexpr int      kOutputs[] = {2160, 1800, 1440, 1080};
constexpr double   kPercentMargin = 0.0001; // that Kyty writes its percentages lower (loader/renderDrsBounds.h)

// What the engine makes of a fraction: two products in float, and a rounding up by way of the nearest whole number of -(2x + 1/2).
int Up(float x) { return -(_mm_cvtss_si32(_mm_set_ss(-0.5f - (x + x))) >> 1); }
struct Drawn {
	int  w = 0, h = 0;
	bool operator==(const Drawn&) const = default;
};
float Secondary(int output_h) { return output_h == 2160 ? 1.0f : static_cast<float>(100.0 * output_h / 2160 - kPercentMargin) / 100.0f; }
Drawn EngineDraws(float fraction, int output_h) {
	const float scale = fraction * Secondary(output_h);
	return {Up(scale * 3840.0f), Up(scale * 2160.0f)};
}
Drawn StepSize(int step) { return {128 * step, 72 * step}; }

std::vector<std::filesystem::path> Files() {
	std::vector<std::filesystem::path> out;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
		if (e.path().filename().string().ends_with(".drs.json")) out.push_back(e.path());
	}
	std::sort(out.begin(), out.end());
	return out;
}
std::vector<Place> Shipped() {
	std::vector<Place> out;
	for (const auto& path: Files()) out.push_back(ReadPlace(path).place.value());
	CHECK(out.size() == 2 && out[0].kind != out[1].kind);
	return out;
}

struct Registers {
	uint64_t r[16] {}; // by their numbers; that of rsp is not used
	uint64_t flags = 0;
	alignas(32) uint8_t ymm[16][32] {};
	bool     operator==(const Registers&) const = default;

	float& Xmm(int i) { return *reinterpret_cast<float*>(ymm[i]); }
};
// Calls code with every register as it is told, and tells what they are after that.
class Caller: Xbyak::CodeGenerator {
	static constexpr int kRedZone = 128, kKept = 0x5a5a0000;

public:
	Caller() {
		std::vector<Xbyak::Reg64> regs; // without rax and rsp
		for (int i = 1; i < 16; i++) {
			if (i != 4) regs.emplace_back(i);
		}
		for (const auto& r: {rbx, rbp, r12, r13, r14, r15}) push(r);
		push(rdi); // Registers*
		push(rsi); // the code
		mov(rax, rdi);
		for (int i = 0; i < 16; i++) vmovups(Xbyak::Ymm(i), ptr[rax + offsetof(Registers, ymm) + i * 32]);
		for (int i = 0; i < kRedZone; i += 8) mov(qword[rsp - 8 - kRedZone + i], kKept + i); // (behind the return address: where a function may keep values)
		push(qword[rax + offsetof(Registers, flags)]);
		popfq();
		for (const auto& r: regs) mov(r, ptr[rax + r.getIdx() * 8]);
		mov(rax, ptr[rax]);
		call(ptr[rsp]);
		lea(rsp, ptr[rsp - 8 - kRedZone]);
		pushfq();
		push(rax);
		mov(rax, ptr[rsp + 24 + 8 + kRedZone]);
		for (const auto& r: regs) mov(ptr[rax + r.getIdx() * 8], r);
		for (int i = 0; i < 16; i++) vmovups(ptr[rax + offsetof(Registers, ymm) + i * 32], Xbyak::Ymm(i));
		for (int i = 0; i < kRedZone; i += 8) {
			Xbyak::Label kept;
			cmp(qword[rsp + 16 + i], kKept + i);
			je(kept);
			ud2(); // the generated code wrote over what the title keeps below its stack pointer
			L(kept);
		}
		pop(rcx);
		mov(ptr[rax], rcx);
		pop(rcx);
		mov(ptr[rax + offsetof(Registers, flags)], rcx);
		add(rsp, 16 + 8 + kRedZone);
		for (const auto& r: {r15, r14, r13, r12, rbp, rbx}) pop(r);
		vzeroupper();
		ret();
	}
	void operator()(Registers* registers, const uint8_t* code) const { getCode<void (*)(Registers*, const uint8_t*)>()(registers, code); }
};

// An executable that is empty but for the piece. Its function has another content than the title's, so the entry gets the hash of this one.
class Title {
public:
	explicit Title(const Place& shipped): place(shipped), bytes((shipped.at.rva / 0x4000 + 2) * 0x4000 - kSpare) {
		text = static_cast<uint8_t*>(::mmap(nullptr, bytes + kSpare, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
		CHECK(text != MAP_FAILED);
		std::memcpy(text + place.at.rva, place.at.from, place.at.len);
		std::memcpy(text + place.next.rva, place.next.from, place.next.len);
		file_.assign(text + place.function.rva, text + place.function.rva + place.function.bytes);
		place.function.sha256 = Common::Sha256(file_);
	}
	~Title() { ::munmap(text, bytes + kSpare); }
	Title(const Title&)            = delete;
	Title& operator=(const Title&) = delete;

	LoadedCode Code() {
		return {.text      = text,
		        .bytes     = bytes,
		        .spare     = spare,
		        .room      = &room,
		        .image     = bytes + kSpare,
		        .read_file = [this](uint32_t at, uint8_t* to, uint32_t n) { std::memcpy(to, &file_[at - place.function.rva], n); },
		        .flush     = [this](uint32_t, uint32_t) { return !flush_fails; },
		        .changes   = &changes};
	}
	[[nodiscard]] bool Untouched() const {
		const auto zero = [](uint8_t b) { return b == 0; };
		return changes.empty() && text[place.at.rva] == place.at.from[0] && std::all_of(text + bytes, text + bytes + kSpare, zero);
	}

	Place                  place;
	uint64_t               bytes;
	uint64_t               spare = kSpare;
	uint8_t*               text  = nullptr;
	bool                   flush_fails = false;
	CodeRoom               room;
	std::vector<BytePatch> changes;

private:
	std::vector<uint8_t> file_;
};

// A title whose code Kyty has changed, with the engine's object beside it.
class Engine {
public:
	static constexpr int kPicture = 2; // the number of what is scaled that is the picture

	explicit Engine(const Place& shipped, bool on_heap = false): title_(shipped), on_heap_(on_heap) {
		auto result = Apply(title_.place, true, title_.Code());
		CHECK(result.outcome == Outcome::Written && title_.changes.size() == 1);
		follower                                                 = result.follower;
		title_.text[title_.place.at.rva + title_.place.at.len] = 0xc3; // (what follows is the title's own)
		if (Indexed() && on_heap) {
			const float* heap = heap_;
			std::memcpy(object_ + title_.place.heap, &heap, sizeof(heap));
		}
	}
	[[nodiscard]] bool Indexed() const { return title_.place.kind == Place::Kind::StoreIndexed; }

	float current = 1.0f;

	// One frame: the engine's clamped fraction in, what it goes on with out. Everything else has to stay.
	float Frame(float wish, bool too_long = false, int number = kPicture) {
		static const Caller    call;
		static std::mt19937_64 next(11);
		const Place&           p = title_.place;
		Registers              r;
		for (auto& v: r.r) v = next();
		for (auto& y: r.ymm) {
			for (int i = 0; i < 32; i += 8) {
				const uint64_t v = next();
				std::memcpy(y + i, &v, 8);
			}
		}
		r.flags          = 0x202 | (next() & 0x8d5);
		r.r[p.panic]     = (next() & ~uint64_t {1}) | (too_long ? 1 : 0);
		r.r[p.object]    = reinterpret_cast<uint64_t>(object_);
		std::memset(&r.ymm[0][16], 0, 16); // (as the engine's last instruction leaves it)
		float kept[4] = {0.25f, 0.25f, 0.25f, 0.25f};
		if (Indexed()) {
			float* const from = on_heap_ ? heap_ : reinterpret_cast<float*>(object_ + p.current);
			for (int i = 0; i < 4; i++) from[i] = 0.4f;
			from[kPicture]  = current;
			r.r[p.budget]   = (next() << 32) | static_cast<uint32_t>(number);
			r.r[p.picture]  = (next() << 32) | static_cast<uint32_t>(kPicture);
			r.r[0]          = reinterpret_cast<uint64_t>(kept);
			r.r[1]          = static_cast<uint64_t>(number);
			r.Xmm(0)        = wish;
		} else {
			std::memcpy(object_ + p.current, &current, sizeof(current));
			// The blend takes the lower limit, in xmm3, where the sign of xmm1 is set.
			const bool  low  = (next() & 1) != 0;
			const float sign = low ? -1.0f : 1.0f;
			r.Xmm(low ? 3 : 0) = wish;
			r.Xmm(1)           = sign;
		}
		Registers want = r;
		if (!Indexed()) {
			for (int lane = 0; lane < 4; lane++) {
				if ((r.ymm[1][lane * 4 + 3] & 0x80) != 0) std::memcpy(&want.ymm[0][lane * 4], &r.ymm[3][lane * 4], 4);
			}
		}
		call(&r, title_.text + p.at.rva);
		const float out = r.Xmm(0);
		want.Xmm(0)     = out;
		CHECK(std::memcmp(&r, &want, sizeof(r)) == 0);
		if (Indexed()) {
			for (int i = 0; i < 4; i++) CHECK(std::bit_cast<uint32_t>(kept[i]) == std::bit_cast<uint32_t>(i == number ? out : 0.25f));
		}
		return out;
	}
	Follower follower;

private:
	Title                title_;
	bool                 on_heap_;
	alignas(64) uint8_t  object_[0x200] {};
	float                heap_[4] {};
};

// The rule once more, in words of its own.
float Rule(const Steps& s, float wish, float current, bool too_long) {
	const auto at = [&s](float fraction) { return fraction >= s.top ? s.last : static_cast<int>(std::floor(fraction * s.count + static_cast<float>(kTolerance))); };
	int        k  = at(wish);
	if (!too_long && at(current) == k + 1 && wish * s.count + static_cast<float>(kTolerance) - static_cast<float>(k) > 0.75f) k++;
	return s.fraction[std::clamp(k, s.first, s.last)];
}
} // namespace

PICTURE_TEST(DrsGridSizesAreExact) {
	for (const int output : kOutputs) {
		const auto s = StepsFor({100.0 * 72 / output, 100, output});
		CHECK(s && s->first == 1 && s->last == output / 72 && s->fraction[s->last] == 1.0f);
		CHECK((EngineDraws(1.0f, output) == Drawn {output * 16 / 9, output})); // the whole output has no pixel more
		for (int k = 1; k <= s->last; k++) {
			CHECK(EngineDraws(s->fraction[k], output) == StepSize(k));
			CHECK((Drawn {s->Width(k), s->Lines(k)}) == StepSize(k));
			// The engine takes the lower of this and its upper limit, which is the same step in percent.
			const double percent = 100.0 * k / s->last - (k < s->last ? kPercentMargin : 0);
			CHECK(EngineDraws(std::min(s->fraction[k], static_cast<float>(percent) / 100.0f), output) == StepSize(k));
			const auto at = StepsFor({percent, percent, output});
			CHECK(at && at->first == k && at->last == k && at->fraction[k] == s->fraction[k]);
		}
	}
	// Past the highest step it is that one's fraction: never 0, which would be a picture of no size.
	for (const auto& limits: {Limits {40, 60, 2160}, Limits {50, 100, 1440}, Limits {40, 55, 2160}}) {
		const auto s = StepsFor(limits);
		CHECK(s && std::all_of(s->fraction + s->last, std::end(s->fraction), [&s](float f) { return f == s->top && f > 0; }));
	}
	// Without the margin: the reason for it.
	CHECK((EngineDraws(static_cast<float>(25 / 30.0 * 100) / 100.0f, 2160) == Drawn {3201, 1801}));
}

PICTURE_TEST(DrsGridLimitsThatAreNoSteps) {
	const auto console = StepsFor({41.666f, 60.0f, 2160}); // as the engine has them, in float
	CHECK(console && console->first == 12 && console->last == 18);
	CHECK((EngineDraws(console->fraction[12], 2160) == Drawn {1600, 900}) && EngineDraws(console->fraction[13], 2160) == StepSize(13));
	CHECK(EngineDraws(console->fraction[18], 2160) == StepSize(18));
	const auto top = StepsFor({40, 55, 2160}); // 16.5 steps
	CHECK(top && top->first == 12 && top->last == 17 && (EngineDraws(top->fraction[17], 2160) == Drawn {2112, 1188}));
	const auto between = StepsFor({41, 42, 2160}); // 12.3 and 12.6
	CHECK(between && between->first == 12 && between->last == 13 && between->fraction[12] < between->fraction[13]);
	// They cross: the engine never draws above the upper one.
	const auto crossed = StepsFor({60, 41.666, 2160});
	CHECK(crossed && crossed->last == 13 && (EngineDraws(crossed->fraction[13], 2160) == Drawn {1600, 900}) && crossed->first <= crossed->last);
	CHECK(crossed->fraction[crossed->first] == crossed->fraction[crossed->last]);
	const auto steps_crossed = StepsFor({60, 40, 2160});
	CHECK(steps_crossed && steps_crossed->first == 12 && steps_crossed->last == 12);
	// None that Kyty has steps for.
	for (const auto& none: {Limits {50, 120, 2160}, Limits {50, 100, 2100}, Limits {50, 100, 0}, Limits {50, 100, 4320}, Limits {0, 0, 2160}, Limits {1, 100, 2160},
	                        Limits {std::nan(""), 100, 2160}, Limits {50, std::nan(""), 2160}}) CHECK(!StepsFor(none));
}

PICTURE_TEST(DrsGridOnTheShippedCode) {
	std::mt19937                          next(3);
	std::uniform_real_distribution<float> any(0.0f, 1.0f);
	for (const auto& place: Shipped()) {
		for (const bool on_heap: {false, true}) {
			Engine engine(place, on_heap);
			CHECK(engine.Frame(0.51234f) == 0.51234f); // no limits known yet: as the engine has it
			double now = 0;
			for (const int output: kOutputs) {
				CHECK(!engine.follower.Follow({100.0 * 72 / output, 100, output}, true, now++).empty());
				const auto s = *StepsFor({100.0 * 72 / output, 100, output});
				for (int k = 1; k <= s.last; k++) { // up and down over every size, each kept by what it became
					for (const float wish: {s.fraction[k], static_cast<float>(100.0 * k / s.last) / 100.0f, static_cast<float>(100.0 * k / s.last - kPercentMargin) / 100.0f}) {
						for (const bool too_long: {false, true}) {
							engine.current = s.fraction[k];
							CHECK(engine.Frame(wish, too_long) == s.fraction[k]);
							engine.current = 1.0f;
							const float down = engine.Frame(wish, too_long);
							CHECK(down == s.fraction[k] && EngineDraws(down, output) == StepSize(k));
						}
					}
				}
				for (int i = 0; i < 4000; i++) {
					const float wish = std::max(any(next), s.fraction[1]);
					engine.current   = i % 3 == 0 ? any(next) : s.fraction[1 + next() % static_cast<unsigned>(s.last)];
					const bool  too_long = i % 5 == 0;
					const float out      = engine.Frame(wish, too_long);
					CHECK(out == Rule(s, wish, engine.current, too_long));
					const auto  drawn = EngineDraws(out, output);
					CHECK(drawn.h % 72 == 0 && drawn.w % 128 == 0 && drawn == StepSize(drawn.h / 72));
				}
			}
		}
	}
}

PICTURE_TEST(DrsGridKeepsASizeOnTheWayDown) {
	for (const auto& place: Shipped()) {
		Engine engine(place);
		engine.follower.Follow({10, 100, 2160}, true, 0);
		const auto s = *StepsFor({10, 100, 2160});
		const auto at = [&](double steps, bool too_long = false) { return engine.Frame(static_cast<float>(steps / 30), too_long); };
		engine.current = s.fraction[16];
		CHECK(at(15.99 - 1.0 / 64) == s.fraction[16] && at(15.8) == s.fraction[16]);
		CHECK(at(15.7) == s.fraction[15] && at(14.9) == s.fraction[14]);
		CHECK(at(15.99 - 1.0 / 64, true) == s.fraction[15] && at(15.8, true) == s.fraction[15]); // too long: at once
		CHECK(at(16.9) == s.fraction[16] && at(17.01) == s.fraction[17] && at(19.9) == s.fraction[19]);
		engine.current = s.fraction[15];
		CHECK(at(15.8) == s.fraction[15]); // it does not go up for it
		CHECK(engine.Frame(std::numeric_limits<float>::quiet_NaN()) == s.fraction[s.first]);
	}
}

PICTURE_TEST(DrsGridStaysWithinTheLimits) {
	for (const auto& place: Shipped()) {
		Engine engine(place);
		engine.follower.Follow({41.666f, 60.0f, 2160}, true, 0);
		const float low = 41.666f / 100.0f, high = 60.0f / 100.0f;
		for (const bool too_long: {false, true}) {
			engine.current = engine.Frame(low, too_long);
			CHECK((EngineDraws(engine.current, 2160) == Drawn {1600, 900}) && engine.Frame(low, too_long) == engine.current); // it stays there
			CHECK((EngineDraws(engine.Frame(12.9f / 30, too_long), 2160) == Drawn {1600, 900}));
			CHECK(EngineDraws(engine.Frame(13.0f / 30, too_long), 2160) == StepSize(13));
			CHECK(EngineDraws(engine.Frame(high, too_long), 2160) == StepSize(18));
		}
		// The engine still has the limits of before for a frame.
		CHECK((EngineDraws(engine.Frame(0.3f), 2160) == Drawn {1600, 900}) && EngineDraws(engine.Frame(1.0f), 2160) == StepSize(18));
		// An upper limit that is no step is reached, and not passed.
		engine.follower.Follow({40, 55, 2160}, true, 1);
		CHECK((EngineDraws(engine.Frame(0.55f), 2160) == Drawn {2112, 1188}) && EngineDraws(engine.Frame(0.549f), 2160) == StepSize(16));
		// The two cross.
		engine.follower.Follow({60, 40, 2160}, true, 2);
		CHECK(EngineDraws(engine.Frame(0.6f), 2160) == StepSize(12) && EngineDraws(engine.Frame(0.4f), 2160) == StepSize(12));
	}
}

PICTURE_TEST(DrsGridLeavesTheEnginesOtherFractions) {
	for (const auto& place: Shipped()) {
		if (place.kind != Place::Kind::StoreIndexed) continue;
		Engine engine(place);
		engine.follower.Follow({10, 100, 2160}, true, 0);
		for (const int number: {0, 1, 3}) CHECK(engine.Frame(0.51234f, false, number) == 0.51234f);
		CHECK(engine.Frame(0.51234f) != 0.51234f);
	}
}

PICTURE_TEST(DrsGridSaysWhatTheSizesDo) {
	const auto has = [](const std::string& line, const char* text) { return line.find(text) != std::string::npos; };
	for (const auto& place: Shipped()) {
		Engine     engine(place);
		const auto follow = [&](Limits limits, bool wanted, double seconds) { return engine.follower.Follow(limits, wanted, seconds); };
		CHECK(engine.follower.Follows() && !Follower().Follows() && Follower().Follow({40, 60, 2160}, true, 0).empty());
		CHECK(follow({0, 0, 2160}, true, 0).empty()); // not read yet
		CHECK(has(follow({41.666f, 60, 2160}, true, 1), "1600x900 to 2304x1296"));
		CHECK(follow({41.666f, 60, 2160}, true, 2).empty());
		const auto s   = *StepsFor({41.666f, 60, 2160});
		engine.current = s.fraction[18];
		for (const int k: {18, 17, 17, 16, 17}) engine.current = engine.Frame(s.fraction[k]), engine.current = s.fraction[k];
		engine.Frame(0.5f);
		CHECK(follow({41.666f, 60, 2160}, true, 30).empty()); // half a minute is not over
		const auto line = follow({41.666f, 60, 2160}, true, 31.5);
		CHECK(has(line, "6 frames, 4 changes of size, 0 frames at none of the steps") && has(line, "1152 1224 1296;") && has(line, "50.000 %") && has(line, "1920x1080"));
		engine.Frame(0.5f);
		CHECK(follow({41.666f, 60, 2160}, true, 62).empty()); // the size stands still
		engine.current = 0.5123f; // a size that did not go through here
		engine.Frame(0.5f);
		CHECK(has(follow({41.666f, 60, 2160}, true, 93), "1 frames at none of the steps"));
		// The switch, in play.
		CHECK(has(follow({41.666f, 60, 2160}, false, 94), "KYTY_RENDER_DRS_GRID=0") && engine.Frame(0.5123f) == 0.5123f);
		CHECK(has(follow({41.666f, 60, 2160}, true, 95), "1600x900") && EngineDraws(engine.Frame(0.5123f), 2160) == StepSize(15));
		CHECK(has(follow({50, 130, 2160}, true, 96), "no steps") && engine.Frame(0.5123f) == 0.5123f);
		// The log has an end.
		int lines = 0;
		for (int i = 0; i < 1000; i++) lines += follow({41.666f, i % 2 == 0 ? 60.0 : 80.0, 2160}, true, 97).empty() ? 0 : 1;
		CHECK(lines > 200 && lines < 240);
	}
}

PICTURE_TEST(DrsGridLeavesOtherCodeAlone) {
	const auto why = [](Title& title, bool wanted = true) {
		const auto result = Apply(title.place, wanted, title.Code());
		CHECK(result.outcome == Outcome::Own && title.changes.empty() && !result.follower.Follows());
		return result.line;
	};
	CHECK(Apply(std::nullopt, true, {}).outcome == Outcome::Nothing && Apply(std::nullopt, true, {}).line.empty());
	for (const auto& shipped: Shipped()) {
		const auto& [function, bytes, sha256] = shipped.function;
		{ Title t(shipped); CHECK(why(t, false).find("KYTY_RENDER_DRS_GRID") != std::string::npos && t.Untouched()); }
		for (const uint32_t at: {shipped.at.rva + 1, shipped.next.rva + 1}) {
			Title t(shipped);
			t.text[at] ^= 1;
			CHECK(why(t).find("another patch") != std::string::npos && t.Untouched());
		}
		{ Title t(shipped); t.place.at.from[1] ^= 1; CHECK(why(t).find("another one there") != std::string::npos); }
		for (const uint32_t at: {function, function + bytes - 1}) {
			Title t(shipped);
			t.text[at] ^= 1;
			CHECK(why(t).find("the function there is another one") != std::string::npos && t.Untouched());
		}
		{ Title t(shipped); t.spare = 0x100; CHECK(why(t).find("no room") != std::string::npos && t.Untouched()); }
		{ Title t(shipped); CHECK(t.room.TakeForPlayer() && why(t).find("a patch of the player's") != std::string::npos && t.Untouched()); }
		{ Title t(shipped); t.flush_fails = true; CHECK(Apply(t.place, true, t.Code()).outcome == Outcome::Failed); }
	}
}

PICTURE_TEST(DrsGridFilesAreReadInFull) {
	std::ifstream     readme_file(std::string(KYTY_TITLE_PROFILES) + "/README.md");
	const std::string readme {std::istreambuf_iterator<char>(readme_file), std::istreambuf_iterator<char>()};
	const auto        read = [](const Json& root) {
		const auto path = std::filesystem::temp_directory_path() / ("kyty-drs-grid-" + std::to_string(::getpid()) + ".json");
		std::ofstream(path) << root.dump();
		auto file = ReadPlace(path);
		std::filesystem::remove(path);
		return file;
	};
	for (const auto& path: Files()) {
		const auto file = ReadPlace(path);
		if (!file.place) std::fprintf(stderr, "%s: %s\n", path.c_str(), file.problem.c_str());
		CHECK(file.place && path.filename().string() == file.title_id + "-" + file.version + ".drs.json");
		std::ifstream in(path);
		const Json    root = Json::parse(in);
		CHECK(root["game"]["sha256"].get<std::string>().size() == 64);
		CHECK(read(root).place.has_value());
		// Each field is needed, and a number of another kind is no number.
		const auto broken = [&](const Json::json_pointer& at, const std::string& name) {
			Json without = root, wrong = root;
			without[at.parent_pointer()].erase(name);
			wrong[at] = Json::array();
			for (const auto& bad: {read(without), read(wrong)}) CHECK(!bad.place && bad.problem.find("\"" + name + "\"") != std::string::npos);
		};
		for (const char* name: {"schema", "schema_version"}) broken(Json::json_pointer(std::string("/") + name), name);
		for (const auto& [name, value]: root["drs_grid"].items()) {
			CHECK(readme.find("`drs_grid." + name + (value.is_object() ? "." : "`")) != std::string::npos);
			if (!value.is_object()) broken(Json::json_pointer("/drs_grid/" + name), name);
		}
		for (const auto& [name, value]: root["drs_grid"]["function"].items()) {
			CHECK(readme.find("`drs_grid.function." + name + "`") != std::string::npos);
			broken(Json::json_pointer("/drs_grid/function/" + name), name);
		}
		const auto with = [&](const char* name, const Json& value) {
			Json other              = root;
			other["drs_grid"][name] = value;
			return read(other);
		};
		for (const int reg: {0, 1, 2, 4, 16}) CHECK(!with("object", reg).place && !with("panic", reg).place); // (those the generated code uses)
		CHECK(!with("from", "90909090").place && !with("at", "0x10").place && !with("kind", "other").place); // too short for a jump; outside the function
	}
	CHECK(!read(Json::array()).place && !ReadPlace("/nonexistent").place);
}
