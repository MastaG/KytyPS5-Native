// The parts of a library's measurement that need no title and no GPU (KYTY_QSSR_MEASURE, libs/qssrMeasure.cpp): which stretch of the title's
// command buffers the library wrote, where the translator puts a GPU clock around it, what kinds of packets it holds, and the figures of a window.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace Libs::Graphics::NativeGpu {

// The export's code in the linker's name of an import, "<NID>[<library>_v1][<module>_v1.1][Func]" with the names without their "libSce"
// (SymbolDatabase::GenerateName); empty: another module's.
inline std::string_view ExportOf(std::string_view symbol, std::string_view module) {
	const size_t at = symbol.find("][");
	if (at == std::string_view::npos || !symbol.substr(at + 2).starts_with(module) || !symbol.substr(at + 2 + module.size()).starts_with("_v")) return {};
	return symbol.substr(0, symbol.find('['));
}

// The dwords a call wrote into a command buffer whose memory begins at `bottom`: from the cursor before it to the one after it, or, when the title
// gave it another piece of memory for them, the `fill` dwords before the cursor. Empty: not to be told.
inline std::span<const uint32_t> CallWords(const uint32_t* bottom, const uint32_t* before, const uint32_t* after, size_t fill) {
	const auto from = reinterpret_cast<uint64_t>(bottom), was = reinterpret_cast<uint64_t>(before), to = reinterpret_cast<uint64_t>(after);
	if (from == 0 || to <= from) return {};
	if (was >= from && was < to) return {before, after};
	return to - from >= 4ull * fill ? std::span<const uint32_t>(after - fill, fill) : std::span<const uint32_t> {};
}

// What a stretch of commands consists of: counts and register numbers, never a value.
struct CommandKinds {
	std::array<uint32_t, 256> ops {};
	std::array<uint32_t, 64>  markers {}; // NOPs that carry one of Kyty's marker numbers
	std::bitset<0x400>        sh, context;
	std::bitset<0x4000>       uconfig;
	uint32_t                  other = 0; // register numbers past these
};

// Dwords [first, last) from the first command to the end of the last one; plain NOPs around them are left out. Not ok: the words do not end with a
// packet, or a COND_EXEC reaches past them.
struct CommandStretch {
	bool     ok    = false;
	uint32_t first = 0;
	uint32_t last  = 0;
};

inline uint32_t CommandSize(uint32_t header) { // (as nativePm4.cpp's PacketSizeDw; a type-2 packet is a filler of one dword)
	return (header >> 30u) == 2u || (header & 0x3fffff00u) == 0x3fff1000u ? 1u : ((header >> 16u) & 0x3fffu) + 2u;
}

template <size_t N>
void NoteRegister(std::bitset<N>& seen, uint32_t number, CommandKinds& kinds) {
	if (number < N) {
		seen.set(number);
	} else {
		kinds.other++;
	}
}

// One register write packet: its own registers, or those of the table it names (pairs of number and value, in the title's memory).
template <size_t N>
void NoteRegisters(std::bitset<N>& seen, std::span<const uint32_t> packet, bool table, CommandKinds& kinds) {
	if (!table) {
		for (uint32_t i = 0; i + 2 < packet.size(); i++) NoteRegister(seen, (packet[1] & 0xffffu) + i, kinds);
		return;
	}
	if (packet.size() < 5) return;
	const auto* pairs = reinterpret_cast<const uint32_t*>((packet[1] & ~3ull) | (static_cast<uint64_t>(packet[2]) << 32u));
	for (uint32_t i = 0; pairs != nullptr && i < (packet[4] & 0x3fffu); i++) NoteRegister(seen, pairs[2u * i] & 0xffffu, kinds);
}

