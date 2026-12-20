#ifndef KERNEL_WAITSLOT_H_
#define KERNEL_WAITSLOT_H_

#include "common/liveFlags.h"
#include "common/threads.h"
#include "common/config.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#if KYTY_PLATFORM == KYTY_PLATFORM_LINUX && !defined(__APPLE__)
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#define KYTY_WAIT_SLOT_FUTEX 1
#else
#include <condition_variable>
#include <mutex>
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace Libs::LibKernel {

// One thread blocked in a kernel object's wait (an event flag, a semaphore), on its own stack. The thread that
// releases it does so under the object's lock and hands it its result there, so the waiter, once released, needs
// neither the lock nor the object again: it does not wake to queue on the lock its releaser still holds.
//
// KYTY_WAIT_SPIN_US=<us> has a waiter spin that long before it sleeps; each sleep a spin saves is two context
// switches. Off by default: on the BC-250 a title's twelve job threads spinning 20 us cut their sleeps by a third but
// cost frame rate, as the spinners take the hardware threads the work runs on.
class WaitSlot {
public:
	WaitSlot() = default;
	WaitSlot(const WaitSlot&)            = delete;
	WaitSlot& operator=(const WaitSlot&) = delete;
#ifndef KYTY_WAIT_SLOT_FUTEX
	// The releaser may still be inside Release on the slot's mutex.
	~WaitSlot() { std::lock_guard<std::mutex> lock(m_mutex); }
#endif

	// The releaser, under the object's lock, after it wrote the waiter's result (callers go through WaitWakes::Release).
	void Release() {
#ifdef KYTY_WAIT_SLOT_FUTEX
		// A spinning waiter needs no wake. The waiter may return and its stack be reused before the wake: a futex wake
		// of a word no one waits on, or a spurious one of whatever waits there now, is harmless.
		if (m_state.exchange(RELEASED, std::memory_order_release) == SLEEPING) {
			syscall(SYS_futex, reinterpret_cast<uint32_t*>(&m_state), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
		}
#else
		std::lock_guard<std::mutex> lock(m_mutex);
		m_state.store(RELEASED, std::memory_order_release);
		m_cv.notify_one();
#endif
	}

#ifdef KYTY_WAIT_SLOT_FUTEX
	// Release in two steps, for a releaser that wants to leave the object's lock before the wake: ReleaseNoWake under
	// the lock returns the word to wake (nullptr: the waiter was not asleep), Wake after the lock is left. The waiter
	// may be gone by then: see Release.
	[[nodiscard]] uint32_t* ReleaseNoWake() {
		return m_state.exchange(RELEASED, std::memory_order_release) == SLEEPING ? reinterpret_cast<uint32_t*>(&m_state) : nullptr;
	}
	static void Wake(uint32_t* word) { syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0); }
#endif

	[[nodiscard]] bool Released() const { return m_state.load(std::memory_order_acquire) == RELEASED; }

	// Spins up to `micros` for the release; true when released.
	[[nodiscard]] bool Spin(uint32_t micros) const {
		if (micros == 0) {
			return Released();
		}
		const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(micros);
		for (;;) {
			for (int i = 0; i < 64; i++) {
				if (Released()) {
					return true;
				}
				Pause();
			}
			if (std::chrono::steady_clock::now() >= end) {
				return Released();
			}
		}
	}

	// Sleeps up to `micros` (a host signal may end it sooner); true when released.
	[[nodiscard]] bool Sleep(uint32_t micros) {
#ifdef KYTY_WAIT_SLOT_FUTEX
		uint32_t expected = WAITING;
		if (!m_state.compare_exchange_strong(expected, SLEEPING, std::memory_order_acquire)) {
			return true;
		}
		timespec timeout {static_cast<time_t>(micros / 1000000u), static_cast<long>(micros % 1000000u) * 1000};
		syscall(SYS_futex, reinterpret_cast<uint32_t*>(&m_state), FUTEX_WAIT_PRIVATE, SLEEPING, &timeout, nullptr, 0);
		expected = SLEEPING;
		return !m_state.compare_exchange_strong(expected, WAITING, std::memory_order_acquire);
#else
		std::unique_lock<std::mutex> lock(m_mutex);
		return m_cv.wait_for(lock, std::chrono::microseconds(micros), [this] { return Released(); });
#endif
	}

	// KYTY_WAIT_SPIN_US, 0 (no spin) when unset. Live (common/liveFlags.h): it can be changed while a game runs.
	static uint32_t SpinMicros() {
		static const Common::Live::Int micros("KYTY_WAIT_SPIN_US", 0);
		const int v = micros.Get();
		return v > 0 ? static_cast<uint32_t>(v) : 0u;
	}

private:
	static void Pause() {
#if defined(__x86_64__) || defined(_M_X64)
		_mm_pause();
#elif defined(__aarch64__)
		__asm__ __volatile__("yield");
#endif
	}

	static constexpr uint32_t WAITING  = 0;
	static constexpr uint32_t RELEASED = 1;
	static constexpr uint32_t SLEEPING = 2;

	std::atomic<uint32_t> m_state {WAITING};
#ifndef KYTY_WAIT_SLOT_FUTEX
	std::mutex              m_mutex;
	std::condition_variable m_cv;
#endif
};

// KYTY_WAIT_WAKE_AFTER_LOCK=1, read once (superkeka, KytyPS5-Native a57cce471 "kernel: wake waiters after the lock"):
// every event flag and semaphore call that releases waiters wakes them after it left the object's lock, not under it
// (WaitWakes). Woken under the lock, a waiter that comes straight back to wait again queues on the lock its releaser
// still holds, for long when it took the releaser's CPU. Unset: each waiter is woken under the lock, as before. Linux
// only (futex slots); elsewhere the slot's own mutex and condition variable wake it under the lock either way.
inline bool WaitWakeAfterLock() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_WAIT_WAKE_AFTER_LOCK");
		const bool  b = v != nullptr && v[0] == '1' && v[1] == '\0';
		if (b) {
#ifdef KYTY_WAIT_SLOT_FUTEX
			std::fprintf(stderr, "kernel: KYTY_WAIT_WAKE_AFTER_LOCK: event flag and semaphore waiters are woken after the object's lock\n");
#else
			std::fprintf(stderr, "kernel: KYTY_WAIT_WAKE_AFTER_LOCK: no effect on this platform (no futex wait slots)\n");
#endif
		}
		return b;
	}();
	return on;
}

