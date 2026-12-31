#include "kernel/eventFlag.h"
#include "kernel/handleTable.h"
#include "kernel/longWait.h"
#include "kernel/sharedAttribute.h"
#include "kernel/waitSlot.h"

#include "common/assert.h"
#include "common/liveFlags.h"
#include "common/common.h"
#include "common/dipRecorder.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "libs/errno.h"
#include "libs/libs.h"

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

#ifdef KYTY_EVENT_FLAG_INTERLEAVING
namespace Libs::LibKernel::EventFlag::Interleaving {
#else
namespace Libs::LibKernel::EventFlag {
#endif

LIB_NAME("libkernel", "libkernel");

// One flag's place in the table (kernel/handleTable.h): its memory stays, and every step below that changes it checks
// that it still holds the life the caller's handle named.
class alignas(64) KernelEventFlagObject {
public:
	enum class Result { Ok, AlreadyWaiting, TimedOut, Canceled, Deleted, Gone };

	enum class ClearMode { None, All, Bits };

	enum class WaitMode { And, Or };

	static constexpr const char* KIND_NAME = "event flag";

	KernelEventFlagObject() = default;

	KYTY_CLASS_NO_COPY(KernelEventFlagObject);

	[[nodiscard]] uint32_t Life() const { return static_cast<uint32_t>(m_word.life.load(std::memory_order_acquire)); }

	[[nodiscard]] uint32_t NotedLife() const { return m_noted_life.load(std::memory_order_acquire); } // HandleTable

	// A new flag in this place; returns its life.
	uint32_t Open(const char* name, bool single, uint64_t bits);
	Result   Close(uint32_t life);

	Result Set(uint32_t life, uint64_t bits);
	Result Clear(uint32_t life, uint64_t bits);
	Result Cancel(uint32_t life, uint64_t bits, int* num_waiting_threads);
	Result Wait(uint32_t life, uint64_t bits, WaitMode wait_mode, ClearMode clear_mode, uint64_t* result,
	            uint32_t* ptr_micros);

	Result Poll(uint32_t life, uint64_t bits, WaitMode wait_mode, ClearMode clear_mode, uint64_t* result) {
		uint32_t micros = 0;
		return Wait(life, bits, wait_mode, clear_mode, result, &micros);
	}

private:
	// The bits and the life they belong to. Under m_mutex the life does not change and the bits are changed alone; a
	// lockless Set or Wait changes them in one step with a look at the life (ChangeInLife).
	struct alignas(16) Word {
		std::atomic<uint64_t> bits {0};
		std::atomic<uint64_t> life {0};
	};

	enum class Step { Done, Again, Gone };

	// bits: `*expected` -> `desired`, if the life is still `life`. Again: `*expected` holds the bits there are now.
	static Step ChangeInLife(Word* word, uint64_t* expected, uint64_t desired, uint32_t life) {
		uint64_t low  = *expected;
		uint64_t high = life;
		bool     done = false;
		asm volatile("lock cmpxchg16b %[word]"
		             : [word] "+m"(*word), "+a"(low), "+d"(high), "=@ccz"(done)
		             : "b"(desired), "c"(static_cast<uint64_t>(life))
		             : "memory");
		if (done) {
			return Step::Done;
		}
		*expected = low;
		return high == life ? Step::Again : Step::Gone;
	}

	// A thread in Wait, on its own stack, in m_waiters while it sleeps. Set releases only the waiters whose condition
	// the new bits meet, in the order they came, and hands each its result there: the bits as they were when it was
	// released, its clear mode applied before the next waiter is looked at (as the console's kernel does). Waking every
	// waiter on every Set had a title's eight job threads, each waiting for its own bits, wake some 12,000 times a
	// second each to find nothing, about six of the BC-250's twelve hardware threads (a title, 2026-11-27).
	// A released waiter returns without the lock (WaitSlot).
	struct Waiter {
		uint64_t bits;
		WaitMode wait_mode;
		ClearMode clear_mode;
		Result   result      = Result::Ok;
		uint64_t result_bits = 0;
		WaitSlot slot;
	};

