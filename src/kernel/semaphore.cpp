#include "kernel/semaphore.h"
#include "kernel/consoleRules.h"
#include "kernel/handleTable.h"
#include "kernel/longWait.h"
#include "kernel/sharedAttribute.h"
#include "kernel/waitSlot.h"

#include "common/assert.h"
#include "common/cancelWait.h"
#include "common/dipRecorder.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "common/timer.h"
#include "libs/errno.h"
#include "libs/libs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Libs::LibKernel {
void KernelPollPendingSignalsForCurrentThread();
} // namespace Libs::LibKernel

namespace Libs::LibKernel::Semaphore {

LIB_NAME("libkernel", "libkernel");

// Signal and Wait take and give counts without m_mutex while no thread is queued (superkeka#68; m_num_waiters is looked
// at only then). KYTY_SYNC_FASTPATH=0, read once: every call goes through m_mutex.
static bool SyncFastPath() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_SYNC_FASTPATH");
		return v == nullptr || v[0] != '0';
	}();
	return on;
}

// One semaphore's place in the table (kernel/handleTable.h): its memory stays, and every step below that changes it
// checks that it still holds the life the caller's handle named.
class alignas(64) KernelSemaObject {
public:
	enum class Result { Ok, TimedOut, Canceled, Deleted, InvalCount, Gone };

	static constexpr const char* KIND_NAME = "semaphore";

	KernelSemaObject() = default;

	KYTY_CLASS_NO_COPY(KernelSemaObject);

	[[nodiscard]] uint32_t Life() const { return LifeOf(m_state.load(std::memory_order_acquire)); }

	[[nodiscard]] uint32_t NotedLife() const { return m_noted_life.load(std::memory_order_acquire); } // HandleTable

	// A new semaphore in this place; returns its life.
	uint32_t Open(const char* name, bool fifo, int init_count, int max_count);
	Result   Close(uint32_t life);

	Result Cancel(uint32_t life, int set_count, int* num_waiting_threads);
	Result Signal(uint32_t life, int signal_count);
	Result Wait(uint32_t life, int need_count, uint32_t* ptr_micros);

	Result Poll(uint32_t life, int need_count) {
		uint32_t micros = 0;
		return Wait(life, need_count, &micros);
	}

private:
	// A thread in Wait, on its own stack, in m_waiting_threads while it sleeps. A signal releases only the waiters it
	// gives counts to and hands each its result there; a released waiter returns without the lock (WaitSlot).
	struct WaitingThread {
		int      priority   = 700;
		int      need_count = 0;
		Result   result     = Result::TimedOut;
		WaitSlot slot;
	};

	static constexpr uint32_t LifeOf(uint64_t state) { return static_cast<uint32_t>(state >> 32u); }
	static constexpr int      CountOf(uint64_t state) { return static_cast<int>(static_cast<uint32_t>(state)); }
	static constexpr uint64_t StateOf(uint32_t life, int count) {
		return (static_cast<uint64_t>(life) << 32u) | static_cast<uint32_t>(count);
	}

	// Under m_mutex: the count goes from `state` to `count`. Without the fast paths nothing else touches it; with them a
	// lockless Signal or Wait may have been there first, then `state` is read again and this is false.
	bool Change(uint64_t* state, int count) {
		const uint64_t next = StateOf(LifeOf(*state), count);
		if (!SyncFastPath()) {
			m_state.store(next, std::memory_order_relaxed);
			return true;
		}
		return m_state.compare_exchange_strong(*state, next, std::memory_order_seq_cst, std::memory_order_seq_cst);
	}

	void CountWaiters(int more) {
		if (SyncFastPath()) {
			m_num_waiters.fetch_add(more, std::memory_order_seq_cst);
		}
	}

	void AddWaiter(WaitingThread* waiter);
	void RemoveWaiter(WaitingThread* waiter);
	// These release through `wakes` (waitSlot.h), declared by the caller before it took m_mutex.
	void WakeWaiters(WaitWakes* wakes);
	void ReleaseAll(Result result, WaitWakes* wakes);

	std::atomic<uint64_t> m_state {0}; // the life (high half) and the count (low half), changed in one step
	// Fast paths only: threads in Wait from before they look at the count under m_mutex until they leave m_waiting_threads
	// (changed under m_mutex). A lockless Signal looks at it after it gave its count, a Wait counts itself before it reads the count, so
	// one of the two sees the other.
	std::atomic<int> m_num_waiters {0};
	std::mutex       m_mutex;

