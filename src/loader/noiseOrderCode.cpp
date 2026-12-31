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
constexpr uint32_t kLine = 64, kPage = 4096;
constexpr uint32_t kCodeBytes = 128; // room for the generated code
constexpr uint32_t kJumpBytes = 5;

// From the end of the page: the last page that has room for what is written every frame, and the code in the page before.
struct Place {
	uint32_t code = 0, work = 0;
	bool     free = false;
};
Place PlaceBehind(const LoadedCode& code, uint64_t behind) {
	const uint64_t end = code.bytes + code.spare;
	if (end < sizeof(Work)) return {};
	const uint64_t work = (end - sizeof(Work)) / kPage * kPage;
	if (work < kCodeBytes || work - kCodeBytes < std::max((code.bytes + kLine - 1) / kLine * kLine, behind)) return {};
	const uint64_t at = work - kCodeBytes;
	return {.code = static_cast<uint32_t>(at),
	        .work = static_cast<uint32_t>(work),
	        .free = std::all_of(code.text + at, code.text + work + sizeof(Work), [](uint8_t b) { return b == 0; })};
}

// Where the title has the number in edx, once a frame: what the title does there, and then the number for the frame. Every other register and every flag stays.
class Generated: Xbyak::CodeGenerator {
public:
	Generated(uint8_t* title, const BytePatch& at, const Place& place): CodeGenerator(kCodeBytes, title + place.code) {
		Xbyak::Label own;
		for (int i = 0; i < at.len; i++) db(at.from[i]);
		pushfq();
		push(rax);
		push(rcx);
		lea(rcx, ptr[rip + static_cast<const void*>(title + place.work)]);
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
		jmp(title + at.rva + at.len, T_NEAR);
	}
	[[nodiscard]] uint32_t Bytes() const { return static_cast<uint32_t>(getSize()); }
};
} // namespace

Result Apply(const std::optional<Picture::Facts::NoiseStep>& step, bool wanted, uint64_t behind, const LoadedCode& code) {
	const auto own = [](const std::string& why) { return Result {Outcome::Own, "the numbers of the noise stay the game's own: " + why, {}}; };
	if (!step) return wanted ? own("the title's profile has no taa.noise_step") : Result {};
	if (!wanted) return own("KYTY_NOISE_ORDER is not set");
	switch (Look(code, step->at)) {
		case PatchPlace::Fits: break;
		case PatchPlace::Written:
		case PatchPlace::Changed: return own("another patch changed the code there");
		case PatchPlace::OtherCode: return own("its code is another one there");
	}
	const Place place = PlaceBehind(code, behind);
	if (!place.free) return own("there is no room behind its code");

	auto* const work = new (code.text + place.work) Work {};
	for (uint32_t order = 0; order < kOrders; order++) {
		for (uint32_t f = 0; f < kFrames; f++) work->number[order][f] = Number(order, f);
	}
	const Generated generated(code.text, step->at, place);
	BytePatch       jump = step->at;
	const auto      way  = static_cast<int32_t>(static_cast<int64_t>(place.code) - (static_cast<int64_t>(jump.rva) + kJumpBytes));
	std::fill(std::begin(jump.to), std::end(jump.to), uint8_t {0x90});
	jump.to[0] = 0xe9;
	std::memcpy(jump.to + 1, &way, sizeof(way));
	if (!code.flush(place.code, generated.Bytes()) || !Write(code, jump)) return {Outcome::Failed, "the instruction cache could not be flushed", {}};
	return {Outcome::Written, "the numbers of the noise can follow another order while one of Kyty's upscalers runs (KYTY_NOISE_ORDER)", Follower(work)};
}

} // namespace Loader::NoiseOrder