	static bool Met(uint64_t bits, WaitMode wait_mode, uint64_t value) {
		return (wait_mode == WaitMode::And && (value & bits) == bits) || (wait_mode == WaitMode::Or && (value & bits) != 0);
	}

	static uint64_t Cleared(ClearMode clear_mode, uint64_t bits, uint64_t value) {
		switch (clear_mode) {
			case ClearMode::All: return 0;
			case ClearMode::Bits: return value & ~bits;
			case ClearMode::None: break;
		}
		return value;
	}

	// The waiters ReleaseMet released but has not woken yet (KYTY_EVENT_FLAG_WAKE_UNLOCKED, Set only, with
	// KYTY_WAIT_WAKE_AFTER_LOCK unset): their futex words, for the caller to wake once it left m_mutex. Past MAX the
	// waiters go to `wakes`, which then wakes them under the lock.
	struct LateWakes {
		static constexpr size_t MAX = 16;
		uint32_t*               words[MAX];
		size_t                  num = 0;
	};

	// Both release through `wakes` (waitSlot.h), declared by the caller before it took m_mutex.
	void ReleaseMet(uint64_t set_bits, WaitWakes* wakes, LateWakes* late = nullptr,
	                std::optional<uint64_t> final_mask = std::nullopt);
	void ReleaseAll(Result result, WaitWakes* wakes);
	void RemoveWaiter(Waiter* waiter);

	// The bits change only in single atomic steps, each the whole of one call's effect, so that a Set that found no
	// waiter can store its bits without the lock. Everything else takes m_mutex, and every holder of it first releases
	// the waiters such a Set's bits meet (ReleaseMet(0)), so they come before what the holder does next.
	Word                 m_word;
	std::mutex           m_mutex;
	// Threads in Wait from before they read the bits until they leave m_waiters; a Set reads it after it stored its
	// bits, a Wait counts itself before it reads them, so one of the two sees the other.
	std::atomic<int> m_num_waiters {0};

