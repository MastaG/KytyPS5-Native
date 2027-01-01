// A finished buffer of commands of Kyty's own that goes into the game's frame as if the game had called it there: how an upscaler that writes its commands itself,
// in this process, works in the frame (Boundary::call, run/answers.h). Who asks fills a Call; the translator checks every word of it before one goes in, and answers.
#pragma once
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace Picture::Gpu {

struct Memory { // the same address for the processor and the GPU
	uint64_t va = 0, bytes = 0;
	// Whether [at, at + size) lies in one of `ranges`.
	[[nodiscard]] static bool Holds(const std::vector<Memory>& ranges, uint64_t at, uint64_t size) {
		for (const Memory& m: ranges) {
			if (at >= m.va && size <= m.bytes && at - m.va <= m.bytes - size) return true;
		}
		return false;
	}
};

// Taken: its commands are in the translated ones. (That these go to the GPU is not said by it: a translation can be thrown away and made again, which asks again.)
// Refused: not one is, and `Call::instead` stands in their place; or, where the memory was gone or changed amid the translation, a few of the first are, with
// `Call::instead` behind them, done and visible.
struct CallAnswer {
	enum class Kind : uint8_t { NotAsked, Taken, Refused };
	Kind        kind      = Kind::NotAsked;
	const char* reason    = "";    // Refused: why (a literal)
	bool        at_packet = false; // Refused: for this packet, else for the call as a whole
	uint32_t    packet = 0, dword = 0, op = 0; // its number and its place in the buffer, both from 0, and its kind
	uint32_t    reg = 0;                       // the shader register it may not set, by its offset; 0: that is not why
	uint32_t    control = 0, command = 0;      // a DMA_DATA's: from what to what, by whom, how many bytes

	[[nodiscard]] std::string Text() const { // for the log. Of the buffer's words only a copy's form and a register's number are in it, no address and no data
		if (kind != Kind::Refused) return kind == Kind::Taken ? "taken" : "not asked";
		char where[128] = "", form[48] = "";
		if (op == 0x50u) std::snprintf(form, sizeof(form), ", control 0x%08x, command 0x%08x", control, command);
		if (reg != 0) std::snprintf(form, sizeof(form), ", register 0x%x", reg);
		if (at_packet) std::snprintf(where, sizeof(where), " (packet %u, kind 0x%02x, at dword %u%s)", packet, op, dword, form);
		return std::string("refused: ") + reason + where;
	}
};

struct Call {
	uint64_t              va     = 0; // the first command
	uint32_t              dwords = 0; // all of them count, the filler at the end too
	std::vector<Memory>   writes;     // where its commands may write, and wait for what they wrote, beside the buffer itself, in which labels lie: what the upscaler keeps
	std::vector<Memory>   library;    // where the register tables it loads and the programs it starts may lie
	std::vector<uint32_t> instead;    // Refused: these commands in its place (they set no register outside kTouchedSh); may be empty
	std::vector<uint32_t> behind;     // Taken: these follow it, of the same kind, once its work is done and visible; may be empty
	CallAnswer            answer;     // the translator's, on its thread, before the hook's caller asks for anything else
};

// One write of a call's commands into memory, as the GPU does it when it runs them.
struct CallWrite {
	uint64_t    va = 0, bytes = 0;
	const void* from = nullptr; // what stands there afterwards: these `each` bytes, again and again to the end. Null: nobody can say it beforehand
	uint64_t    each = 0;
};
// The translator's look at the words of a call (native_gpu/libraryCall.h), for who has no translator: its answer, and where they write, in their order. `from` can
// point into `words`.
using CallWalk = CallAnswer (*)(std::span<const uint32_t> words, const Call& call, std::vector<CallWrite>* writes);

} // namespace Picture::Gpu