	// What the calls only read.
	alignas(64) std::atomic<uint32_t> m_noted_life {0};
	std::atomic<int>            m_max_count {0};
	int                         m_init_count = 0;
	bool                        m_fifo_order = false;
	std::vector<WaitingThread*> m_waiting_threads;
	char                        m_name[32] {}; // for a debugger
};

static HandleTable<KernelSemaObject, 0> g_semas;

uint32_t KernelSemaObject::Open(const char* name, bool fifo, int init_count, int max_count) {
	std::lock_guard lock(m_mutex);
	const uint32_t  life = Life() + 1;
	EXIT_IF((life & 1u) == 0 || !m_waiting_threads.empty());
	std::strncpy(m_name, name, sizeof(m_name) - 1);
	m_fifo_order = fifo;
	m_init_count = init_count;
	m_max_count.store(max_count, std::memory_order_relaxed);
	m_state.store(StateOf(life, init_count), std::memory_order_release);
	m_noted_life.store(life, std::memory_order_release);
	return life;
}

// The life ends first: a lockless Signal or Wait after this finds it over, one before it is settled here.
KernelSemaObject::Result KernelSemaObject::Close(uint32_t life) {
	WaitWakes       wakes;
	std::lock_guard lock(m_mutex);
	if (Life() != life) {
		return Result::Gone;
	}
	m_state.store(StateOf(life + 1, 0), std::memory_order_seq_cst);
	m_noted_life.store(life + 1, std::memory_order_release);
	ReleaseAll(Result::Deleted, &wakes);
	return Result::Ok;
}

// Under m_mutex: every waiter leaves with `result` (a cancel, a delete).
void KernelSemaObject::ReleaseAll(Result result, WaitWakes* wakes) {
	CountWaiters(-static_cast<int>(m_waiting_threads.size()));
	for (auto* waiter: m_waiting_threads) {
		waiter->result = result;
		wakes->Release(&waiter->slot);
	}
	m_waiting_threads.clear();
}

KernelSemaObject::Result KernelSemaObject::Cancel(uint32_t life, int set_count, int* num_waiting_threads) {
	WaitWakes       wakes;
	std::lock_guard lock(m_mutex);

	if (Life() != life) {
		return Result::Gone;
	}
	if (set_count > m_max_count.load(std::memory_order_relaxed)) {
		return Result::InvalCount;
	}
	if (num_waiting_threads != nullptr) {
		*num_waiting_threads = static_cast<int>(m_waiting_threads.size());
	}
	m_state.store(StateOf(life, set_count < 0 ? m_init_count : set_count), std::memory_order_seq_cst);
	ReleaseAll(Result::Canceled, &wakes);

	return Result::Ok;
}

KernelSemaObject::Result KernelSemaObject::Signal(uint32_t life, int signal_count) {
	if (signal_count < 1) {
		return Life() == life ? Result::InvalCount : Result::Gone;
	}
	// The highest count that still has room for it.
	const auto room = static_cast<int64_t>(m_max_count.load(std::memory_order_relaxed)) - signal_count;

	// Lockless while no waiter is registered: Dekker-ordered with Wait's m_num_waiters increment.
	if (SyncFastPath() && m_num_waiters.load(std::memory_order_seq_cst) == 0) {
		uint64_t state = m_state.load(std::memory_order_seq_cst);
		for (;;) {
			if (LifeOf(state) != life) {
				return Result::Gone;
			}
			if (CountOf(state) > room) {
				return Result::InvalCount;
			}
			if (m_state.compare_exchange_weak(state, StateOf(life, CountOf(state) + signal_count), std::memory_order_seq_cst,
			                                  std::memory_order_seq_cst)) {
				if (m_num_waiters.load(std::memory_order_seq_cst) == 0) {
					return Result::Ok;
				}
				// A waiter arrived concurrently: release it under the lock. The count is given already, so the answer
				// is Ok even if the semaphore was deleted since: by a thread this signal released.
				WaitWakes       wakes;
				std::lock_guard lock(m_mutex);
				if (Life() == life) {
					WakeWaiters(&wakes);
				}
				return Result::Ok;
			}
			if (m_num_waiters.load(std::memory_order_seq_cst) != 0) {
				break;
			}
		}
	}

	WaitWakes       wakes;
	std::lock_guard lock(m_mutex);

	uint64_t state = m_state.load(std::memory_order_seq_cst);
	do {
		if (LifeOf(state) != life) {
			return Result::Gone;
		}
		if (CountOf(state) > room) {
			return Result::InvalCount;
		}
	} while (!Change(&state, CountOf(state) + signal_count));

	WakeWaiters(&wakes);

	return Result::Ok;
}

