#include "loader/codeRoom.h"
#include "loader/fadePattern.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>
#include <xbyak/xbyak.h>

// The generated code of loader/fadePattern.h, and the change of the title's.

namespace Loader::FadePattern {
namespace {
constexpr uint32_t kCodeBytes = 512; // room for the generated code
constexpr int      kRedZone   = 128; // below the stack pointer, a function's own by the ABI: the title may have values there

class Generated: Xbyak::CodeGenerator {
public:
	Generated(const LoadedCode& title, const Pattern& pattern, const CodeRoom::Pieces& place)
	    : CodeGenerator(kCodeBytes, title.text + place.code), title_(title.text), pattern_(pattern), work_(reinterpret_cast<Work*>(title.text + place.data)) {}

	// Where the title writes a frame's record, with its address in rsi and its number in edx: what the title does there, and then the frame's table. Every register and flag stays.
	const uint8_t* AtFrame() {
		const uint8_t* const begin = getCurr();
		Xbyak::Label         ours, begins, own, chosen, has, second, done;
		for (int i = 0; i < pattern_.frame.len; i++) db(pattern_.frame.from[i]);
		lea(rsp, ptr[rsp - kRedZone]);
		pushfq();
		push(rax);
		push(rcx);
		lea(rcx, ptr[rip + static_cast<const void*>(work_)]);
		cmp(rsi, qword[rcx + offsetof(Work, record[0])]);
		je(ours);
		cmp(rsi, qword[rcx + offsetof(Work, record[1])]);
		jne(done);
		L(ours);
		cmp(edx, dword[rcx + offsetof(Work, number)]); // the same frame again: it keeps the table that it has
		jne(begins);
		cmp(rsi, qword[rcx + offsetof(Work, last)]);
		je(has);
		L(begins);
		mov(dword[rcx + offsetof(Work, number)], edx);
		mov(qword[rcx + offsetof(Work, last)], rsi);
		mov(eax, dword[rcx + offsetof(Work, frames)]);
		inc(eax);
		mov(dword[rcx + offsetof(Work, frames)], eax);
		cmp(dword[rcx + offsetof(Work, moves)], 0);
		je(own);
		and_(eax, kFrames - 1);
		movzx(eax, byte[rcx + rax + offsetof(Work, shift)]);
		shl(eax, std::countr_zero(sizeof(Work::table[0])));
		lea(rax, ptr[rcx + rax + offsetof(Work, table)]);
		jmp(chosen);
		L(own);
		lea(rax, ptr[rip + static_cast<const void*>(title_ + pattern_.table)]);
		L(chosen);
		mov(qword[rcx + offsetof(Work, now)], rax);
		L(has);
		mov(rax, qword[rcx + offsetof(Work, now)]);
		cmp(rsi, qword[rcx + offsetof(Work, record[0])]);
		jne(second);
		mov(qword[rcx + offsetof(Work, frame[0])], rax);
		jmp(done);
		L(second);
		mov(qword[rcx + offsetof(Work, frame[1])], rax);
		L(done);
		pop(rcx);
		pop(rax);
		popfq();
		lea(rsp, ptr[rsp + kRedZone]);
		jmp(title_ + pattern_.frame.rva + pattern_.frame.len, T_NEAR);
		return begin;
	}
	// Where the title takes the address of its table into rax: the one for the frame that this thread records. The flags do not stay: `after_read` sets them.
	const uint8_t* AtRead(const BytePatch& read) {
		const uint8_t* const begin = getCurr();
		Xbyak::Label         other, known, second;
		for (const uint8_t b: {0x65, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0}) db(b); // mov rax, gs:[0]: the thread's block, as the title's own reads of it are in Kyty
		test(byte[rax + pattern_.thread_flags], pattern_.thread_mask);
		jnz(other);
		mov(eax, dword[rip + static_cast<const void*>(title_ + pattern_.indexes[0])]);
		jmp(known);
		L(other);
		mov(eax, dword[rip + static_cast<const void*>(title_ + pattern_.indexes[1])]);
		L(known);
		test(eax, eax);
		jnz(second);
		mov(rax, qword[rip + static_cast<const void*>(&work_->frame[0])]);
		jmp(title_ + read.rva + read.len, T_NEAR);
		L(second);
		mov(rax, qword[rip + static_cast<const void*>(&work_->frame[1])]);
		jmp(title_ + read.rva + read.len, T_NEAR);
		return begin;
	}
	[[nodiscard]] uint32_t Bytes() const { return static_cast<uint32_t>(getSize()); }

private:
	uint8_t*       title_;
	const Pattern& pattern_;
	Work*          work_;
};

// lea rax, [rip + table]
BytePatch ReadAt(uint32_t rva, uint32_t table) {
	BytePatch     read {.rva = rva, .len = 7, .from = {0x48, 0x8d, 0x05}};
	const int32_t way = static_cast<int32_t>(static_cast<int64_t>(table) - (static_cast<int64_t>(rva) + read.len));
	std::memcpy(read.from + 3, &way, sizeof(way));
	return read;
}
uint64_t HashOf(const uint8_t* bytes, size_t n) { // FNV-1a
	uint64_t hash = 0xcbf29ce484222325;
	for (size_t i = 0; i < n; i++) hash = (hash ^ bytes[i]) * 0x100000001b3;
	return hash;
}
} // namespace

Result Apply(const std::optional<Pattern>& pattern, bool wanted, const LoadedCode& code) {
	const auto own = [](const std::string& why) { return Result {Outcome::Own, "the pattern of fading see-through objects stays the game's own: " + why, {}}; };
	if (!pattern) return {};
	if (!wanted) return own("KYTY_FADE_PATTERN_ORDER is 0");

	// Everything is compared before the first byte is written.
	std::vector<BytePatch> reads;
	for (const uint32_t at: pattern->reads) reads.push_back(ReadAt(at, pattern->table));
	const auto fits = [&](const BytePatch& patch) {
		char at[16];
		std::snprintf(at, sizeof(at), "0x%x", patch.rva);
		switch (Look(code, patch)) {
			case PatchPlace::Fits: return std::string();
			case PatchPlace::Written:
			case PatchPlace::Changed: return std::string("another patch changed the code at ") + at;
			case PatchPlace::OtherCode: break;
		}
		return std::string("its code is another one at ") + at;
	};
	if (const auto why = fits(pattern->frame); !why.empty()) return own(why);
	for (const auto& read: reads) {
		auto after = pattern->after_read;
		after.rva  = read.rva + read.len;
		for (const auto& patch: {read, after}) {
			if (const auto why = fits(patch); !why.empty()) return own(why);
		}
	}
	for (const uint32_t at: {pattern->table, pattern->records[0], pattern->records[1], pattern->indexes[0], pattern->indexes[1]}) {
		if (at + uint64_t {sizeof(Work::table[0])} > std::min<uint64_t>(code.image, INT32_MAX)) return own("an address of the profile is not in the executable");
	}
	const uint8_t* const table = code.text + pattern->table;
	if (HashOf(table, sizeof(Work::table[0])) != pattern->table_hash) return own("its table is another one");
	const auto place = code.room->Take(code, kCodeBytes, sizeof(Work));
	if (!place) return own(code.room->WhyNot());

	auto* const work = new (code.text + place->data) Work {};
	std::memcpy(work->table[0], table, sizeof(work->table[0]));
	for (uint32_t s = 1; s < kShifts; s++) {
		for (uint32_t i = 0; i < Pattern::kLevels; i++) work->table[s][i] = Moved(work->table[0][i], s);
	}
	for (uint32_t f = 0; f < kFrames; f++) work->shift[f] = static_cast<uint8_t>(Shift(f));
	for (int i = 0; i < 2; i++) {
		work->frame[i]  = reinterpret_cast<uint64_t>(table);
		work->record[i] = reinterpret_cast<uint64_t>(code.text + pattern->records[i]);
	}
	Generated  generated(code, *pattern, *place);
	const auto rva   = [&code](const uint8_t* at) { return static_cast<uint32_t>(at - code.text); };
	const auto frame = WithJump(pattern->frame, rva(generated.AtFrame()));
	for (auto& read: reads) read = WithJump(read, rva(generated.AtRead(read)));

	bool flushed = code.flush(place->code, generated.Bytes()) && Write(code, frame);
	for (const auto& read: reads) flushed = flushed && Write(code, read);
	if (!flushed) return {Outcome::Failed, "the instruction cache could not be flushed", {}};
	return {Outcome::Written, "the pattern of fading see-through objects moves with the frame while one of Kyty's upscalers runs (KYTY_FADE_PATTERN_ORDER=0: it stays in its place)", Follower(work)};
}

} // namespace Loader::FadePattern