inline CommandStretch ScanCommands(std::span<const uint32_t> words, CommandKinds* kinds = nullptr) {
	CommandStretch r;
	bool           any  = false;
	size_t         held = 0; // where the COND_EXEC that reaches furthest ends
	size_t         dw   = 0;
	while (dw < words.size()) {
		const uint32_t header = words[dw], size = CommandSize(header), op = (header >> 8u) & 0xffu;
		if ((header >> 30u) < 2u || size > words.size() - dw) return r;
		const uint32_t marker = op == 0x10u && size > 1u ? (header >> 2u) & 0x3fu : 0u;
		if ((header >> 30u) == 3u && (op != 0x10u || marker != 0)) {
			if (!any) r.first = static_cast<uint32_t>(dw);
			any    = true;
			r.last = static_cast<uint32_t>(dw + size);
		}
		if (op == 0x22u && size == 5u) held = std::max(held, dw + size + (words[dw + 4] & 0x3fffu)); // COND_EXEC
		if (kinds != nullptr && (header >> 30u) == 3u) {
			const auto packet = words.subspan(dw, size);
			(marker != 0 ? kinds->markers[marker] : kinds->ops[op])++;
			switch (op) {
				case 0x76u: case 0x9Bu: NoteRegisters(kinds->sh, packet, false, *kinds); break;      // SET_SH_REG, _INDEX
				case 0x69u: case 0x6Au: NoteRegisters(kinds->context, packet, false, *kinds); break; // SET_CONTEXT_REG, _INDEX
				case 0x79u: case 0x7Au: NoteRegisters(kinds->uconfig, packet, false, *kinds); break; // SET_UCONFIG_REG, _INDEX
				case 0x63u: NoteRegisters(kinds->sh, packet, true, *kinds); break;                   // the same from a table
				case 0x9Fu: NoteRegisters(kinds->context, packet, true, *kinds); break;
				case 0x64u: NoteRegisters(kinds->uconfig, packet, true, *kinds); break;
				default: break;
			}
		}
		dw += size;
	}
	r.last = std::max(r.last, static_cast<uint32_t>(std::min(held, words.size())));
	r.ok   = held <= words.size();
	return r;
}

// " 0x204-0x209 0x20c"; empty: none.
template <size_t N>
std::string RegisterList(const std::bitset<N>& seen) {
	std::string list;
	for (size_t from = 0; from < N; from++) {
		if (!seen[from]) continue;
		size_t to = from;
		while (to + 1 < N && seen[to + 1]) to++;
		char text[40];
		std::snprintf(text, sizeof(text), from == to ? " 0x%zx" : " 0x%zx-0x%zx", from, to);
		list += text;
		from = to;
	}
	return list;
}

// The times of a window, in ms. Bounded: those past kRoom count for the number and the maximum only.
class TimeWindow {
public:
	static constexpr uint32_t kRoom = 2048; // 10 s at 200 a second
	struct Figures {
		uint32_t n        = 0;
		uint32_t left_out = 0;
		float    p5 = 0, median = 0, p95 = 0, max = 0;
	};

	void Add(float ms) {
		if (m_n < kRoom) m_ms[m_n] = ms;
		m_n++;
		m_max = std::max(m_max, ms);
	}
	Figures Take() { // and empties it
		Figures    f;
		const auto kept = std::min(m_n, kRoom);
		std::sort(m_ms.begin(), m_ms.begin() + kept);
		const auto at = [&](uint32_t percent) { return kept == 0 ? 0.0f : m_ms[(kept * percent + 99u) / 100u - 1u]; }; // the nearest rank
		f     = {.n = m_n, .left_out = m_n - kept, .p5 = at(5), .median = at(50), .p95 = at(95), .max = m_max};
		m_n   = 0;
		m_max = 0;
		return f;
	}

private:
	std::array<float, kRoom> m_ms {};
	uint32_t                 m_n   = 0;
	float                    m_max = 0;
};

// The stretches of command memory the library wrote and the GPU has not finished. One thread at a time notes them (the caller's lock), the thread that
// translates the graphics ring takes them, one thread reads the clocks. Nobody waits for another. Each has two GPU clocks (100 MHz) in the stamp memory.
class LibraryRanges {
public:
	static constexpr uint32_t kSlots      = 16; // the frames in flight, several times over
	static constexpr uint64_t kStampBytes = 16ull * kSlots;
	static constexpr double   kLife       = 2.0;  // seconds until one that nobody finished is given up
	static constexpr double   kLate       = 20.0; // seconds until the place of one the GPU did not finish is used again, unless its clock comes
	enum Lost : uint32_t {
		NoRoom,      // every slot was in use
		Unseen,      // no graphics buffer that was translated held it
		Split,       // its commands were not all in one part of one buffer
		Conditional, // it is in the range of a COND_EXEC, whose count a packet of ours would change
		NoBarrier,   // the translator has no fence address, so nothing could wait for the work before it
		Unfinished,  // the clocks did not come
		LostCount,
	};