	// What the calls only read, and the lists of the holder of m_mutex.
	alignas(64) std::atomic<uint32_t> m_noted_life {0};
	bool                 m_single_thread = false;
	char                 m_name[32] {}; // for a debugger
	std::vector<Waiter*> m_waiters;
	std::vector<Waiter*> m_releasing;
};

static HandleTable<KernelEventFlagObject, 1> g_event_flags;

namespace {

struct EventFlagWaitMode {
	KernelEventFlagObject::WaitMode  wait  = KernelEventFlagObject::WaitMode::And;
	KernelEventFlagObject::ClearMode clear = KernelEventFlagObject::ClearMode::None;
};

// A mode with neither or an unknown wait condition, or an unknown clear mode, is the caller's error and returns EINVAL
// (as upstream does since 727ccd1c), not a reason to stop the emulator.
bool DecodeEventFlagWaitMode(uint32_t wait_mode, EventFlagWaitMode* mode) {
	switch (wait_mode & 0xfu) {
		case 0x01: mode->wait = KernelEventFlagObject::WaitMode::And; break;
		case 0x02: mode->wait = KernelEventFlagObject::WaitMode::Or; break;
		default: return false;
	}

	switch (wait_mode & 0xf0u) {
		case 0x00: mode->clear = KernelEventFlagObject::ClearMode::None; break;
		case 0x10: mode->clear = KernelEventFlagObject::ClearMode::All; break;
		case 0x20: mode->clear = KernelEventFlagObject::ClearMode::Bits; break;
		default: return false;
	}

	return true;
}

} // namespace

// Under m_mutex: Set's `set_bits` (none for a holder that only settles a Set made without the lock) and the waiters
// they release, in order, each one's clear mode applied before the next is looked at, stored in one step.
void KernelEventFlagObject::ReleaseMet(uint64_t set_bits, WaitWakes* wakes, LateWakes* late,
                                       std::optional<uint64_t> final_mask) {
	uint64_t old = m_word.bits.load();
	for (;;) {
		uint64_t value = old | set_bits;
		m_releasing.clear();
		for (auto* w: m_waiters) {
			if (value == 0) {
				break;
			}
			if (Met(w->bits, w->wait_mode, value)) {
				w->result_bits = value;
				m_releasing.push_back(w);
				value = Cleared(w->clear_mode, w->bits, value);
			}
		}
#ifdef KYTY_EVENT_FLAG_INTERLEAVING
		BeforeValidation();
#endif
		// Clear must validate even an unchanged snapshot: a lockless Set may have published
		// since the scan. A failed CAS restarts selection before any slot is released.
		if (final_mask) {
			value &= *final_mask;
		} else if (value == old) {
			break;
		}
		if (m_word.bits.compare_exchange_strong(old, value)) {
			break;
		}
	}
	if (m_releasing.empty()) {
		return;
	}
	size_t next = 0;
	size_t kept = 0;
	for (auto* w: m_waiters) {
		if (next < m_releasing.size() && m_releasing[next] == w) {
			next++;
		} else {
			m_waiters[kept++] = w;
		}
	}
	m_waiters.resize(kept);
	m_num_waiters.fetch_sub(static_cast<int>(m_releasing.size()));
	for (auto* w: m_releasing) {
		w->result = Result::Ok;
		if (late != nullptr && late->num < LateWakes::MAX) {
			// `w` is not touched after this: its thread may return as soon as the slot says released.
			if (uint32_t* word = w->slot.ReleaseNoWake(); word != nullptr) {
				late->words[late->num++] = word;
			}
			continue;
		}
		wakes->Release(&w->slot);
	}
	m_releasing.clear();
}

// Under m_mutex: every waiter leaves with `result` and the bits (a cancel, a delete).
void KernelEventFlagObject::ReleaseAll(Result result, WaitWakes* wakes) {
	const uint64_t bits = m_word.bits.load();
	auto           waiters = std::move(m_waiters);
	m_waiters.clear();
	m_num_waiters.fetch_sub(static_cast<int>(waiters.size()));
	for (auto* w: waiters) {
		w->result      = result;
		w->result_bits = bits;
		wakes->Release(&w->slot);
	}
}

void KernelEventFlagObject::RemoveWaiter(Waiter* waiter) {
	std::erase(m_waiters, waiter);
	m_num_waiters.fetch_sub(1);
}

uint32_t KernelEventFlagObject::Open(const char* name, bool single, uint64_t bits) {
	std::lock_guard lock(m_mutex);
	const uint32_t  life = Life() + 1;
	EXIT_IF((life & 1u) == 0 || !m_waiters.empty());
	std::strncpy(m_name, name, sizeof(m_name) - 1);
	m_single_thread = single;
	m_word.bits.store(bits, std::memory_order_relaxed);
	m_word.life.store(life, std::memory_order_release);
	m_noted_life.store(life, std::memory_order_release);
	return life;
}

// The life ends first: a lockless Set or Wait after this finds it over, the bits of one before it are settled here.
KernelEventFlagObject::Result KernelEventFlagObject::Close(uint32_t life) {
	WaitWakes       wakes;
	std::lock_guard lock(m_mutex);
	if (Life() != life) {
		return Result::Gone;
	}
	m_word.life.store(static_cast<uint32_t>(life + 1), std::memory_order_seq_cst);
	m_noted_life.store(life + 1, std::memory_order_release);
	ReleaseMet(0, &wakes);
	ReleaseAll(Result::Deleted, &wakes);
	return Result::Ok;
}

// KYTY_SYNC_FASTPATH=1, read once (superkeka#68): a Wait whose bits are met while no thread is queued takes them
// without m_mutex. Unset: every Wait goes through m_mutex as before.
static bool SyncFastPath() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_SYNC_FASTPATH");
		return v != nullptr && v[0] == '1';
	}();
	return on;
}

