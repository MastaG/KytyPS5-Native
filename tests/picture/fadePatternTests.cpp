// loader/fadePattern: the order in which the pattern moves, and the shipped entries on the code of both versions, run as the title runs it: every level, both draws,
// every frame of the order, both ways of picking a record; what stands in the way; and that no frame gets two patterns while the upscaler changes.
#include "loader/codeRoom.h"
#include "loader/fadePattern.h"

#include "graphics/picture/titles/profileReader.h"
#include "picture/check.h"

#include <algorithm>
#include <array>
#include <asm/prctl.h>
#include <atomic>
#include <barrier>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <random>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <xbyak/xbyak.h>

using namespace Loader;
using namespace Loader::FadePattern;
using Json = nlohmann::json;

namespace {
constexpr uint32_t kQuarter = 0x000f, kHalf = 0xf00f, kThreeQuarters = 0xf0ff;
constexpr uint64_t kSpare = 0x2d00; // behind the code, as much as in both versions

// What a call finds in the registers, and leaves in them.
struct Registers {
	enum { kRax, kRcx, kRdx, kRbx, kRbp, kRsi, kRdi, kR8, kR15 = kR8 + 7, kCount };
	uint64_t r[kCount] {}, flags = 0;
	uint8_t  xmm[16][16] {};