void KernelSemaObject::AddWaiter(WaitingThread* waiter) {
	if (m_fifo_order) {
		m_waiting_threads.push_back(waiter);
		return;
	}

	auto it = m_waiting_threads.begin();
	while (it != m_waiting_threads.end() && (*it)->priority <= waiter->priority) {
		++it;
	}
	m_waiting_threads.insert(it, waiter);
}

void KernelSemaObject::RemoveWaiter(WaitingThread* waiter) {
	auto it = std::find(m_waiting_threads.begin(), m_waiting_threads.end(), waiter);
	if (it != m_waiting_threads.end()) {
		m_waiting_threads.erase(it);
		CountWaiters(-1);
	}
}

// Under m_mutex: gives the waiters the counts there are, in order.
void KernelSemaObject::WakeWaiters(WaitWakes* wakes) {
	uint64_t state   = m_state.load(std::memory_order_seq_cst);
	bool     skipped = false;
	for (auto it = m_waiting_threads.begin(); it != m_waiting_threads.end() && CountOf(state) > 0;) {
		WaitingThread* waiter = *it;
		if (waiter->need_count > CountOf(state)) {
			// On a console the counts wait for the first in the queue (a Poll, or a Wait that finds enough, may still
			// take them), and stay free when it times out.
			if (ConsoleRulesOn()) {
				if (std::any_of(it, m_waiting_threads.end(), [&](const WaitingThread* other) { return other->need_count <= CountOf(state); })) {
					(void)ConsoleRuleApplies(ConsoleRule::SemaphoreQueueHead);
				}
				break;
			}
			skipped = true;
			++it;
			continue;
		}
		if (skipped) {
			(void)ConsoleRuleApplies(ConsoleRule::SemaphoreQueueHead);
		}
		const int left = CountOf(state) - waiter->need_count;
		if (!Change(&state, left)) {
			continue;
		}
		state          = StateOf(LifeOf(state), left);
		waiter->result = Result::Ok;
		it             = m_waiting_threads.erase(it);
		CountWaiters(-1);
		wakes->Release(&waiter->slot);
	}
}

KernelSemaObject::Result KernelSemaObject::Wait(uint32_t life, int need_count, uint32_t* ptr_micros) {
	const bool fast = SyncFastPath();
	if (need_count < 1 || need_count > m_max_count.load(std::memory_order_relaxed)) {
		return Life() == life ? Result::InvalCount : Result::Gone;
	}

	// Lockless while no waiter is queued and there are enough counts.
	if (fast && m_num_waiters.load(std::memory_order_acquire) == 0) {
		uint64_t state = m_state.load(std::memory_order_acquire);
		while (LifeOf(state) == life && CountOf(state) >= need_count && m_num_waiters.load(std::memory_order_acquire) == 0) {
			if (m_state.compare_exchange_weak(state, StateOf(life, CountOf(state) - need_count), std::memory_order_acq_rel,
			                                  std::memory_order_acquire)) {
				return Result::Ok;
			}
		}
	}

	const bool     infinitely = (ptr_micros == nullptr);
	const uint32_t micros     = (infinitely ? 0 : *ptr_micros);
	const auto     start      = infinitely ? std::chrono::steady_clock::time_point {} : std::chrono::steady_clock::now();

	WaitingThread waiter {};

	{
		WaitWakes       wakes;
		std::lock_guard lock(m_mutex);

		if (Life() != life) {
			return Result::Gone;
		}

		// Registered before the count is read (see m_num_waiters). A lockless Signal may have given counts that a queued
		// waiter needs: they go to it first.
		CountWaiters(1);
		if (fast) {
			WakeWaiters(&wakes);
		}

		uint64_t state = m_state.load(std::memory_order_seq_cst);
		while (CountOf(state) >= need_count) {
			if (Change(&state, CountOf(state) - need_count)) {
				CountWaiters(-1);
				return Result::Ok;
			}
		}

		if (!infinitely && micros == 0) {
			CountWaiters(-1);
			return Result::TimedOut;
		}

		waiter.priority   = (m_fifo_order ? 0 : Libs::LibKernel::PthreadGetCurrentPriorityForKernel());
		waiter.need_count = need_count;
		AddWaiter(&waiter);
	}

	if (!WaitForRelease(&waiter.slot, infinitely, micros, start)) {
		WaitWakes       wakes;
		std::lock_guard lock(m_mutex);
		// A signal may have released it since (or a delete, and this place may hold another semaphore by now); a lockless
		// one may have given counts that do.
		if (!waiter.slot.Released() && fast) {
			WakeWaiters(&wakes);
		}
		if (!waiter.slot.Released()) {
			RemoveWaiter(&waiter);
			waiter.result = Result::TimedOut;
		}
	}

	if (ptr_micros != nullptr) {
		const uint32_t elapsed = WaitElapsedMicros(start);
		*ptr_micros            = (waiter.result == Result::TimedOut || elapsed >= micros ? 0 : micros - elapsed);
	}
	return waiter.result;
}