KernelEventFlagObject::Result KernelEventFlagObject::Wait(uint32_t life, uint64_t bits, WaitMode wait_mode,
                                                          ClearMode clear_mode, uint64_t* result,
                                                          uint32_t* ptr_micros) {
	const bool     infinitely = (ptr_micros == nullptr);
	const uint32_t micros     = (infinitely ? 0 : *ptr_micros);

	// Fast path: when no thread is queued in Wait and the bits already satisfy our condition,
	// consume them atomically without taking m_mutex or reading steady_clock.
	const bool fast = SyncFastPath();
	if (fast && m_num_waiters.load(std::memory_order_acquire) == 0) {
		uint64_t value = m_word.bits.load(std::memory_order_acquire);
		while (Met(bits, wait_mode, value)) {
			if (m_num_waiters.load(std::memory_order_acquire) != 0) {
				break;
			}
			// Without a clear the bits were this flag's if its life is not over after they were read.
			const uint64_t seen = value;
			const auto     step = clear_mode != ClearMode::None ? ChangeInLife(&m_word, &value, Cleared(clear_mode, bits, value), life)
			                      : Life() == life              ? Step::Done
			                                                    : Step::Gone;
			if (step == Step::Gone) {
				return Result::Gone;
			}
			if (step == Step::Done) {
				if (result != nullptr) {
					*result = seen;
				}
				return Result::Ok;
			}
		}
	}

	const auto start = fast && infinitely ? std::chrono::steady_clock::time_point {} : std::chrono::steady_clock::now();

	Waiter waiter {bits, wait_mode, clear_mode};

	{
		WaitWakes       wakes;
		std::lock_guard lock(m_mutex);

		if (Life() != life) {
			return Result::Gone;
		}
		if (m_single_thread && !m_waiters.empty()) {
			return Result::AlreadyWaiting;
		}

		m_num_waiters.fetch_add(1);
		ReleaseMet(0, &wakes);

		// Met already: the bits are taken with the clear mode applied, in one step.
		uint64_t value = m_word.bits.load();
		while (Met(bits, wait_mode, value)) {
			if (m_word.bits.compare_exchange_weak(value, Cleared(clear_mode, bits, value))) {
				m_num_waiters.fetch_sub(1);
				if (result != nullptr) {
					*result = value;
				}
				return Result::Ok;
			}
		}

		if (!infinitely && micros == 0) {
			m_num_waiters.fetch_sub(1);
			if (result != nullptr) {
				*result = value;
			}
			*ptr_micros = 0;
			return Result::TimedOut;
		}

		m_waiters.push_back(&waiter);
#ifdef KYTY_EVENT_FLAG_INTERLEAVING
		Registered();
#endif
	}

	if (!WaitForRelease(&waiter.slot, infinitely, micros, start)) {
		WaitWakes       wakes;
		std::lock_guard lock(m_mutex);
		// A Set may have released it since (or a delete, and this place may hold another flag by now), or stored bits
		// that do.
		if (!waiter.slot.Released()) {
			ReleaseMet(0, &wakes);
		}
		if (!waiter.slot.Released()) {
			RemoveWaiter(&waiter);
			waiter.result      = Result::TimedOut;
			waiter.result_bits = m_word.bits.load();
		}
	}

	if (result != nullptr) {
		*result = waiter.result_bits;
	}
	if (ptr_micros != nullptr) {
		const uint32_t elapsed = WaitElapsedMicros(start);
		*ptr_micros            = (elapsed >= micros ? 0 : micros - elapsed);
	}
	return waiter.result;
}