	bool operator==(const Registers&) const = default;
};
constexpr uint64_t kCarryToOverflow = 0x8d5, kAdjust = 0x10; // the flags that instructions set; the one that a xor leaves undefined

// Calls code with every register as it is told, and tells what they are after that.
class Caller: Xbyak::CodeGenerator {
	static constexpr int kRedZone = 128, kKept = 0x5a5a0000;

public:
	Caller() {
		const Xbyak::Reg64 regs[] = {rax, rcx, rdx, rbx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15};
		for (const auto& r: {rbx, rbp, r12, r13, r14, r15}) push(r);
		push(rdi); // Registers*
		push(rsi); // the code
		mov(rax, rdi);
		for (int i = 0; i < 16; i++) movups(Xbyak::Xmm(i), ptr[rax + offsetof(Registers, xmm) + i * 16]);
		for (int i = 0; i < kRedZone; i += 8) mov(qword[rsp - 8 - kRedZone + i], kKept + i); // (behind the return address: where a function may keep values)
		push(qword[rax + offsetof(Registers, flags)]);
		popfq();
		for (int i = 1; i < Registers::kCount; i++) mov(regs[i], ptr[rax + i * 8]);
		mov(rax, ptr[rax]);
		call(ptr[rsp]);
		lea(rsp, ptr[rsp - 8 - kRedZone]);
		pushfq();
		push(rax);
		mov(rax, ptr[rsp + 24 + 8 + kRedZone]);
		for (int i = 1; i < Registers::kCount; i++) mov(ptr[rax + i * 8], regs[i]);
		for (int i = 0; i < 16; i++) movups(ptr[rax + offsetof(Registers, xmm) + i * 16], Xbyak::Xmm(i));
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
		ret();
	}
	void operator()(Registers* registers, const uint8_t* code) const { getCode<void (*)(Registers*, const uint8_t*)>()(registers, code); }
};
const Caller& Call() {
	static const Caller caller;
	return caller;
}
Registers Some(uint64_t seed) {
	std::mt19937_64 next(seed);
	Registers       some;
	for (auto& r: some.r) r = next();
	for (auto& x: some.xmm) std::memcpy(x, std::array {next(), next()}.data(), 16);
	some.flags = 0x202 | (next() & kCarryToOverflow);
	return some;
}

// The block of a thread of the title's: what it is says the byte at `flags_at`.
class Thread {
public:
	Thread(int32_t flags_at, uint8_t flags) {
		block_[kAt] = reinterpret_cast<uint64_t>(&block_[kAt]);
		std::memcpy(reinterpret_cast<uint8_t*>(&block_[kAt]) + flags_at, &flags, 1);
		CHECK(::syscall(SYS_arch_prctl, ARCH_SET_GS, &block_[kAt]) == 0);
	}
	~Thread() { ::syscall(SYS_arch_prctl, ARCH_SET_GS, 0); }
	Thread(const Thread&)            = delete;
	Thread& operator=(const Thread&) = delete;

private:
	static constexpr int kAt = 64;
	uint64_t             block_[kAt + 1] {};
};

std::array<uint16_t, Pattern::kLevels> TitlesTable() {
	std::array<uint16_t, Pattern::kLevels> table {};
	for (uint32_t i = 0; i < table.size(); i++) table[i] = static_cast<uint16_t>(i < 6 ? 0 : i < 13 ? kQuarter : i < 19 ? kHalf : i < 26 ? kThreeQuarters : 0xffff);
	return table;
}

// An executable that is empty but for what the entry names, each piece at its place and with a `ret` behind it.
class Title {
public:
	explicit Title(const Pattern& pattern): pattern_(pattern), image_(uint64_t {*std::max_element(pattern.indexes, pattern.indexes + 2)} + 4096) {
		text_ = static_cast<uint8_t*>(::mmap(nullptr, image_, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
		CHECK(text_ != MAP_FAILED);
		uint32_t last = 0;
		const auto piece = [&](uint32_t at, std::vector<uint8_t> bytes) { last = std::max<uint32_t>(last, at), pieces_[at] = std::move(bytes); };
		const auto& f = pattern.frame;
		piece(f.rva, {f.from, f.from + f.len});
		pieces_[f.rva].push_back(0xc3);
		for (const uint32_t at: pattern.reads) {
			std::vector<uint8_t> code = {0x48, 0x8d, 0x05, 0, 0, 0, 0};
			const uint32_t       way  = pattern.table - (at + 7);
			std::memcpy(code.data() + 3, &way, 4);
			code.insert(code.end(), pattern.after_read.from, pattern.after_read.from + pattern.after_read.len);
			code.push_back(0xc3);
			piece(at, code);
		}
		bytes_           = (last / 0x4000 + 2) * 0x4000 - kSpare;
		const auto table = TitlesTable();
		pieces_[pattern.table].assign(reinterpret_cast<const uint8_t*>(table.data()), reinterpret_cast<const uint8_t*>(table.data() + table.size()));
		for (const auto& [at, code]: pieces_) std::memcpy(text_ + at, code.data(), code.size());
	}
	~Title() { ::munmap(text_, image_); }
	Title(const Title&)            = delete;
	Title& operator=(const Title&) = delete;

	LoadedCode Code() {
		return {.text      = text_,
		        .bytes     = bytes_,
		        .spare     = spare,
		        .room      = &room,
		        .image     = image,
		        .read_file = [this](uint32_t at, uint8_t* to, uint32_t n) {
			        for (uint32_t i = 0; i < n; i++) to[i] = InFile(at + i);
		        },
		        .flush = [this](uint32_t, uint32_t) { return ++flushes > 0 && !flush_fails; }};
	}
	[[nodiscard]] uint8_t InFile(uint32_t at) const {
		auto next = pieces_.upper_bound(at);
		if (next == pieces_.begin()) return 0;
		const auto& [from, code] = *--next;
		return at - from < code.size() ? code[at - from] : 0;
	}
	// Every piece and what lies behind the code is as in the file.
	[[nodiscard]] bool Untouched() const {
		for (const auto& [at, code]: pieces_) {
			if (std::memcmp(text_ + at, code.data(), code.size()) != 0) return false;
		}
		return flushes == 0 && std::all_of(text_ + bytes_, text_ + bytes_ + kSpare, [](uint8_t b) { return b == 0; });
	}

	// ---- What the title does ----
	// It writes the record of a frame: true, when that is what its own code does and nothing else.
	bool Begins(int record, uint64_t seed) {
		uint8_t* const to = text_ + pattern_.records[record]; // (the frame's number, in rdx, comes of `seed`)
		std::memset(to, 0, 76);
		Registers in                 = Some(seed);
		in.r[Registers::kRsi]        = reinterpret_cast<uint64_t>(to);
		Registers out                = in;
		Call()(&out, text_ + pattern_.frame.rva);
		uint8_t want[76] {};
		std::memcpy(want, in.xmm[0], 16);
		std::memcpy(want + 72, &in.r[Registers::kRdx], 4);
		return out == in && std::memcmp(to, want, sizeof(want)) == 0;
	}
	void Index(int which, int32_t record) { __atomic_store_n(reinterpret_cast<int32_t*>(text_ + pattern_.indexes[which]), record, __ATOMIC_RELAXED); }
	// A draw at this level; `partner`: the other level's. Which pixels it gets, a nibble each.
	[[nodiscard]] Registers Draws(size_t read, uint32_t level, bool partner, uint64_t seed) const {
		Registers r            = Some(seed);
		r.r[Registers::kRsi]   = level;
		r.r[Registers::kRdi]   = partner ? 1 : 0;
		Call()(&r, text_ + pattern_.reads[read]);
		return r;
	}
	[[nodiscard]] uint16_t Pixels(size_t read, uint32_t level, bool partner) const { return static_cast<uint16_t>(Draws(read, level, partner, level).r[Registers::kRdi]); }

	uint8_t* At(uint32_t at) { return text_ + at; }
	// Another executable, not only another patch.
	void ChangeFile(uint32_t at) {
		auto& [from, code] = *--pieces_.upper_bound(at);
		code[at - from] ^= 0x10;
		text_[at] = code[at - from];
	}
	[[nodiscard]] std::vector<uint32_t> EveryByte() const {
		std::vector<uint32_t> all;
		for (const auto& [at, code]: pieces_) {
			for (uint32_t i = 0; i < code.size() - (at == pattern_.table ? 0 : 1); i++) all.push_back(at + i);
		}
		return all;
	}
	[[nodiscard]] uint32_t Bytes() const { return static_cast<uint32_t>(bytes_); }

	int  flushes     = 0;
	bool flush_fails = false;

private:
	const Pattern                            pattern_;
	std::map<uint32_t, std::vector<uint8_t>> pieces_;
	uint8_t*                                 text_ = nullptr;
	uint64_t                                 image_, bytes_ = 0;

public:
	uint64_t spare = kSpare, image = image_;
	CodeRoom room;
};

// The shipped profiles with such an entry, by their file's name.
std::map<std::string, Picture::Facts::Taa> Shipped() {
	std::map<std::string, Picture::Facts::Taa> out;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
		const std::string name = e.path().filename().string();
		if (!name.ends_with(".json") || name.ends_with(".calibration.json") || name.ends_with(".pssr.json") || name.find("-render-") != std::string::npos) continue;
		const auto p = Picture::Titles::LoadProfile(e.path().string());
		if (p.taa && p.taa->fade_pattern) out.emplace(name, *p.taa);
	}
	return out;
}
bool Has(uint16_t word, uint32_t pixel) {
	const uint32_t nibble = word >> 4 * pixel & 0xfu;
	CHECK(nibble == 0 || nibble == 0xf);
	return nibble != 0;
}
} // namespace

// Over the order each pixel is drawn as often as the level says, in even frames as in odd ones; so it is at each place of a round of 32 jitters over any four rounds.
// Each frame has the level's number of pixels, and the half level its two on a diagonal, as the title has them.
PICTURE_TEST(FadePatternOrderIsEven) {
	for (const auto& [word, pixels]: {std::pair {kQuarter, 1}, {kHalf, 2}, {kThreeQuarters, 3}}) {
		const auto drawn = [w = static_cast<uint16_t>(word)](uint32_t frame, uint32_t pixel) { return Has(Moved(w, Shift(frame)), pixel) ? 1 : 0; };
		for (uint32_t pixel = 0; pixel < 4; pixel++) {
			int even = 0, odd = 0;
			for (uint32_t f = 0; f < kFrames; f++) (f % 2 == 0 ? even : odd) += drawn(f, pixel);
			CHECK(even == 16 * pixels && odd == 16 * pixels);
			for (uint32_t f = 0; f < kFrames; f++) CHECK(drawn(f, pixel) + drawn(f + 32, pixel) + drawn(f + 64, pixel) + drawn(f + 96, pixel) == pixels);
		}
		for (uint32_t f = 0; f < kFrames; f++) {
			CHECK(drawn(f, 0) + drawn(f, 1) + drawn(f, 2) + drawn(f, 3) == pixels);
			CHECK(word != kHalf || (drawn(f, 0) == drawn(f, 3) && drawn(f, 1) == drawn(f, 2)));
		}
	}
	for (uint32_t s = 0; s < kShifts; s++) {
		for (const uint32_t word: {0u, kQuarter, kHalf, kThreeQuarters, 0xffffu}) CHECK(Moved(static_cast<uint16_t>(~word), s) == static_cast<uint16_t>(~Moved(static_cast<uint16_t>(word), s)));
	}
	CHECK(Shift(0) == 0 && Shift(kFrames) == 0 && Moved(0x4321, 0) == 0x4321 && Moved(0x4321, 1) == 0x3412 && Moved(0x4321, 2) == 0x2143);
}

// Both versions, as the title runs: two records by turns, threads of every kind. With the title's own TAA each draw is as without the change, to the last register;
// with one of Kyty's upscalers it has the frame's pixels, the same at both places, and its partner has the others.
PICTURE_TEST(FadePatternOfTheShippedTitles) {
	const auto shipped = Shipped();
	CHECK(shipped.size() == 2 && shipped.contains("PPSA38500-01.002.001-4a8b2d1dc72d.json") && shipped.contains("PPSA38500-01.003.001-a8a89fac5b24.json"));
	const auto table = TitlesTable();
	for (const auto& [name, taa]: shipped) {
		const Pattern& p = *taa.fade_pattern;
		CHECK(p.reads.size() == 2 && p.thread_mask == 0x26);
		Title                    title(p);
		std::map<int, Registers> before;
		const auto               draws = [&](int i) { return title.Draws(i % 2, i / 2 % 32, i / 64 != 0, 1000 + i); };
		{
			const Thread thread(p.thread_flags, 0);
			for (int i = 0; i < 128; i++) before[i] = draws(i);
			CHECK(title.Begins(0, 1) && title.Begins(1, 2));
		}
		auto r = Apply(p, true, title.Code());
		CHECK(r.outcome == Outcome::Written && title.flushes == 4 && !title.Untouched());
		uint32_t frame       = 0;
		uint32_t in_record[2] = {~0u, ~0u}; // the frame in each, when it has a pattern that moves
		const auto check = [&] {
			for (const uint8_t flags: {0x00, 0x01, 0x18, 0xd9, 0x02, 0x04, 0x20, 0x26, 0xff}) { // (the title asks for 2, 4 and 0x20)
				const Thread thread(p.thread_flags, flags);
				for (const int32_t record: {0, 1}) {
					const bool second = (flags & 0x26) != 0;
					title.Index(second ? 1 : 0, record), title.Index(second ? 0 : 1, 1 - record);
					const uint32_t of = in_record[record];
					for (int i = 0; i < 128; i++) {
						const auto     level = static_cast<uint32_t>(i / 2 % 32);
						const uint16_t own   = i / 64 != 0 ? static_cast<uint16_t>(~table[level]) : table[level];
						const auto     now   = draws(i);
						auto           want  = before[i];
						const uint16_t moved = of == ~0u ? own : Moved(own, Shift(of));
						CHECK(static_cast<uint16_t>(now.r[Registers::kRdi]) == moved);
						if (of != ~0u) { // the table's address and what is made of its word are others, and nothing else is
							want.r[Registers::kRax] = now.r[Registers::kRax], want.r[Registers::kRdi] = now.r[Registers::kRdi], want.flags = now.flags;
						}
						CHECK((want.flags & ~kAdjust) == (now.flags & ~kAdjust));
						want.flags = now.flags;
						CHECK(want == now);
					}
				}
			}
		};
		const auto begins = [&](bool moves) {
			frame++;
			CHECK(title.Begins(static_cast<int>(frame % 2), frame));
			in_record[frame % 2] = moves ? frame : ~0u;
		};
		check();
		for (int i = 0; i < 3; i++) begins(false), check();
		CHECK(r.follower.Follow(false).empty() && r.follower.Follow(true) == "the pattern moves from the title's frame 4, for Kyty's upscaler" && r.follower.Follow(true).empty());
		check(); // (the frames that are begun stay as they are)
		for (uint32_t i = 0; i < 2 * kFrames + 5; i++) begins(true), check();
		CHECK(r.follower.Follow(false) == "the pattern stays in its place from the title's frame " + std::to_string(frame + 1));
		check();
		for (int i = 0; i < 3; i++) begins(false), check();
		CHECK(!r.follower.Follow(true).empty());
		begins(true), check();
		// The record is written again in the same frame, also after the upscaler has changed: the frame keeps its pattern, and the next one is the next in the order.
		const auto again = [&] { return title.Begins(static_cast<int>(frame % 2), frame); };
		CHECK(again()), check();
		CHECK(!r.follower.Follow(false).empty() && again()), check();
		begins(false), check();
		CHECK(!r.follower.Follow(true).empty() && again()), check();
		begins(true), check();
		for (int i = 0; i < 3; i++) { // the number stands still, and the records take turns
			frame++;
			CHECK(title.Begins(static_cast<int>(frame % 2), 5));
			in_record[frame % 2] = frame;
			check();
		}
		CHECK(std::memcmp(title.At(p.table), table.data(), sizeof(table)) == 0 && title.flushes == 4); // the title's own table is never written
		// Another object of that kind is no record of a frame.
		title.Index(0, 0), title.Index(1, 1);
		Registers other          = Some(7), was;
		other.r[Registers::kRsi] = reinterpret_cast<uint64_t>(title.At(p.records[1] + 76));
		was                      = other;
		Call()(&other, title.At(p.frame.rva));
		CHECK(other == was);
		check(); // (the two keep what they have)
		begins(true), check(); // (and it was no frame)
	}
}

// One thread begins the next frame while others record this one and somebody changes the upscaler: all that is drawn in a frame has one pattern.
PICTURE_TEST(FadePatternOfAFrameIsOne) {
	constexpr int     kThreads = 3, kRounds = 4000;
	const Pattern     p = *Shipped().begin()->second.fade_pattern;
	Title             title(p);
	auto              r = Apply(p, true, title.Code());
	std::atomic<bool> ends {false};
	std::thread       player([&] { for (bool on = true; !ends; on = !on) (void)r.follower.Follow(on); });
	std::barrier      frame(kThreads + 1);
	uint32_t          split = 0, moved = 0, own = 0;
	uint16_t          seen[kThreads] {}, differ[kThreads] {};
	std::vector<std::thread> threads;
	for (int t = 0; t < kThreads; t++) {
		threads.emplace_back([&, t] {
			const Thread thread(p.thread_flags, 0x02);
			for (int n = 0; n < kRounds; n++) {
				frame.arrive_and_wait();
				seen[t] = title.Pixels(0, 8, false), differ[t] = 0;
				for (int i = 1; i < 12; i++) differ[t] |= static_cast<uint16_t>(title.Pixels(i % 2, 8, i % 4 >= 2) ^ (i % 4 >= 2 ? ~seen[t] : seen[t]));
				frame.arrive_and_wait();
			}
		});
	}
	CHECK(title.Begins(0, 0));
	for (int n = 0; n < kRounds; n++) {
		title.Index(1, n % 2);
		frame.arrive_and_wait();
		CHECK(title.Begins(1 - n % 2, n));
		frame.arrive_and_wait();
		for (int t = 0; t < kThreads; t++) split += differ[t] != 0 || seen[t] != seen[0];
		(seen[0] == kQuarter ? own : moved)++;
	}
	ends = true;
	player.join();
	for (auto& t: threads) t.join();
	CHECK(split == 0 && moved > 0 && own > 0);
}

// Every byte that the entry names, once in another executable and once changed by another patch; and what else stands in the way.
PICTURE_TEST(FadePatternAndOtherBytes) {
	for (const auto& [name, taa]: Shipped()) {
		const Pattern& p      = *taa.fade_pattern;
		const auto     stays = [&](auto&& change, const char* why) {
			Title title(p);
			change(title);
			const std::vector<uint8_t> behind(title.At(title.Bytes()), title.At(title.Bytes()) + kSpare);
			std::vector<uint8_t>       now;
			for (const uint32_t at: title.EveryByte()) now.push_back(*title.At(at));
			auto r = Apply(p, true, title.Code());
			CHECK(r.outcome == Outcome::Own && r.line.find(why) != std::string::npos && title.flushes == 0 && r.follower.Follow(true).empty());
			size_t i = 0;
			for (const uint32_t at: title.EveryByte()) CHECK(*title.At(at) == now[i++]);
			CHECK(std::memcmp(behind.data(), title.At(title.Bytes()), kSpare) == 0);
		};
		for (const uint32_t at: Title(p).EveryByte()) {
			const bool table = at >= p.table;
			stays([at](Title& t) { *t.At(at) ^= 1; }, table ? "its table is another one" : "another patch changed the code at 0x");
			stays([at](Title& t) { t.ChangeFile(at); }, table ? "its table is another one" : "its code is another one at 0x");
		}
		stays([](Title& t) { *t.At(t.Bytes() + 200) = 1; }, "no room behind its code");
		stays([](Title& t) { t.spare = 1000; }, "no room behind its code");
		stays([](Title& t) { t.spare = 0; }, "no room behind its code");
		stays([](Title& t) { CHECK(t.room.TakeForPlayer()); }, "a patch of the player's uses the room behind its code");
		stays([&p](Title& t) { t.image = p.indexes[0]; }, "not in the executable");

		Title off(p);
		auto  r = Apply(p, false, off.Code());
		CHECK(r.outcome == Outcome::Own && r.line.ends_with("KYTY_FADE_PATTERN_ORDER is 0") && off.Untouched() && r.follower.Follow(true).empty());
		Title fails(p);
		fails.flush_fails = true;
		CHECK(Apply(p, true, fails.Code()).outcome == Outcome::Failed);
		Title none(p);
		CHECK(Apply(std::nullopt, false, none.Code()).line.empty() && Apply(std::nullopt, true, none.Code()).line.empty() && none.Untouched());
	}
	Follower none; // before Setup, and without an entry
	CHECK(none.Follow(true).empty() && none.Follow(false).empty());
}

// The other changes that the files here have for the same executables leave this one's bytes alone.
PICTURE_TEST(FadePatternIsApartFromOtherChanges) {
	const auto at_of = [](const Json& at) { return at.is_string() ? std::stoull(at.get<std::string>(), nullptr, 16) : at.get<uint64_t>(); };
	int        plans = 0, routes = 0;
	for (const auto& [name, taa]: Shipped()) {
		const Pattern& p     = *taa.fade_pattern;
		const auto     apart = [&](uint64_t from, uint64_t bytes) {
			CHECK(from + bytes <= p.frame.rva || from >= p.frame.rva + p.frame.len);
			for (const uint32_t at: p.reads) CHECK(from + bytes <= at || from >= at + 7u + p.after_read.len);
		};
		CHECK(taa.jitter_order.has_value());
		apart(taa.jitter_order->code.rva, taa.jitter_order->code.len);
		apart(taa.jitter_order->places->code.rva, taa.jitter_order->places->code.len);
		const std::string version = name.substr(0, name.rfind('-')); // <title id>-<version>
		for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
			const std::string file = e.path().filename().string();
			std::ifstream     in(e.path());
			if (file.starts_with(version + "-render-")) {
				for (const auto& mod: Json::parse(in)["mods"]) {
					for (const auto& change: mod["memory"]) apart(at_of(change["offset"]), change["on"].get<std::string>().size() / 2);
				}
				plans++;
			} else if (file == version + ".pssr.json") {
				const Json route = Json::parse(in);
				for (const auto& at: route["compares"]) apart(at_of(at), 8);
				for (const auto& change: route["jitter_order"]) apart(at_of(change["at"]), change["to"].get<std::string>().size() / 2);
				for (const auto& span: route["unchanged"]) apart(at_of(span["at"]), span["bytes"].get<uint64_t>());
				routes++;
			}
		}
	}
	CHECK(plans == 12 && routes == 2);
}
