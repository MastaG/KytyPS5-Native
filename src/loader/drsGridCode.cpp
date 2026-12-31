#include "loader/codeRoom.h"
#include "loader/drsGrid.h"

#include <cstddef>
#include <cstdio>
#include <new>
#include <xbyak/xbyak.h>

// The generated code of loader/drsGrid.h, the change of the title's, and what the log says of the sizes.

namespace Loader::DrsGrid {
namespace {
constexpr uint32_t kCodeBytes = 512; // room for the generated code
constexpr int      kRedZone   = 128; // below the stack pointer, a function's own by the ABI: the title may have values there
constexpr int      kVectors   = 96;  // three of 32 bytes

// Takes the fraction in xmm0 to one of the sizes. Every other register and every flag stays.
class Generated: Xbyak::CodeGenerator {
public:
	Generated(uint8_t* title, const Place& place, const CodeRoom::Pieces& room): CodeGenerator(kCodeBytes, title + room.code), work_(title + room.data) {
		using Xbyak::Reg32, Xbyak::Reg64;
		const Reg64  object(place.object);
		Xbyak::Label out, other, counted, no_keep;

		if (place.kind == Place::Kind::AfterClamp) Titles(place.at);
		lea(rsp, ptr[rsp - kRedZone]);
		pushfq();
		push(rax);
		push(rcx);
		push(rdx);
		lea(rsp, ptr[rsp - kVectors]);
		vmovups(ptr[rsp], ymm1);
		vmovups(ptr[rsp + 32], ymm2);
		vmovups(ptr[rsp + 64], ymm3);

		// xmm1: the fraction in use.
		if (place.kind == Place::Kind::StoreIndexed) {
			cmp(Reg32(place.budget), Reg32(place.picture));
			jne(out, T_NEAR);
			lea(rax, ptr[object + place.current]);
			if (place.heap != 0) { // (the array is there instead, when the engine has made one)
				mov(rcx, ptr[object + place.heap]);
				test(rcx, rcx);
				cmovne(rax, rcx);
			}
			movsxd(rcx, Reg32(place.budget));
			vmovss(xmm1, ptr[rax + rcx * 4]);
		} else {
			vmovss(xmm1, ptr[object + place.current]);
		}
		// rcx: the steps.
		mov(ecx, dword[At(offsetof(Work, set))]);
		test(ecx, ecx);
		jz(out, T_NEAR);
		imul(ecx, ecx, sizeof(Steps));
		lea(rax, ptr[At(offsetof(Work, sets))]);
		lea(rcx, ptr[rax + rcx - static_cast<int>(sizeof(Steps))]);

		// What the last frame's fraction was.
		StepOf(xmm1, edx);
		inc(dword[At(offsetof(Work, frames))]);
		cmp(edx, kMostSteps);
		ja(other);
		vucomiss(xmm1, ptr[rcx + rdx * 4 + offsetof(Steps, fraction)]);
		jp(other);
		jne(other);
		bts(dword[rcx + offsetof(Steps, seen)], edx);
		cmp(edx, dword[At(offsetof(Work, used))]);
		je(counted);
		mov(dword[At(offsetof(Work, used))], edx);
		inc(dword[At(offsetof(Work, changes))]);
		jmp(counted);
		L(other);
		inc(dword[At(offsetof(Work, other))]);
		L(counted);

		// What this one's is to be: eax, with the wish in steps in xmm2.
		StepOf(xmm0, eax);
		test(Reg32(place.panic), 1);
		jnz(no_keep);
		dec(edx);
		cmp(edx, eax);
		jne(no_keep); // (the size in use is not the next one up)
		vcvtsi2ss(xmm3, xmm3, eax);
		vsubss(xmm2, xmm2, xmm3);
		vucomiss(xmm2, ptr[At(offsetof(Work, keep_from))]);
		jbe(no_keep);
		inc(eax);
		L(no_keep);
		cmp(eax, dword[rcx + offsetof(Steps, first)]);
		cmovl(eax, dword[rcx + offsetof(Steps, first)]);
		cmp(eax, dword[rcx + offsetof(Steps, last)]);
		cmovg(eax, dword[rcx + offsetof(Steps, last)]);
		mov(dword[At(offsetof(Work, step))], eax);
		vmovss(ptr[At(offsetof(Work, wish))], xmm0);
		vmovss(xmm1, ptr[rcx + rax * 4 + offsetof(Steps, fraction)]);
		vmovss(xmm0, xmm0, xmm1);

		L(out);
		vmovups(ymm1, ptr[rsp]);
		vmovups(ymm2, ptr[rsp + 32]);
		vmovups(ymm3, ptr[rsp + 64]);
		lea(rsp, ptr[rsp + kVectors]);
		pop(rdx);
		pop(rcx);
		pop(rax);
		popfq();
		lea(rsp, ptr[rsp + kRedZone]);
		if (place.kind == Place::Kind::StoreIndexed) Titles(place.at);
		jmp(title + place.at.rva + place.at.len, T_NEAR);
	}
	[[nodiscard]] uint32_t Bytes() const { return static_cast<uint32_t>(getSize()); }

private:
	void Titles(const BytePatch& at) {
		for (int i = 0; i < at.len; i++) db(at.from[i]);
	}
	[[nodiscard]] Xbyak::RegRip At(size_t offset) const { return rip + static_cast<const void*>(work_ + offset); }
	// The step at or below a fraction; xmm2: the fraction in steps, with the tolerance. What is no number becomes less than any step.
	void StepOf(const Xbyak::Xmm& fraction, const Xbyak::Reg32& step) {
		vmulss(xmm2, fraction, ptr[rcx + offsetof(Steps, count)]);
		vaddss(xmm2, xmm2, ptr[At(offsetof(Work, tolerance))]);
		vcvttss2si(step, xmm2);
		vucomiss(fraction, ptr[rcx + offsetof(Steps, top)]);
		cmovae(step, dword[rcx + offsetof(Steps, last)]);
	}

