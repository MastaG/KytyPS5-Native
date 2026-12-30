// The check of a buffer of commands that a library in this process wrote and that is to run in the title's frame (Picture::Gpu::Call): the kinds of packets, the
// registers and the memory that are allowed, and nothing else. The list is what QSSR was seen to write in its own title (KYTY_QSSR_MEASURE), plain and reset
// dispatches alike; the forms are those of libSceAgc's builders. What a program does with the memory it is given no check of commands can see.
// Pure: it reads the words, and the register tables in the memory the caller names.
#pragma once
#include "graphics/native_gpu/libraryMeasure.h"
#include "graphics/native_gpu/nativePm4.h"
#include "graphics/picture/gpu/call.h"

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace Libs::Graphics::NativeGpu {

struct CallCheck {
	Picture::Gpu::CallAnswer answer; // Taken or Refused
	std::bitset<0x400>       sh;     // Taken: the compute registers it sets, itself or from a table
	std::bitset<8>           waits;  // and the compare functions of its waits
};

inline constexpr uint32_t kCallMostWords = 1u << 14u; // (QSSR's have 12288)

// `writes`: gets what the commands write into memory (CallWrite); without it nothing is noted.
inline CallCheck CheckCall(std::span<const uint32_t> words, const Picture::Gpu::Call& call, std::vector<Picture::Gpu::CallWrite>* writes = nullptr) {
	using Picture::Gpu::CallAnswer;
	using Picture::Gpu::Memory;
	// NUM_THREAD, the program, RSRC1 and RSRC2: a dispatch without all of them would run with the title's. RSRC3, SHADER_CHKSUM and USER_DATA_0..15, a
	// program's inputs, may be set too.
	constexpr uint32_t kNeeded[] = {0x207u, 0x208u, 0x209u, 0x20cu, 0x20du, 0x212u, 0x213u};
	const auto may = [](uint32_t reg) { return reg == 0x228u || reg == 0x22au || (reg >= 0x240u && reg <= 0x24fu); };

	CallCheck               r;
	std::vector<Memory>     own = call.writes;
	own.push_back({call.va, 4ull * call.dwords});
	std::vector<LabelWrite> written; // in the buffer's order
	uint64_t                program_lo = 0, program_hi = 0;
	uint32_t                dw = 0, packet = 0, op = 0, size = 0, dispatches = 0, not_allowed = 0;

	const auto refuse = [&](const char* why) {
		r.answer = {.kind = CallAnswer::Kind::Refused, .reason = why, .at_packet = true, .packet = packet, .dword = dw, .op = op, .reg = std::exchange(not_allowed, 0)};
		if (op == 0x50u && size == 7u && size <= words.size() - dw) r.answer.control = words[dw + 1], r.answer.command = words[dw + 6];
		return r;
	};
	const auto note = [&](uint64_t va, uint64_t bytes, const void* from, uint64_t each) {
		if (writes != nullptr) writes->push_back({va, bytes, from, each});
	};
	const auto set = [&](uint32_t reg, uint32_t value) {
		if (std::ranges::find(kNeeded, reg) == std::end(kNeeded) && !may(reg)) {
			not_allowed = reg;
			return false;
		}
		r.sh.set(reg);
		if (reg == 0x20cu) program_lo = static_cast<uint64_t>(value) << 8u;
		if (reg == 0x20du) program_hi = static_cast<uint64_t>(value & 0xffu) << 40u;
		return true;
	};
	for (; dw < words.size(); dw += size, packet++) {
		const uint32_t header = words[dw];
		op                    = (header >> 8u) & 0xffu;
		if ((header >> 30u) != 3u) return refuse("these words are no command");
		size = CommandSize(header);
		if (size > words.size() - dw) return refuse("a command goes past the end of the buffer");
		const uint32_t* const b   = words.data() + dw + 1;
		const uint32_t        n   = size - 1u;
		const auto            va  = [b](uint32_t i) { return b[i] | (static_cast<uint64_t>(b[i + 1]) << 32u); };
		// A debug marker's text behind its tag, as libSceAgc writes it (agc.cpp, agc_write_marker): word after word into SQ_THREAD_TRACE_USERDATA_3, which nothing reads.
		const bool marker_text = op == 0x37u && n >= 4u && b[0] == 0x6010000u && b[1] == 0xc343u && b[2] == 0;
		// Of the header's low bits (a condition, the compute bit, Kyty's marker numbers) libSceAgc sets the third, in a tag and a marker's text; the second does no
		// harm in the two packets that Kyty itself writes with it.
		const uint32_t allowed = op == 0x79u || marker_text ? 4u : (op == 0x76u || op == 0x15u ? 2u : 0u);
		if ((header & 0xffu & ~allowed) != 0) return refuse("a command under a condition, for another engine, or a marker of Kyty's");
		switch (op) {
			case 0x10u: break; // NOP
			case 0x15u: {      // DISPATCH_DIRECT
				if (n != 4u || (b[3] & 1u) == 0 || (b[3] & ~0xa079u) != 0) return refuse("a dispatch in a form that is not known");
				if (std::max({b[0], b[1], b[2]}) > 0xffffu) return refuse("a dispatch of more groups than there can be");
				if (std::ranges::any_of(kNeeded, [&](uint32_t reg) { return !r.sh[reg]; })) return refuse("a dispatch before its program and registers were set");
				if (!Memory::Holds(call.library, program_hi | program_lo, 4)) return refuse("a dispatch of a program outside of the library");
				dispatches++;
				break;
			}
			case 0x76u: // SET_SH_REG
				if (n < 2u) return refuse("a command without a body");
				for (uint32_t i = 1; i < n; i++) {
					if (!set(b[0] + i - 1u, b[i])) return refuse("it sets a register that is not allowed");
				}
				break;
			case 0x63u: { // LOAD_SH_REG_INDEX
				if (n != 4u || (b[0] & 3u) != 0 || b[2] != 0x80000000u || b[3] == 0 || b[3] > 0x3fffu) return refuse("a table of registers in a form that is not known");
				if (!Memory::Holds(call.library, va(0), 8ull * b[3])) return refuse("it loads registers from outside of the library");
				const auto* const pairs = reinterpret_cast<const uint32_t*>(va(0));
				for (uint32_t i = 0; i < b[3]; i++) {
					if (!set(pairs[2u * i], pairs[2u * i + 1u])) return refuse("it loads a register that is not allowed");
				}
				break;
			}
			case 0x79u: // SET_UCONFIG_REG: libSceAgc's tags around a wait (SQ_THREAD_TRACE_USERDATA_2 and _3), which nothing reads
				if (b[0] != 0x342u || n < 2u || n > 3u) return refuse("it sets a register that is not allowed");
				break;
			case 0x49u: { // RELEASE_MEM
				constexpr uint32_t kEvents[] = {0x14u, 0x28u, 0x2bu, 0x2du, 0x2fu, 0x30u};
				const uint32_t     index     = (n != 0 ? b[0] >> 8u : 0u) & 0xfu;
				if (n != 7u || std::ranges::find(kEvents, b[0] & 0x3fu) == std::end(kEvents) || (index != 5u && index != 6u) || (b[0] & ~0x7ffff3fu) != 0) {
					return refuse("an end mark of a kind that is not known");
				}
				if ((b[1] & (7u << 24u)) != 0 || b[6] != 0) return refuse("it raises an interrupt");
				const uint32_t data = b[1] >> 29u;
				if (data == 0) break;
				if (data > 2u || ((b[1] >> 16u) & 3u) > 1u) return refuse("an end mark that writes something other than a number");
				if ((b[2] & (4u * data - 1u)) != 0 || !Memory::Holds(own, va(2), 4ull * data)) return refuse("it writes outside of its memory");
				written.push_back({va(2), data == 2u ? va(4) : b[4], true, true, data == 2u});
				note(va(2), 4ull * data, b + 4, 4ull * data);
				break;
			}
			case 0x93u: { // WAIT_REG_MEM_64
				WaitCond w;
				if (n != 8u || !ReadMemoryWait(words.subspan(dw, size), &w) || w.function < 1u || w.function > 6u || (b[0] & ~0x6000117u) != 0) {
					return refuse("a wait in a form that is not known");
				}
				if (!Memory::Holds(own, w.addr, 8)) return refuse("it waits for memory that is not its own");
				uint64_t value = 0;
				int      found = 0;
				for (auto it = written.rbegin(); it != written.rend() && found == 0; ++it) found = it->Covers(w.addr, true, &value, w.mask);
				if (found != 1 || !w.Met(value)) return refuse("it waits for something that no command before it writes");
				r.waits.set(w.function);
				break;
			}
			case 0x58u: // ACQUIRE_MEM
				if (n != 7u) return refuse("a cache command in a form that is not known");
				break;
			case 0x46u: // EVENT_WRITE: CS_PARTIAL_FLUSH, PS_PARTIAL_FLUSH, FLUSH_AND_INV_DB_META, FLUSH_AND_INV_CB_META
				if (n != 1u || (b[0] != 0x407u && b[0] != 0x410u && b[0] != 0x2cu && b[0] != 0x2eu)) return refuse("an event that is not known");
				break;
			case 0x37u: { // WRITE_DATA
				if (marker_text) break;
				const uint32_t to = (n != 0 ? b[0] >> 8u : 0u) & 0xfu;
				if (n < 4u || (to != 1u && to != 2u && to != 5u) || (b[0] & ~0x6100f00u) != 0) return refuse("a write in a form that is not known");
				const uint32_t count = n - 3u;
				if ((b[1] & 3u) != 0 || !Memory::Holds(own, va(1), 4ull * count)) return refuse("it writes outside of its memory");
				note(va(1), 4ull * count, b + 3, 4ull * count);
				if (count == 2u && (b[1] & 7u) == 0) { // (one label, as the translator takes it)
					written.push_back({va(1), va(3), true, true, true});
				} else if (count <= 2u) {
					for (uint32_t i = 0; i < count; i++) written.push_back({va(1) + 4ull * i, b[3 + i], true, true, false});
				} else {
					written.push_back({.addr = va(1), .span_dw = count, .data = b + 3});
				}
				break;
			}
			case 0x50u: { // DMA_DATA
				if (n != 6u) return refuse("a copy in a form that is not known");
				const uint32_t from = (b[0] >> 29u) & 3u, to = (b[0] >> 20u) & 3u;
				const uint64_t bytes = b[5] & 0x3ffffffu;
				if (from != 0 && from != 2u && from != 3u) return refuse("a copy from a kind of place that is not known");
				if (to != 0 && to != 3u) return refuse("a copy to a kind of place that is not known");
				if ((b[5] & (0xfu << 26u)) != 0) return refuse("a copy from or to registers");
				if (bytes == 0) { // no memory is touched: with CP_SYNC it is a wait for the copies before it (Mesa, radv_cp_dma_wait_for_idle)
					if ((b[0] >> 31u) == 0) return refuse("a copy of nothing that waits for nothing");
					break;
				}
				if (!Memory::Holds(own, va(3), bytes)) return refuse("it writes outside of its memory");
				const bool copies_own = from != 2u && Memory::Holds(own, va(1), bytes);
				if (from != 2u && !copies_own && !Memory::Holds(call.library, va(1), bytes)) return refuse("it copies from memory that is not its own");
				if (from == 2u) note(va(3), bytes, b + 1, 4); // (one word again and again)
				else note(va(3), bytes, copies_own ? nullptr : reinterpret_cast<const void*>(va(1)), bytes); // (its own memory the GPU may have written before)
				// A label it goes over: what is there then nobody knows here. The prefetcher (ENGINE, bit 0) runs ahead of the commands before it: its copy can land between
				// a label's end mark and the wait for it, and that wait would not end.
				const auto over = [&](const LabelWrite& w) { return w.addr < va(3) + bytes && va(3) < w.addr + (w.span_dw != 0 ? 4ull * w.span_dw : 8ull); };
				if ((b[0] & 1u) != 0 && std::ranges::any_of(written, over)) return refuse("a copy by the prefetcher over what a command before it writes");
				std::erase_if(written, over);
				break;
			}
			default: return refuse("a kind of command that is not allowed");
		}
	}
	if (dispatches == 0) {
		r.answer = {.kind = CallAnswer::Kind::Refused, .reason = "no work is in it"};
	} else {
		r.answer = {.kind = CallAnswer::Kind::Taken};
	}
	return r;
}

// CheckCall as a Picture::Gpu::CallWalk.
inline Picture::Gpu::CallAnswer WalkCall(std::span<const uint32_t> words, const Picture::Gpu::Call& call, std::vector<Picture::Gpu::CallWrite>* writes) {
	return CheckCall(words, call, writes).answer;
}

} // namespace Libs::Graphics::NativeGpu