int KYTY_SYSV_ABI KernelCreateSema(KernelSema* sem, const char* name, uint32_t attr, int init,
                                   int max, void* opt) {
	PRINT_NAME();

	EXIT_NOT_IMPLEMENTED(sem == nullptr);

	if (name == nullptr) {
		return KERNEL_ERROR_EINVAL;
	}
	attr = TakeSharedAttribute(attr, "semaphore", name);
	if (attr > 2 || init < 0 || max <= 0 || init > max) {
		return KERNEL_ERROR_EINVAL;
	}

	bool fifo = false;

	switch (attr) {
		case 0x01: fifo = true; break;
		case 0x02:
		default: fifo = false; break;
	}

	uint32_t place  = 0;
	auto*    object = g_semas.Take(&place);
	if (object == nullptr) {
		return KERNEL_ERROR_ENOMEM;
	}
	*sem = g_semas.HandleOf(place, object->Open(name, fifo, init, max));

	return OK;
}

int KYTY_SYSV_ABI KernelDeleteSema(KernelSema sem) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_semas.Find(sem, &life);
	// Of two threads that delete it at once, one closes it.
	if (object == nullptr || object->Close(life) != KernelSemaObject::Result::Ok) {
		return KERNEL_ERROR_ESRCH;
	}
	g_semas.Give(g_semas.PlaceOf(sem));

	return OK;
}

int KYTY_SYSV_ABI KernelWaitSema(KernelSema sem, int need, KernelUseconds* time) {
	uint32_t life   = 0;
	auto*    object = g_semas.Find(sem, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}
	LongWait long_wait("sema", object, __builtin_return_address(0), static_cast<uint64_t>(need));

	auto result = object->Wait(life, need, time);

	int ret = OK;

	switch (result) {
		case KernelSemaObject::Result::Ok: ret = OK; break;
		case KernelSemaObject::Result::InvalCount: ret = KERNEL_ERROR_EINVAL; break;
		case KernelSemaObject::Result::TimedOut: ret = KERNEL_ERROR_ETIMEDOUT; break;
		case KernelSemaObject::Result::Canceled: ret = KERNEL_ERROR_ECANCELED; break;
		case KernelSemaObject::Result::Deleted: ret = KERNEL_ERROR_EACCES; break;
		case KernelSemaObject::Result::Gone: ret = KERNEL_ERROR_ESRCH; break;
	}

	return ret;
}

int KYTY_SYSV_ABI KernelPollSema(KernelSema sem, int need) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_semas.Find(sem, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}

	auto result = object->Poll(life, need);

	int ret = OK;

	switch (result) {
		case KernelSemaObject::Result::Ok: ret = OK; break;
		case KernelSemaObject::Result::InvalCount: ret = KERNEL_ERROR_EINVAL; break;
		case KernelSemaObject::Result::TimedOut:
		case KernelSemaObject::Result::Canceled:
		case KernelSemaObject::Result::Deleted: ret = KERNEL_ERROR_EBUSY; break;
		case KernelSemaObject::Result::Gone: ret = KERNEL_ERROR_ESRCH; break;
	}

	return ret;
}