	const uint8_t* work_;
};

std::string SizeOf(const Steps& steps, int step) { return std::to_string(steps.Width(step)) + "x" + std::to_string(steps.Lines(step)); }
template <class T>
T Counted(const T& at) {
	T value;
	__atomic_load(&at, &value, __ATOMIC_RELAXED);
	return value;
}
} // namespace

std::string Follower::Follow(const Limits& limits, bool wanted, double seconds) {
	if (work_ == nullptr) return {};
	const auto published = Publish(limits, wanted);
	const auto counted   = Count(seconds);
	return published + (published.empty() || counted.empty() ? "" : "; ") + counted;
}

std::string Follower::Publish(const Limits& limits, bool wanted) {
	if (limits.min <= 0 || limits.max <= 0 || (limits == limits_ && wanted == wanted_)) return {}; // (0: not read)
	limits_ = limits, wanted_ = wanted;
	const auto     steps = wanted ? StepsFor(limits) : std::nullopt;
	const uint32_t next  = steps ? 3 - std::max(work_->set, 1u) : 0;
	if (steps) work_->sets[next - 1] = *steps; // (the one that does not count)
	__atomic_store_n(&work_->set, next, __ATOMIC_RELEASE);
	if (published_++ >= kMostLines) return {};
	if (!steps) return wanted ? "any size, since these limits have no steps" : "any size (KYTY_RENDER_DRS_GRID=0)";
	return "sizes from " + SizeOf(*steps, steps->first) + " to " + SizeOf(*steps, steps->last) + " in steps of 128x72, of " + std::to_string(limits.output_h) + " lines";
}

std::string Follower::Count(double seconds) {
	if (work_->set == 0 || seconds < next_) return {};
	next_                  = seconds + kEvery;
	const uint32_t frames  = Counted(work_->frames), changes = Counted(work_->changes), other = Counted(work_->other);
	const uint32_t passed  = frames - frames_, moved = changes - changes_, off = other - other_;
	frames_ = frames, changes_ = changes, other_ = other;
	if ((moved == 0 && off == 0) || counted_++ >= kMostLines) return {}; // (a size that stands still needs no line)
	const Steps& steps = work_->sets[work_->set - 1];
	const auto   step  = std::clamp<int>(static_cast<int>(Counted(work_->step)), steps.first, steps.last);
	const auto   seen  = Counted(steps.seen);
	std::string  lines;
	for (int k = 1; k <= kMostSteps; k++) {
		if ((seen >> k & 1) != 0) lines += " " + std::to_string(steps.Lines(k));
	}
	char wish[32];
	std::snprintf(wish, sizeof(wish), "%.3f", 100.0 * Counted(work_->wish));
	return std::to_string(passed) + " frames, " + std::to_string(moved) + " changes of size, " + std::to_string(off) + " frames at none of the steps; lines so far:" + lines +
	       "; now the engine wants " + wish + " % and gets " + SizeOf(steps, step);
}

Result Apply(const std::optional<Place>& place, bool wanted, const LoadedCode& code) {
	const auto own = [](const std::string& why) { return Result {Outcome::Own, "the render size stays the engine's own: " + why, {}}; };
	if (!place) return {};
	if (!wanted) return own("KYTY_RENDER_DRS_GRID is 0");
	for (const auto& bytes: {place->at, place->next}) {
		switch (Look(code, bytes)) {
			case PatchPlace::Fits: break;
			case PatchPlace::Written:
			case PatchPlace::Changed: return own("another patch changed the code there");
			case PatchPlace::OtherCode: return own("its code is another one there");
		}
	}
	const auto& [at, bytes, sha256] = place->function;
	if (!code.Has(at, bytes) || Common::Sha256({code.text + at, bytes}) != sha256) return own("the function there is another one");
	const auto room = code.room->Take(code, kCodeBytes, sizeof(Work));
	if (!room) return own(code.room->WhyNot());

	auto* const     work = new (code.text + room->data) Work {};
	const Generated generated(code.text, *place, *room);
	if (!code.flush(room->code, generated.Bytes()) || !Write(code, WithJump(place->at, room->code))) return {Outcome::Failed, "the instruction cache could not be flushed", {}};
	return {Outcome::Written, "the render size goes in steps of 128x72 as soon as the title's limits are known (KYTY_RENDER_DRS_GRID=0: any size)", Follower(work)};
}

} // namespace Loader::DrsGrid