KernelEventFlagObject::Result KernelEventFlagObject::Set(uint32_t life, uint64_t bits) {
	// No one waits: the bits are stored without the lock. A Wait that counts itself meanwhile sees them, or is
	// released by them in its first look under the lock, before anything else is done there. Once they are stored the
	// answer is Ok, even if the flag was deleted since: by a thread they released.
	Result late_answer = Result::Gone;
	if (m_num_waiters.load() == 0) {
#ifdef KYTY_EVENT_FLAG_INTERLEAVING
		SawNoWaiters();
#endif
		uint64_t value = m_word.bits.load(std::memory_order_relaxed);
		for (;;) {
			const auto step = ChangeInLife(&m_word, &value, value | bits, life);
			if (step == Step::Gone) {
				return Result::Gone;
			}
			if (step == Step::Done) {
				break;
			}
		}
#ifdef KYTY_EVENT_FLAG_INTERLEAVING
		Published();
#endif
		if (m_num_waiters.load() == 0) {
			return Result::Ok;
		}
		bits        = 0;
		late_answer = Result::Ok;
	}

	// KYTY_EVENT_FLAG_WAKE_UNLOCKED=1 (live, common/liveFlags.h; off by default): the released waiters are woken after
	// m_mutex is left, not under it. The lock is held for no system call then, so another Set or Wait on this flag
	// waits less for it (a dense-city profile of a title had 1.4% of all CPU in futex wakes inside Set, 2026-12-10).
	// KYTY_WAIT_WAKE_AFTER_LOCK=1 (waitSlot.h) does this for every call that releases waiters, without the limit of 16,
	// and when it is set this flag is not looked at.
	if (!WaitWakeAfterLock()) {
		static const Common::Live::Int wake_unlocked("KYTY_EVENT_FLAG_WAKE_UNLOCKED", 0);
		if (wake_unlocked.Get() > 0) {
			LateWakes late;
			{
				WaitWakes       wakes;
				std::lock_guard lock(m_mutex);
				if (Life() != life) {
					return late_answer;
				}
				ReleaseMet(bits, &wakes, &late);
			}
			for (size_t i = 0; i < late.num; i++) {
				WaitSlot::Wake(late.words[i]);
			}
			return Result::Ok;
		}
	}

	WaitWakes       wakes;
	std::lock_guard lock(m_mutex);
	if (Life() != life) {
		return late_answer;
	}
	ReleaseMet(bits, &wakes);
	return Result::Ok;
}

KernelEventFlagObject::Result KernelEventFlagObject::Clear(uint32_t life, uint64_t bits) {
	WaitWakes       wakes;
	std::lock_guard lock(m_mutex);
	if (Life() != life) {
		return Result::Gone;
	}
	if (m_waiters.empty()) {
		m_word.bits.fetch_and(bits);
	} else {
		ReleaseMet(0, &wakes, nullptr, bits);
	}
	return Result::Ok;
}

KernelEventFlagObject::Result KernelEventFlagObject::Cancel(uint32_t life, uint64_t bits, int* num_waiting_threads) {
	WaitWakes       wakes;
	std::lock_guard lock(m_mutex);
	if (Life() != life) {
		return Result::Gone;
	}
	ReleaseMet(0, &wakes);

	if (num_waiting_threads != nullptr) {
		*num_waiting_threads = static_cast<int>(m_waiters.size());
	}

	m_word.bits.store(bits);
	ReleaseAll(Result::Canceled, &wakes);
	return Result::Ok;
}

int KYTY_SYSV_ABI KernelCreateEventFlag(KernelEventFlag* ef, const char* name, uint32_t attr,
                                        uint64_t init_pattern, const void* param) {
	PRINT_NAME();

	if (ef == nullptr || name == nullptr) {
		return KERNEL_ERROR_EINVAL;
	}

	attr = TakeSharedAttribute(attr, "event flag", name);
	if (param != nullptr || (attr & ~0x33u) != 0) {
		return KERNEL_ERROR_EINVAL;
	}

	bool single = true;

	// Arrival or priority order: the waiters are released in arrival order either way.
	switch (attr & 0x0fu) {
		case 0x00:
		case 0x01:
		case 0x02: break;
		default: return KERNEL_ERROR_EINVAL;
	}

	switch (attr & 0xf0u) {
		case 0x00:
		case 0x10: single = true; break;
		case 0x20: single = false; break;
		default: return KERNEL_ERROR_EINVAL;
	}

	uint32_t place  = 0;
	auto*    object = g_event_flags.Take(&place);
	if (object == nullptr) {
		return KERNEL_ERROR_ENOMEM;
	}
	*ef = g_event_flags.HandleOf(place, object->Open(name, single, init_pattern));

	LOGF("\tEventFlag create: %s\n", name);

	return OK;
}

