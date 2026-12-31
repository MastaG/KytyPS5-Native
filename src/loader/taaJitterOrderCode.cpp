#include "loader/taaJitterOrder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <xbyak/xbyak.h>

// The piece of code of loader/taaJitterOrder.h, and the change of the title's.

namespace Loader::TaaJitterOrder {
namespace {
constexpr uint32_t kLine = 64, kJump = 5;
constexpr int      kRedZone = 128; // what a function may keep below its stack pointer (System V ABI, 3.2.2)

class Generated: Xbyak::CodeGenerator {
public:
	Generated(uint8_t* at, const uint8_t* back, const Order& order): CodeGenerator(kLine, at) {
		Xbyak::Label own, even;
		for (size_t i = 0; i + sizeof(Order::kDivision) < order.code.len; i++) db(order.code.from[i]);
		lea(rsp, ptr[rsp - kRedZone]);
		push(rcx);
		while (reinterpret_cast<uintptr_t>(getCurr() + 1) % sizeof(uint32_t) != 0) nop();
		value_ = const_cast<uint8_t*>(getCurr()) + 1;
		mov(ecx, 0x7fffffff); // (as long as any: the title's own is written over it)
		mov(edi, ecx);
		and_(edi, Round::kSpread - 1);
		div(rdi);
		test(ecx, ecx);
		jns(own);
		test(dl, 1); // Step
		jz(even);
		add(edx, edi);
		L(even);
		shr(edx, 1);
		if (order.places && order.places->first != 0) add(edx, order.places->first);
		L(own);
		pop(rcx);
		lea(rsp, ptr[rsp + kRedZone]);
		jmp(back, T_NEAR); // (the flags are nobody's: a division leaves them undefined)
		std::memcpy(value_, &order.own, sizeof(order.own));
	}
	[[nodiscard]] uint32_t Bytes() const { return static_cast<uint32_t>(getSize()); }
	[[nodiscard]] uint8_t* Value() const { return value_; }

private:
	uint8_t* value_ = nullptr;
};
} // namespace

Result Apply(const std::optional<Order>& order, const Start& start, const LoadedCode& code) {
	if (!order) return {};
	const auto own = [](const std::string& why) { return Result {Outcome::Own, "the game's own steps stay: " + why, {}}; };
	if (!start.wanted) return own("KYTY_TAA_JITTER_ORDER=0");
	if (start.pssr_route) return own("the upscaler gets the game's PSSR inputs, not those of its TAA");
	if (start.pro_mode) return own("on a PS5 Pro its rounds have other lengths");
	auto       patch = order->code;
	const auto fits  = [&](const BytePatch& at_that) { // "" or why not
		char at[16];
		std::snprintf(at, sizeof(at), "0x%x", at_that.rva);
		switch (Look(code, at_that)) {
			case PatchPlace::Fits: return std::string();
			case PatchPlace::Written:
			case PatchPlace::Changed: return std::string("another patch changed the code at ") + at;
			case PatchPlace::OtherCode: break;
		}
		return std::string("its code is another one at ") + at;
	};
	if (const auto why = fits(patch); !why.empty()) return own(why);
	if (order->places) {
		if (const auto why = fits(order->places->code); !why.empty()) return own(why);
	}
	const uint64_t end = code.bytes + code.spare, line = end / kLine * kLine - std::min<uint64_t>(end / kLine * kLine, kLine);
	if (line < code.bytes || patch.len < kJump || !std::all_of(code.text + line, code.text + line + kLine, [](uint8_t b) { return b == 0; })) {
		return own("there is no room behind its code");
	}
	const Generated piece(code.text + line, code.text + patch.rva + patch.len, *order);
	const auto      way = static_cast<int32_t>(static_cast<int64_t>(line) - (int64_t {patch.rva} + kJump));
	std::fill(std::begin(patch.to), std::end(patch.to), uint8_t {0x90});
	patch.to[0] = 0xe9;
	std::memcpy(patch.to + 1, &way, sizeof(way));
	if (!code.flush(static_cast<uint32_t>(line), piece.Bytes()) || !Write(code, patch) || (order->places && !Write(code, order->places->code))) return {Outcome::Failed, "the instruction cache could not be flushed", {}};
	return {Outcome::Written,
	        std::to_string(order->own) + " steps in the game's order, and others by the sizes while one of Kyty's upscalers runs (KYTY_TAA_JITTER_ORDER=0: the game's code as it is)",
	        order->places ? Round(piece.Value(), order->own, code.text + order->places->code.rva + order->places->kind_at, order->places->halton) : Round(piece.Value(), order->own)};
}

} // namespace Loader::TaaJitterOrder
