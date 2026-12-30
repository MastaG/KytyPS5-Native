#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESTREAMFLUSH_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESTREAMFLUSH_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <thread>
#include <vector>

namespace Libs::Graphics::NativeGpu {

enum class StreamContAction {
	Skip,
	EmitClosingChunk,
	BreakEnded,
	BreakInFence,
	BreakVa,
	BreakAge,
	BreakHandles,
	NormalChunk,
};

struct StreamContInputs {
	bool batch_empty     = false;
	bool closing         = false;
	bool aged            = false;
	bool in_fence        = false;
	bool va_stale        = false;
	bool handles_changed = false;
	bool ended           = false; // the watchdog has ended the chain (StreamGate)
};

// Decide how Shadow::StreamFlushLocked handles a StreamState::Cont flush.
// When batch is empty and the stream is closing or aged, emit an explicit closing
// chunk (AppendStreamDoneLocked + CP shadowing off) instead of a va=0 trampoline close,
// so kStreamDoneOffset advances to kStreamFlagOffset and the trampolines come free.
inline StreamContAction DecideStreamContFlush(const StreamContInputs& in) {
	if (in.ended) {
		return StreamContAction::BreakEnded;
	}
	if (in.batch_empty) {
		if (!in.closing && !in.aged) {
			return StreamContAction::Skip;
		}
		return StreamContAction::EmitClosingChunk;
	}
	if (in.in_fence) {
		return StreamContAction::BreakInFence;
	}
	if (in.va_stale) {
		return StreamContAction::BreakVa;
	}
	if (in.aged && !in.closing) {
		return StreamContAction::BreakAge;
	}
	if (in.handles_changed) {
		return StreamContAction::BreakHandles;
	}
	return StreamContAction::NormalChunk;
}

// The stream's words, as the CP addresses them (Shadow::kStream*Offset).
struct StreamWords {
	uint64_t flag  = 0; // the last chunk published
	uint64_t done  = 0; // the last chunk the CP has entered or, one that ended empty, left behind
	uint64_t dry   = 0; // the chunk the CP waits for
	uint64_t tramp = 0; // the trampoline of the chunk waited for
};

inline void AppendStreamWrite(std::vector<uint32_t>& ib, uint64_t va, uint32_t n) {
	ib.insert(ib.end(), {0xc0033700u, (5u << 8u) | (1u << 30u), // WRITE_DATA: memory, PFP
	                     static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32u), n});
}
// The end of a part that chains on: the CP waits for chunk `n` and follows its trampoline. `head`: the part is a new
// chain's. The chain before it may have ended empty, with no chunk to write its number, so the head says that the CP is
// past it: else the counter stays one behind, and after kStreamTramps such ends the trampolines look in use for good.
inline void AppendStreamTail(std::vector<uint32_t>& ib, const StreamWords& at, uint32_t n, bool head) {
	if (head) {
		AppendStreamWrite(ib, at.done, n - 1u);
	}
	// (superkeka's streamed DCBs) The CP is through with the part and waits for chunk n (StreamDryNow, StreamParked).
	AppendStreamWrite(ib, at.dry, n);
	ib.insert(ib.end(), {0xc0053c00u,                        // WAIT_REG_MEM
	                     5u | (1u << 4u) | (1u << 8u),       // greater or equal, memory, PFP
	                     static_cast<uint32_t>(at.flag), static_cast<uint32_t>(at.flag >> 32u), n, 0xffffffffu,
	                     4u,                                 // poll interval
	                     0xc0023f00u,                        // INDIRECT_BUFFER
	                     static_cast<uint32_t>(at.tramp), static_cast<uint32_t>(at.tramp >> 32u) & 0xffffu,
	                     8u | (1u << 20u) | (1u << 23u)});   // 8 dwords, CHAIN, VALID
}

// Whether the CP waits for the chunk after the last one published. Not told by `done`, which has that number for as long as
// the CP is in that chunk: there it may hang.
inline bool StreamParked(const volatile uint32_t* flag, const volatile uint32_t* dry) { return *dry == *flag + 1u; }

// Who writes the next trampoline and raises the counter: the worker (a chunk, or the chain's end), the watchdog when the
// worker owes the CP a chunk for too long, a stop. One at a time; it is held for a few stores only.
class StreamGate {
public:
	void lock() {
		while (m_busy.test_and_set(std::memory_order_acquire)) {
			std::this_thread::sleep_for(std::chrono::microseconds(50));
		}
	}
	bool try_lock() { return !m_busy.test_and_set(std::memory_order_acquire); }
	void unlock() { m_busy.clear(std::memory_order_release); }

	// Chunk `n`: its trampoline gets `packets` (the way to the chunk, or the job's end), then the counter lets the CP there.
	static void Write(volatile uint32_t* tramp, volatile uint32_t* flag, uint32_t n, std::span<const uint32_t> packets) {
		for (size_t k = 0; k < 8; k++) {
			tramp[k] = k < packets.size() ? packets[k] : 0xffff1000u;
		}
		std::atomic_thread_fence(std::memory_order_seq_cst);
		*flag = n;
		std::atomic_thread_fence(std::memory_order_seq_cst);
	}
	// The watchdog's: ends the chain if the CP still waits for the next chunk, and returns that chunk (0: the worker was
	// quicker). The CP is past every older trampoline then. `tramp(n)`: chunk n's.
	template <typename Tramp>
	uint32_t EndParked(volatile uint32_t* flag, const volatile uint32_t* dry, const Tramp& tramp, std::span<const uint32_t> off) {
		if (!StreamParked(flag, dry)) {
			return 0;
		}
		const uint32_t n = *flag + 1u;
		Write(tramp(n), flag, n, off);
		m_ended.store(n, std::memory_order_release);
		return n;
	}
	// Chunk `n` cannot be published any more: the watchdog has ended the chain there.
	[[nodiscard]] bool Ended(uint32_t n) const { return m_ended.load(std::memory_order_acquire) == n; }

private:
	std::atomic_flag      m_busy = ATOMIC_FLAG_INIT;
	std::atomic<uint32_t> m_ended {0};
};

} // namespace Libs::Graphics::NativeGpu

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESTREAMFLUSH_H_