int KYTY_SYSV_ABI KernelDeleteEventFlag(KernelEventFlag ef) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_event_flags.Find(ef, &life);
	// Of two threads that delete it at once, one closes it.
	if (object == nullptr || object->Close(life) != KernelEventFlagObject::Result::Ok) {
		return KERNEL_ERROR_ESRCH;
	}
	g_event_flags.Give(g_event_flags.PlaceOf(ef));

	return OK;
}

int KYTY_SYSV_ABI KernelWaitEventFlag(KernelEventFlag ef, uint64_t bit_pattern, uint32_t wait_mode,
                                      uint64_t* result_pat, KernelUseconds* timeout) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_event_flags.Find(ef, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}
	LongWait long_wait("event_flag", object, __builtin_return_address(0), bit_pattern);

	if (bit_pattern == 0) {
		return KERNEL_ERROR_EINVAL;
	}

	EventFlagWaitMode mode;
	if (!DecodeEventFlagWaitMode(wait_mode, &mode)) {
		return KERNEL_ERROR_EINVAL;
	}

	auto result = object->Wait(life, bit_pattern, mode.wait, mode.clear, result_pat, timeout);

	int ret = OK;

	switch (result) {
		case KernelEventFlagObject::Result::Ok: ret = OK; break;
		case KernelEventFlagObject::Result::AlreadyWaiting: ret = KERNEL_ERROR_EPERM; break;
		case KernelEventFlagObject::Result::TimedOut: ret = KERNEL_ERROR_ETIMEDOUT; break;
		case KernelEventFlagObject::Result::Canceled: ret = KERNEL_ERROR_ECANCELED; break;
		case KernelEventFlagObject::Result::Deleted: ret = KERNEL_ERROR_EACCES; break;
		case KernelEventFlagObject::Result::Gone: ret = KERNEL_ERROR_ESRCH; break;
	}

	return ret;
}

int KYTY_SYSV_ABI KernelPollEventFlag(KernelEventFlag ef, uint64_t bit_pattern, uint32_t wait_mode,
                                      uint64_t* result_pat) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_event_flags.Find(ef, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}

	if (bit_pattern == 0) {
		return KERNEL_ERROR_EINVAL;
	}

	EventFlagWaitMode mode;
	if (!DecodeEventFlagWaitMode(wait_mode, &mode)) {
		return KERNEL_ERROR_EINVAL;
	}

	auto result = object->Poll(life, bit_pattern, mode.wait, mode.clear, result_pat);

	int ret = OK;

	switch (result) {
		case KernelEventFlagObject::Result::Ok: ret = OK; break;
		case KernelEventFlagObject::Result::AlreadyWaiting: ret = KERNEL_ERROR_EPERM; break;
		case KernelEventFlagObject::Result::TimedOut:
		case KernelEventFlagObject::Result::Canceled:
		case KernelEventFlagObject::Result::Deleted: ret = KERNEL_ERROR_EBUSY; break;
		case KernelEventFlagObject::Result::Gone: ret = KERNEL_ERROR_ESRCH; break;
	}

	return ret;
}

int KYTY_SYSV_ABI KernelSetEventFlag(KernelEventFlag ef, uint64_t bit_pattern) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_event_flags.Find(ef, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}

	Common::DipRecorder::Signal(object);

	return object->Set(life, bit_pattern) == KernelEventFlagObject::Result::Ok ? OK : KERNEL_ERROR_ESRCH;
}

int KYTY_SYSV_ABI KernelClearEventFlag(KernelEventFlag ef, uint64_t bit_pattern) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_event_flags.Find(ef, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}

	return object->Clear(life, bit_pattern) == KernelEventFlagObject::Result::Ok ? OK : KERNEL_ERROR_ESRCH;
}

int KYTY_SYSV_ABI KernelCancelEventFlag(KernelEventFlag ef, uint64_t set_pattern,
                                        int* num_wait_threads) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_event_flags.Find(ef, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}

	return object->Cancel(life, set_pattern, num_wait_threads) == KernelEventFlagObject::Result::Ok ? OK : KERNEL_ERROR_ESRCH;
}

} // namespace Libs::LibKernel::EventFlag
