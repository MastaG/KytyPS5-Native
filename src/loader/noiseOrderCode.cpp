#include "loader/codeRoom.h"
#include "loader/noiseOrder.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>
#include <xbyak/xbyak.h>

// The generated code of loader/noiseOrder.h, and the change of the title's.

namespace Loader::NoiseOrder {
namespace {
constexpr uint32_t kCodeBytes = 128; // room for the generated code
constexpr int      kRedZone   = 128; // below the stack pointer, a function's own by the ABI: the title may have values there

// Where the title has the number in edx, once a frame: what the title does there, and then the number for the frame. Every other register and every flag stays.
class Generated: Xbyak::CodeGenerator {
public:
	Generated(uint8_t* title, const BytePatch& at, const CodeRoom::Pieces& place): CodeGenerator(kCodeBytes, title + place.code) {
		Xbyak::Label own;
		for (int i = 0; i < at.len; i++) db(at.from[i]);
		lea(rsp, ptr[rsp - kRedZone]);
		pushfq();
		push(rax);
		push(rcx);
		lea(rcx, ptr[rip + static_cast<const void*>(title + place.data)]);
		mov(eax, edx);
		sub(eax, dword[rcx + offsetof(Work, frames)]); // on to the next frame with these last three bits
		and_(eax, 7);
		add(eax, dword[rcx + offsetof(Work, frames)]);
		mov(dword[rcx + offsetof(Work, frames)], eax);
		cmp(dword[rcx + offsetof(Work, order)], 0);
		je(own);
		mov(edx, dword[rcx + offsetof(Work, order)]);
		shl(edx, std::countr_zero(kFrames));
		add(rcx, rdx);
		and_(eax, kFrames - 1);
		movzx(edx, byte[rcx + rax + offsetof(Work, number)]);
		L(own);
		pop(rcx);
		pop(rax);
		popfq();
		lea(rsp, ptr[rsp + kRedZone]);
		jmp(title + at.rva + at.len, T_NEAR);
	}
	[[nodiscard]] uint32_t Bytes() const { return static_cast<uint32_t>(getSize()); }
};
} // namespace

Result Apply(const std::optional<Picture::Facts::NoiseStep>& step, bool wanted, const LoadedCode& code) {
	const auto own = [](const std::string& why) { return Result {Outcome::Own, "the numbers of the noise stay the game's own: " + why, {}}; };
	if (!step) return {};
	if (!wanted) return own("KYTY_NOISE_ORDER is 0");
	switch (Look(code, step->at)) {
		case PatchPlace::Fits: break;
		case PatchPlace::Written:
		case PatchPlace::Changed: return own("another patch changed the code there");
		case PatchPlace::OtherCode: return own("its code is another one there");
	}
	const auto place = code.room->Take(code, kCodeBytes, sizeof(Work));
	if (!place) return own(code.room->WhyNot());

	auto* const work = new (code.text + place->data) Work {};
	for (uint32_t order = 0; order < kOrders; order++) {
		for (uint32_t f = 0; f < kFrames; f++) work->number[order][f] = Number(order, f);
	}
	const Generated generated(code.text, step->at, *place);
	if (!code.flush(place->code, generated.Bytes()) || !Write(code, WithJump(step->at, place->code))) return {Outcome::Failed, "the instruction cache could not be flushed", {}};
	return {Outcome::Written, "the numbers of the noise follow another order while one of Kyty's upscalers runs (KYTY_NOISE_ORDER=0: the game's own)", Follower(work)};
}

} // namespace Loader::NoiseOrder