int KYTY_SYSV_ABI KernelSignalSema(KernelSema sem, int count) {
	uint32_t life   = 0;
	auto*    object = g_semas.Find(sem, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}

	Common::DipRecorder::Signal(object);
	const auto result = object->Signal(life, count);

	return result == KernelSemaObject::Result::Ok     ? OK
	       : result == KernelSemaObject::Result::Gone ? KERNEL_ERROR_ESRCH
	                                                  : KERNEL_ERROR_EINVAL;
}

int KYTY_SYSV_ABI KernelCancelSema(KernelSema sem, int count, int* threads) {
	PRINT_NAME();

	uint32_t life   = 0;
	auto*    object = g_semas.Find(sem, &life);
	if (object == nullptr) {
		return KERNEL_ERROR_ESRCH;
	}

	const auto result = object->Cancel(life, count, threads);

	return result == KernelSemaObject::Result::Ok     ? OK
	       : result == KernelSemaObject::Result::Gone ? KERNEL_ERROR_ESRCH
	                                                  : KERNEL_ERROR_EINVAL;
}

} // namespace Libs::LibKernel::Semaphore

namespace Libs::Posix {

LIB_NAME("Posix", "libkernel");

namespace {

constexpr uint16_t POSIX_SEM_MAGIC        = 0x09fa;
constexpr int      POSIX_SEM_VALUE_MAX    = 0x7fffffff;

struct PosixSemGuest {
	uint16_t          magic;
	uint16_t          nameid;
	volatile uint32_t has_waiters;
	volatile uint32_t count;
	uint32_t          flags;
};

static_assert(sizeof(PosixSemGuest) == 16);

class PosixSemPrivate {
public:
	PosixSemPrivate(PosixSemGuest* guest, unsigned int value, uint32_t flags)
	    : m_guest(guest), m_count(static_cast<int>(value)) {
		SyncGuest(flags);
	}

	// A cancellation point, also when it does not have to wait (as in FreeBSD 11's sem_new.c).
	int Wait(uint32_t* micros) {
#if KYTY_PLATFORM != KYTY_PLATFORM_WINDOWS
		pthread_testcancel();
#endif
		std::unique_lock lock(m_mutex);

		uint32_t      elapsed    = 0;
		const bool    timed_wait = (micros != nullptr);
		Common::Timer timer;

		while (m_count <= 0) {
			if (timed_wait && elapsed >= *micros) {
				SyncGuest();
				return POSIX_ETIMEDOUT;
			}

			m_waiters++;
			SyncGuest();

			Common::SleepOrCancel(
			    [&] {
				    if (timed_wait) {
					    m_cond_var.wait_for(lock, std::chrono::microseconds(*micros - elapsed));
				    } else {
					    LibKernel::EndlessSleep(m_cond_var, lock);
				    }
			    },
			    WaitCanceled, this);

			lock.unlock();
			LibKernel::KernelPollPendingSignalsForCurrentThread();
			lock.lock();

			m_waiters--;
			elapsed = static_cast<uint32_t>(timer.GetTimeS() * 1000000.0);
		}

		m_count--;
		SyncGuest();

		return OK;
	}

	int TryWait() {
		std::lock_guard lock(m_mutex);

		if (m_count <= 0) {
			SyncGuest();
			return POSIX_EAGAIN;
		}

		m_count--;
		SyncGuest();

		return OK;
	}

	int Post() {
		std::lock_guard lock(m_mutex);

		if (m_count == POSIX_SEM_VALUE_MAX) {
			return POSIX_EOVERFLOW;
		}

		m_count++;
		SyncGuest();
		m_cond_var.notify_one();

		return OK;
	}

	int GetValue() {
		std::lock_guard lock(m_mutex);

		return m_count;
	}

private:
	static void WaitCanceled(void* arg) {
		auto* sem = static_cast<PosixSemPrivate*>(arg);
		sem->m_waiters--;
		sem->SyncGuest();
		if (sem->m_count > 0) {
			sem->m_cond_var.notify_one(); // a post that came together with the cancel is another waiter's
		}
		sem->m_mutex.unlock();
	}

	void SyncGuest(uint32_t flags = std::numeric_limits<uint32_t>::max()) {
		if (m_guest != nullptr) {
			m_guest->magic       = POSIX_SEM_MAGIC;
			m_guest->nameid      = 0;
			m_guest->has_waiters = (m_waiters > 0 ? 1u : 0u);
			m_guest->count       = static_cast<uint32_t>(m_count);
			if (flags != std::numeric_limits<uint32_t>::max()) {
				m_guest->flags = flags;
			}
		}
	}