// The waiters one call releases under an object's lock. Declared before the lock, so destroyed after it is left: with
// KYTY_WAIT_WAKE_AFTER_LOCK=1 Release only marks the slot released and the destructor wakes the sleepers; unset,
// Release is WaitSlot::Release, waking under the lock, and the destructor has nothing to do. Every release of a WaitSlot
// goes through one of these (or the event flag's KYTY_EVENT_FLAG_WAKE_UNLOCKED list): a caller that marked a slot
// released and never woke it would leave its waiter asleep until its sleep slice ends.
// Bound: one word per released waiter that was asleep, at most the object's waiters (each a guest thread); the first 16
// in place, the rest in m_more, freed with this.
class WaitWakes {
public:
	WaitWakes(): m_after_lock(WaitWakeAfterLock()) {}
	~WaitWakes() {
#ifdef KYTY_WAIT_SLOT_FUTEX
		// The waiters may have returned and their stacks been reused: see WaitSlot::Release.
		for (size_t i = 0; i < m_count; i++) {
			WaitSlot::Wake(m_words[i]);
		}
		for (uint32_t* word: m_more) {
			WaitSlot::Wake(word);
		}
#endif
	}
	WaitWakes(const WaitWakes&)            = delete;
	WaitWakes& operator=(const WaitWakes&) = delete;

	// Under the object's lock, after the waiter's result is written; the slot is not touched after this.
	void Release(WaitSlot* slot) {
#ifdef KYTY_WAIT_SLOT_FUTEX
		if (m_after_lock) {
			uint32_t* word = slot->ReleaseNoWake();
			if (word == nullptr) {
				return;
			}
			if (m_count < IN_PLACE) {
				m_words[m_count++] = word;
			} else {
				m_more.push_back(word);
			}
			return;
		}
#else
		(void)m_after_lock;
#endif
		slot->Release();
	}

private:
	bool m_after_lock;
#ifdef KYTY_WAIT_SLOT_FUTEX
	static constexpr size_t IN_PLACE = 16;

	size_t                 m_count = 0;
	uint32_t*              m_words[IN_PLACE];
	std::vector<uint32_t*> m_more;
#endif
};

void KernelPollPendingSignalsForCurrentThread();

// Microseconds since `start`, saturated.
inline uint32_t WaitElapsedMicros(std::chrono::steady_clock::time_point start) {
	const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
	return micros >= 0xffffffffll ? 0xffffffffu : static_cast<uint32_t>(micros);
}

// A registered waiter, the object's lock not held: spins, then sleeps in slices (Common::GuestWaitSliceMicros: 10 ms on
// Windows, where a guest signal is dispatched between them; on Linux it comes as a host signal inside the sleep), until released or, for a timed wait, `micros` after `start`.
// True when released; when false the caller takes the lock and looks again, as a release may have come since.
inline bool WaitForRelease(WaitSlot* slot, bool infinitely, uint32_t micros, std::chrono::steady_clock::time_point start) {
	const uint32_t SIGNAL_POLL_MICROS = Common::GuestWaitSliceMicros();

	uint32_t spin = WaitSlot::SpinMicros();
	if (!infinitely && spin > micros) {
		spin = micros;
	}
	if (slot->Spin(spin)) {
		return true;
	}
	for (;;) {
		uint32_t slice = SIGNAL_POLL_MICROS;
		if (!infinitely) {
			const uint32_t elapsed = WaitElapsedMicros(start);
			if (elapsed >= micros) {
				return slot->Released();
			}
			slice = std::min(slice, micros - elapsed);
		}
		if (slot->Sleep(slice)) {
			return true;
		}
		KernelPollPendingSignalsForCurrentThread();
		if (slot->Released()) {
			return true;
		}
	}
}

} // namespace Libs::LibKernel

#endif /* KERNEL_WAITSLOT_H_ */