	void Start(uint64_t stamps_va) { m_stamps.store(stamps_va, std::memory_order_release); }
	[[nodiscard]] bool     On() const { return m_stamps.load(std::memory_order_acquire) != 0; }
	[[nodiscard]] uint64_t Stamp(uint32_t slot) const { return m_stamps.load(std::memory_order_relaxed) + 16ull * slot; }

	void Note(uint64_t from, uint64_t to, double now) {
		for (Slot& s: m_slot) { // memory that is written again: what was there before never ran
			if (s.Holds(from, to)) GiveUp(s, State::Noted, Unseen);
		}
		for (uint32_t i = 0; i < kSlots; i++) {
			Slot& s = m_slot[m_next++ % kSlots];
			if (s.state.load(std::memory_order_acquire) != State::Free) continue;
			s.from.store(from, std::memory_order_relaxed);
			s.to.store(to, std::memory_order_relaxed);
			s.noted.store(now, std::memory_order_relaxed);
			s.state.store(State::Noted, std::memory_order_release);
			return;
		}
		Lose(NoRoom);
	}

	[[nodiscard]] bool In(uint64_t from, uint64_t bytes) const { // memory that holds one or a part of one
		return std::any_of(m_slot.begin(), m_slot.end(), [&](const Slot& s) { return s.Holds(from, from + bytes); });
	}

	// `clocks`: the stamp memory as the CPU sees it. done(ms) for each that the GPU has finished.
	template <typename Done>
	void Read(volatile uint64_t* clocks, double now, Done done) {
		for (uint32_t i = 0; i < kSlots; i++) {
			Slot&       s     = m_slot[i];
			const State state = s.state.load(std::memory_order_acquire);
			const auto  age   = [&] { return now - s.noted.load(std::memory_order_relaxed); };
			if (state == State::Taken && clocks[2 * i + 1] != 0) {
				const uint64_t begin = clocks[2 * i], end = clocks[2 * i + 1];
				clocks[2 * i]     = 0;
				clocks[2 * i + 1] = 0;
				s.state.store(State::Free, std::memory_order_release);
				if (begin != 0 && end >= begin) {
					done(static_cast<float>(static_cast<double>(end - begin) * 1e-5));
				} else {
					Lose(Unfinished);
				}
			} else if (state == State::Taken && age() > kLife) {
				GiveUp(s, State::Taken, Unfinished, State::Late);
			} else if (state == State::Late && (clocks[2 * i + 1] != 0 || age() > kLate)) {
				clocks[2 * i]     = 0;
				clocks[2 * i + 1] = 0;
				s.state.store(State::Free, std::memory_order_release);
			} else if (state == State::Noted && age() > kLife) {
				GiveUp(s, State::Noted, Unseen);
			}
		}
	}

	[[nodiscard]] uint32_t TakeLost(Lost why) { return m_lost[why].exchange(0, std::memory_order_relaxed); }

private:
	friend class LibraryWalk;
	enum class State : uint32_t { Free, Noted, Taken, Late }; // Late: given up, but the GPU may still write its clocks
	struct Slot {
		std::atomic<State>    state {State::Free};
		std::atomic<uint64_t> from {0}, to {0};
		std::atomic<double>   noted {0};

		[[nodiscard]] bool Holds(uint64_t a, uint64_t b) const { // noted, and it meets [a, b)
			return state.load(std::memory_order_acquire) == State::Noted && a < to.load(std::memory_order_relaxed) && from.load(std::memory_order_relaxed) < b;
		}
	};

	void Lose(Lost why) { m_lost[why].fetch_add(1, std::memory_order_relaxed); }
	void GiveUp(Slot& s, State from, Lost why, State to = State::Free) {
		if (s.state.compare_exchange_strong(from, to, std::memory_order_acq_rel)) Lose(why);
	}