	std::mutex              m_mutex;
	std::condition_variable m_cond_var;
	PosixSemGuest*          m_guest   = nullptr;
	int                     m_count   = 0;
	uint32_t                m_waiters = 0;
};

Common::Mutex                                        g_posix_sem_mutex;
std::unordered_map<PosixSemGuest*, PosixSemPrivate*> g_posix_sems;

static int PosixToKernel(int posix_errno) {
	return (posix_errno >= 0 && posix_errno <= 102 ? posix_errno - 2147352576
	                                               : LibKernel::KERNEL_ERROR_EINVAL);
}

static PosixSemPrivate* GetSem(void* sem) {
	if (sem == nullptr) {
		return nullptr;
	}

	Common::LockGuard lock(g_posix_sem_mutex);

	const auto it = g_posix_sems.find(static_cast<PosixSemGuest*>(sem));
	return (it != g_posix_sems.end() ? it->second : nullptr);
}

static int SetErrnoReturn(int posix_errno) {
	*GetErrorAddr() = posix_errno;
	return -1;
}

static int SemInitImpl(void* sem, int pshared, unsigned int value, const char* name) {
	if (sem == nullptr || value > POSIX_SEM_VALUE_MAX) {
		return POSIX_EINVAL;
	}

	auto* guest = static_cast<PosixSemGuest*>(sem);
	auto* obj   = new PosixSemPrivate(guest, value, static_cast<uint32_t>(pshared));

	{
		Common::LockGuard lock(g_posix_sem_mutex);

		if (auto it = g_posix_sems.find(guest); it != g_posix_sems.end()) {
			delete it->second;
			it->second = obj;
		} else {
			g_posix_sems.insert({guest, obj});
		}
	}

	static std::atomic<uint32_t> log_count {0};
	const auto                   count = log_count.fetch_add(1);
	if (count < 32) {
		LOGF("\t POSIX semaphore init: %s, value = %u, pshared = %d\n",
		     (name != nullptr ? name : "sem"), value, pshared);
	}

	return OK;
}

static int SemDestroyImpl(void* sem) {
	if (sem == nullptr) {
		return POSIX_EINVAL;
	}

	auto*            guest = static_cast<PosixSemGuest*>(sem);
	PosixSemPrivate* obj   = nullptr;

	{
		Common::LockGuard lock(g_posix_sem_mutex);

		const auto it = g_posix_sems.find(guest);
		if (it == g_posix_sems.end()) {
			return POSIX_EINVAL;
		}

		obj = it->second;
		g_posix_sems.erase(it);
	}

	delete obj;
	guest->magic       = 0;
	guest->has_waiters = 0;
	guest->count       = 0;
	guest->flags       = 0;

	return OK;
}

static int SemTimedwaitImpl(void* sem, uint32_t* micros) {
	auto* obj = GetSem(sem);
	if (obj == nullptr) {
		return POSIX_EINVAL;
	}

	return obj->Wait(micros);
}

static bool AbsTimespecToMicros(const LibKernel::KernelTimespec* abstime, uint32_t* micros) {
	if (abstime == nullptr || micros == nullptr || abstime->tv_sec < 0 || abstime->tv_nsec < 0 ||
	    abstime->tv_nsec >= 1000000000) {
		return false;
	}

	LibKernel::KernelTimespec now {};
	if (LibKernel::KernelClockGettime(0, &now) != OK) {
		return false;
	}

	const int64_t sec_delta  = abstime->tv_sec - now.tv_sec;
	const int64_t nsec_delta = abstime->tv_nsec - now.tv_nsec;
	const int64_t usec_delta = sec_delta * 1000000 + nsec_delta / 1000;

	if (usec_delta <= 0) {
		*micros = 0;
	} else if (usec_delta > std::numeric_limits<uint32_t>::max()) {
		*micros = std::numeric_limits<uint32_t>::max();
	} else {
		*micros = static_cast<uint32_t>(usec_delta);
	}

	return true;
}

} // namespace

int KYTY_SYSV_ABI sem_init(void* sem, int pshared, unsigned int value) {
	PRINT_NAME();

	const int result = SemInitImpl(sem, pshared, value, nullptr);
	return (result == OK ? 0 : SetErrnoReturn(result));
}

int KYTY_SYSV_ABI sem_destroy(void* sem) {
	PRINT_NAME();

	const int result = SemDestroyImpl(sem);
	return (result == OK ? 0 : SetErrnoReturn(result));
}

int KYTY_SYSV_ABI sem_wait(void* sem) {
	const int result = SemTimedwaitImpl(sem, nullptr);
	return (result == OK ? 0 : SetErrnoReturn(result));
}

int KYTY_SYSV_ABI sem_trywait(void* sem) {
	auto* obj = GetSem(sem);
	if (obj == nullptr) {
		return SetErrnoReturn(POSIX_EINVAL);
	}

	const int result = obj->TryWait();
	return (result == OK ? 0 : SetErrnoReturn(result));
}

int KYTY_SYSV_ABI sem_reltimedwait_np(void* sem, uint32_t usec) {
	const int result = SemTimedwaitImpl(sem, &usec);
	return (result == OK ? 0 : SetErrnoReturn(result));
}

int KYTY_SYSV_ABI sem_timedwait(void* sem, const LibKernel::KernelTimespec* abstime) {
	uint32_t micros = 0;
	if (!AbsTimespecToMicros(abstime, &micros)) {
		return SetErrnoReturn(POSIX_EINVAL);
	}

	const int result = SemTimedwaitImpl(sem, &micros);
	return (result == OK ? 0 : SetErrnoReturn(result));
}

int KYTY_SYSV_ABI sem_post(void* sem) {
	auto* obj = GetSem(sem);
	if (obj == nullptr) {
		return SetErrnoReturn(POSIX_EINVAL);
	}

	const int result = obj->Post();
	return (result == OK ? 0 : SetErrnoReturn(result));
}

int KYTY_SYSV_ABI sem_getvalue(void* sem, int* value) {
	auto* obj = GetSem(sem);
	if (obj == nullptr || value == nullptr) {
		return SetErrnoReturn(POSIX_EINVAL);
	}

	*value = obj->GetValue();

	return 0;
}

} // namespace Libs::Posix

