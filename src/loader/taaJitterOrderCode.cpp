#include "loader/codeRoom.h"
#include "loader/taaJitterOrder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <xbyak/xbyak.h>

// The two pieces of code of loader/taaJitterOrder.h, and the change of the title's.

namespace Loader::TaaJitterOrder {
namespace {
constexpr uint32_t kCodeBytes = 128, kJump = 5; // room for the generated code

class Generated: Xbyak::CodeGenerator {
public:
	Generated(uint8_t* title, const Order& order, const CodeRoom::Pieces& place)
	    : CodeGenerator(kCodeBytes, title + place.code), title_(title), order_(order), word_(reinterpret_cast<uint32_t*>(title + place.data)) {}

	// Where the title divides. rdi and the flags are nobody's behind it, and rdx is 0 before.
	const uint8_t* AtDivision() {
		const uint8_t* const begin = getCurr();
		const auto&          code  = order_.code;
		Xbyak::Label         own, even;
		for (size_t i = 0; i + sizeof(Order::kDivision) < code.len; i++) db(code.from[i]);
		mov(edx, dword[rip + static_cast<const void*>(word_)]);
		test(edx, edx);
		jns(own);
		if (order_.places) {
			cmp(dword[Xbyak::Reg64(order_.places->object) + order_.places->kind_at], order_.places->own);
			jne(own);
		}
		and_(edx, Round::kSpread - 1);
		mov(edi, edx);
		xor_(edx, edx);
		div(rdi);
		test(dl, 1); // Step
		jz(even);
		add(edx, edi);
		L(even);
		shr(edx, 1);
		if (order_.places && order_.places->first != 0) add(edx, order_.places->first);
		jmp(title_ + code.rva + code.len, T_NEAR);
		L(own);
		xor_(edx, edx);
		div(rdi);
		jmp(title_ + code.rva + code.len, T_NEAR);
		return begin;
	}
	// Where the title takes a frame's step into ecx, with the sequence in edx.
	const uint8_t* AtPlaces() {
		const uint8_t* const begin  = getCurr();
		const auto&          places = *order_.places;
		Xbyak::Label         own;
		for (int i = 0; i < places.code.len; i++) db(places.code.from[i]);
		cmp(edx, places.own);
		jne(own);
		cmp(dword[rip + static_cast<const void*>(word_)], 0);
		jge(own);
		if (places.first != 0) {
			test(ecx, ecx); // (a step from before, or what a set-up of the title's puts there)
			jz(own);
		}
		mov(edx, places.halton);
		L(own);
		jmp(title_ + places.code.rva + places.code.len, T_NEAR);
		return begin;
	}
	[[nodiscard]] uint32_t Bytes() const { return static_cast<uint32_t>(getSize()); }

private:
	uint8_t*     title_;
	const Order& order_;
	uint32_t*    word_;
};
} // namespace

Result Apply(const std::optional<Order>& order, const Start& start, const LoadedCode& code) {
	if (!order) return {};
	const auto own = [](const std::string& why) { return Result {Outcome::Own, "the game's own steps stay: " + why, {}}; };
	if (!start.wanted) return own("KYTY_TAA_JITTER_ORDER=0");
	if (start.pssr_route) return own("the upscaler gets the game's PSSR inputs, not those of its TAA");
	if (start.pro_mode) return own("on a PS5 Pro its rounds have other lengths");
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
	if (const auto why = fits(order->code); !why.empty()) return own(why);
	if (order->places) {
		if (const auto why = fits(order->places->code); !why.empty()) return own(why);
	}
	if (order->code.len < kJump || (order->places && order->places->code.len < kJump)) return own("there is no room for a jump in its code");
	const auto place = code.room->Take(code, kCodeBytes, sizeof(uint32_t));
	if (!place) return own(code.room->WhyNot());
	auto* const word = reinterpret_cast<uint32_t*>(code.text + place->data);
	*word            = Round::kOwn;
	Generated  generated(code.text, *order, *place);
	const auto rva      = [&code](const uint8_t* at) { return static_cast<uint32_t>(at - code.text); };
	const auto division = WithJump(order->code, rva(generated.AtDivision()));
	const auto places   = order->places ? std::optional(WithJump(order->places->code, rva(generated.AtPlaces()))) : std::nullopt;
	if (!code.flush(place->code, generated.Bytes()) || !Write(code, division) || (places && !Write(code, *places))) return {Outcome::Failed, "the instruction cache could not be flushed", {}};
	return {Outcome::Written, "the game's own steps, and others by the sizes while one of Kyty's upscalers runs (KYTY_TAA_JITTER_ORDER=0: the game's code as it is)",
	        Round(word, order->own, order->places.has_value())};
}

} // namespace Loader::TaaJitterOrder
