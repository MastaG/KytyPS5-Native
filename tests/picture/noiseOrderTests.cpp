// loader/noiseOrder: the orders, and the shipped entries on the code of both versions, run as the title runs it: rounds of 8 and of 32, every order, a change in
// play; what stays of registers and flags; and what stands in the way.
#include "loader/noiseOrder.h"

#include "graphics/picture/titles/profileReader.h"
#include "loader/fadePattern.h"
#include "picture/check.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <random>
#include <set>
#include <sys/mman.h>
#include <vector>
#include <xbyak/xbyak.h>

using namespace Loader;
using namespace Loader::NoiseOrder;
using Picture::Facts::NoiseStep;

namespace {
constexpr uint64_t kSpare = 0x2d00; // behind the code, as much as in both versions

std::vector<NoiseStep> Shipped() {
	std::vector<NoiseStep> steps;
	for (const auto& entry: std::filesystem::directory_iterator(std::filesystem::path(KYTY_TITLE_PROFILES))) {
		if (entry.path().extension() != ".json") continue;
		const auto profile = Picture::Titles::LoadProfile(entry.path());
		if (profile.taa && profile.taa->noise_step) steps.push_back(*profile.taa->noise_step);
	}
	return steps;
}

// An executable that is empty but for the piece, with a `ret` behind it.
class Title {
public:
	explicit Title(const NoiseStep& step): step_(step), bytes((step.at.rva / 0x4000 + 2) * 0x4000 - kSpare) {
		text = static_cast<uint8_t*>(::mmap(nullptr, bytes + kSpare, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
		CHECK(text != MAP_FAILED);
		std::memcpy(text + step.at.rva, step.at.from, step.at.len);
		text[step.at.rva + step.at.len] = 0xc3;
	}
	~Title() { ::munmap(text, bytes + kSpare); }
	Title(const Title&)            = delete;
	Title& operator=(const Title&) = delete;

	LoadedCode Code() {
		return {.text      = text,
		        .bytes     = bytes,
		        .spare     = spare,
		        .image     = bytes + kSpare,
		        .read_file = [this](uint32_t at, uint8_t* to, uint32_t n) {
			        for (uint32_t i = 0; i < n; i++) to[i] = at + i - step_.at.rva < step_.at.len ? step_.at.from[at + i - step_.at.rva] : 0;
		        },
		        .flush = [this](uint32_t, uint32_t) { return !flush_fails; }};
	}

private:
	NoiseStep step_;

public:
	uint64_t bytes;
	uint64_t spare = kSpare;
	uint8_t* text  = nullptr;
	bool     flush_fails = false;
};

// Runs the title's piece with its number in edx, and compares the flags and every register but rdx and rsi with what they were; rsi is what the piece makes of it.
class Caller: Xbyak::CodeGenerator {
public:
	Caller() {
		const Xbyak::Reg64 regs[] = {rcx, rdx, rbx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15};
		for (const auto& r: {rbx, rbp, r12, r13, r14, r15}) push(r);
		push(rdi); // uint64_t[kCount]
		push(rsi); // the code
		mov(rax, rdi);
		push(qword[rax + 8 * 15]);
		popfq();
		for (int i = 0; i < 14; i++) mov(regs[i], ptr[rax + 8 + i * 8]);
		mov(rax, ptr[rax]);
		call(ptr[rsp]);
		pushfq();
		push(rax);
		mov(rax, ptr[rsp + 24]);
		for (int i = 0; i < 14; i++) mov(ptr[rax + 8 + i * 8], regs[i]);
		pop(rcx);
		mov(ptr[rax], rcx);
		pop(rcx);
		mov(ptr[rax + 8 * 15], rcx);
		add(rsp, 16);
		for (const auto& r: {r15, r14, r13, r12, rbp, rbx}) pop(r);
		ret();
	}
	uint32_t operator()(const Title& title, uint32_t at, uint32_t number) {
		static std::mt19937_64 next(7);
		uint64_t               r[16];
		for (auto& v: r) v = next();
		r[2]  = number; // rdx
		r[15] = 0x202 | (next() & 0x8d5);
		uint64_t want[16];
		std::memcpy(want, r, sizeof(r));
		want[5] = r[0] + r[1] + 0xd8; // rsi
		getCode<void (*)(uint64_t*, const uint8_t*)>()(r, title.text + at);
		want[2] = r[2];
		CHECK(std::memcmp(want, r, sizeof(r)) == 0 && r[2] >> 32 == 0);
		return static_cast<uint32_t>(r[2]);
	}
};
} // namespace

PICTURE_TEST(NoiseOrdersHaveEveryNumberAndKeepTheTurns) {
	for (const uint32_t order: {kLong, kJump}) {
		std::set<uint32_t> all;
		for (uint32_t f = 0; f < kFrames; f++) {
			all.insert(Number(order, f));
			CHECK(Number(order, f) % 4 == f % 4 && Number(order, f + kFrames) == Number(order, f));
		}
		CHECK(all.size() == kFrames && *all.rbegin() == kFrames - 1);
	}
	std::set<uint32_t> eight;
	for (uint32_t f = 0; f < kFrames; f++) eight.insert(Number(kEight, f));
	CHECK(eight.size() == 8 && *eight.rbegin() == 7);
}

PICTURE_TEST(NoiseOrderOnTheShippedCode) {
	const auto steps = Shipped();
	CHECK(steps.size() == 2);
	Caller call;
	for (const auto& step: steps) {
		for (const uint32_t round: {8u, 32u}) {
			Title title(step);
			auto  result = Apply(step, true, 0, title.Code());
			CHECK(result.outcome == Outcome::Written);
			CHECK(std::memcmp(title.text + step.at.rva + step.at.len, "\xc3", 1) == 0);
			uint32_t frame = 0;
			for (const uint32_t order: {kOwn, kEight, kLong, kJump, kOwn}) {
				CHECK(result.follower.Follow(true, order).empty() == (order == kOwn && frame == 0));
				CHECK(result.follower.Follow(true, order).empty());
				for (int i = 0; i < 100; i++, frame++) {
					const uint32_t want = order == kOwn ? frame % round : Number(order, frame);
					CHECK(call(title, step.at.rva, frame % round) == want);
				}
			}
			result.follower.Follow(true, kJump);
			CHECK(!result.follower.Follow(false, kJump).empty()); // the game's own TAA
			CHECK(call(title, step.at.rva, 5) == 5);
			CHECK(result.follower.Follow(true, 99).empty()); // no such order: the title's
		}
	}
}

PICTURE_TEST(NoiseOrderLeavesOtherCodeAlone) {
	const auto step = Shipped().front();
	const auto why  = [&](Title& title, bool wanted = true, uint64_t behind = 0) {
		const auto result = Apply(step, wanted, behind, title.Code());
		CHECK(result.outcome == Outcome::Own && title.text[step.at.rva] != 0xe9);
		return result.line;
	};
	CHECK(Apply(std::nullopt, false, 0, {}).outcome == Outcome::Nothing);
	CHECK(Apply(std::nullopt, true, 0, {}).line.find("taa.noise_step") != std::string::npos);
	{ Title t(step); CHECK(why(t, false).find("KYTY_NOISE_ORDER") != std::string::npos); }
	{ Title t(step); t.text[step.at.rva + 1] ^= 1; CHECK(why(t).find("another patch") != std::string::npos); }
	{ Title t(step); t.spare = 0x100; CHECK(why(t).find("no room") != std::string::npos); }
	{ Title t(step); CHECK(why(t, true, t.bytes + kSpare).find("no room") != std::string::npos); }
	{ Title t(step); t.text[t.bytes + kSpare - 0x1000 + 3] = 1; t.text[(t.bytes + kSpare - sizeof(Work)) / 4096 * 4096] = 1; CHECK(why(t).find("no room") != std::string::npos); }
	{ Title t(step); t.flush_fails = true; CHECK(Apply(step, true, 0, t.Code()).outcome == Outcome::Failed); }
	{ // beside the pattern of what fades, which has its room first
		Title      t(step);
		const auto code = t.Code();
		const auto end  = FadePattern::EndOfRoom(code);
		CHECK(end > t.bytes && end < t.bytes + kSpare && Apply(step, true, end, code).outcome == Outcome::Written);
		CHECK(std::all_of(t.text + t.bytes, t.text + end, [](uint8_t b) { return b == 0; }));
	}
}