namespace Libs::LibKernel::Semaphore {

int KYTY_SYSV_ABI PthreadSemInit(void* sem, int flag, unsigned int value, const char* name) {
	PRINT_NAME();

	if (flag != 0) {
		return KERNEL_ERROR_EINVAL;
	}

	const int result = Posix::SemInitImpl(sem, 0, value, name);
	return (result == OK ? OK : Posix::PosixToKernel(result));
}

int KYTY_SYSV_ABI PthreadSemDestroy(void* sem) {
	PRINT_NAME();

	const int result = Posix::SemDestroyImpl(sem);
	return (result == OK ? OK : Posix::PosixToKernel(result));
}

int KYTY_SYSV_ABI PthreadSemWait(void* sem) {
	const int result = Posix::SemTimedwaitImpl(sem, nullptr);
	return (result == OK ? OK : Posix::PosixToKernel(result));
}

int KYTY_SYSV_ABI PthreadSemTrywait(void* sem) {
	auto* obj = Posix::GetSem(sem);
	if (obj == nullptr) {
		return KERNEL_ERROR_EINVAL;
	}

	const int result = obj->TryWait();
	return (result == OK ? OK : Posix::PosixToKernel(result));
}

int KYTY_SYSV_ABI PthreadSemTimedwait(void* sem, KernelUseconds usec) {
	uint32_t  micros = usec;
	const int result = Posix::SemTimedwaitImpl(sem, &micros);
	return (result == OK ? OK : Posix::PosixToKernel(result));
}

int KYTY_SYSV_ABI PthreadSemPost(void* sem) {
	auto* obj = Posix::GetSem(sem);
	if (obj == nullptr) {
		return KERNEL_ERROR_EINVAL;
	}

	const int result = obj->Post();
	return (result == OK ? OK : Posix::PosixToKernel(result));
}

int KYTY_SYSV_ABI PthreadSemGetvalue(void* sem, int* value) {
	auto* obj = Posix::GetSem(sem);
	if (obj == nullptr || value == nullptr) {
		return KERNEL_ERROR_EINVAL;
	}

	*value = obj->GetValue();

	return OK;
}

} // namespace Libs::LibKernel::Semaphore