	std::atomic<uint64_t>                        m_stamps {0};
	std::array<Slot, kSlots>                     m_slot;
	std::array<std::atomic<uint32_t>, LostCount> m_lost {};
	uint32_t                                     m_next = 0; // (the noting thread's)
};
inline LibraryRanges g_library_ranges;

// One translation's way through a buffer that holds such stretches: where the clocks go. Nothing counts before Accept, so a buffer that is
// refused and translated again meets the same stretches.
class LibraryWalk {
public:
	enum class Put { Nothing, Start, End };
	struct Step {
		Put      put   = Put::Nothing;
		uint64_t stamp = 0; // where this clock goes
		uint64_t stop  = 0; // (Nothing) the commands up to here go on as they are, then ask again
	};
	explicit LibraryWalk(LibraryRanges& ranges): m_ranges(ranges) {}

	// The commands at [va, to) come next. `part`: the submission's part they go into. Ask until Nothing.
	Step At(uint64_t va, uint64_t to, size_t part) {
		if (m_open < kNone && m_at >= Of(m_open).to.load(std::memory_order_relaxed)) {
			const uint32_t slot = std::exchange(m_open, kNone);
			if (part == m_part) {
				m_done |= 1u << slot;
				return {Put::End, m_ranges.Stamp(slot) + 8u, va};
			}
			m_why[slot] = LibraryRanges::Split;
		}
		if (m_open < kNone) {
			const uint64_t from = Of(m_open).from.load(std::memory_order_relaxed), end = Of(m_open).to.load(std::memory_order_relaxed);
			if (va < from || va >= end) return {Put::Nothing, 0, to}; // a buffer that it calls
			m_at = std::min(to, end);
			return {Put::Nothing, 0, m_at};
		}
		uint64_t stop = to;
		for (uint32_t i = 0; i < kNone; i++) {
			if ((m_seen & (1u << i)) != 0 || !Of(i).Holds(va, to)) continue;
			const uint64_t from = Of(i).from.load(std::memory_order_relaxed);
			if (from > va) {
				stop = std::min(stop, from);
				continue;
			}
			m_seen |= 1u << i;
			if (from < va) { // its beginning is in another buffer
				m_why[i] = LibraryRanges::Split;
				continue;
			}
			m_open = i;
			m_at   = va;
			m_part = part;
			return {Put::Start, m_ranges.Stamp(i), va};
		}
		return {Put::Nothing, 0, stop};
	}
	// The one that is open, or that begins at `va`, gets no clocks.
	void Leave(uint64_t va, LibraryRanges::Lost why) {
		for (uint32_t i = 0; i < kNone; i++) {
			if (i == m_open || ((m_seen & (1u << i)) == 0 && Of(i).Holds(va, va + 1) && Of(i).from.load(std::memory_order_relaxed) == va)) {
				m_seen |= 1u << i;
				m_why[i] = why;
			}
		}
		m_open = kNone;
	}
	[[nodiscard]] bool Open() const { return m_open < kNone; }
	// The buffer goes to the GPU as it was translated.
	void Accept() {
		for (uint32_t i = 0; i < kNone; i++) {
			if ((m_done & (1u << i)) != 0) {
				auto noted = LibraryRanges::State::Noted;
				Of(i).state.compare_exchange_strong(noted, LibraryRanges::State::Taken, std::memory_order_acq_rel);
			} else if ((m_seen & (1u << i)) != 0) {
				m_ranges.GiveUp(Of(i), LibraryRanges::State::Noted, i == m_open ? LibraryRanges::Split : m_why[i]);
			}
		}
	}

private:
	static constexpr uint32_t kNone = LibraryRanges::kSlots;
	[[nodiscard]] LibraryRanges::Slot& Of(uint32_t slot) const { return m_ranges.m_slot[slot]; }

	LibraryRanges&                         m_ranges;
	std::array<LibraryRanges::Lost, kNone> m_why {};
	uint32_t                               m_open = kNone;
	uint32_t                               m_seen = 0, m_done = 0; // a bit per slot
	uint64_t                               m_at   = 0; // the open one's commands went by up to here
	size_t                                 m_part = 0;
};

} // namespace Libs::Graphics::NativeGpu
