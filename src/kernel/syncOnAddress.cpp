#include "kernel/syncOnAddress.h"

#include "common/hostException.h"
#include "common/threads.h"
#include "kernel/waitSlot.h"
#include "libs/errno.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

#ifdef KYTY_ADDRESS_INTERLEAVING
namespace Libs::LibKernel::SyncOnAddress::Interleaving {
#else
namespace Libs::LibKernel::SyncOnAddress {
#endif

namespace {

using Clock = std::chrono::steady_clock;

// The top four address bits carry the wait's width in the console's system call.
[[nodiscard]] bool IsWaitAddress(const volatile void* address) {
	return address != nullptr && (reinterpret_cast<uintptr_t>(address) >> 60u) == 0;
}

// One load, at any alignment, as the console does it: a title may wait on a misaligned value, which C++ has no atomic
// load for. (An x86 load is an acquire. Across a cache line it can tear, the console's as well.)
template <typename T>
[[nodiscard]] T ReadValue(const volatile T* address) {
	T value;
	asm volatile("mov %1, %0" : "=q"(value) : "m"(*address) : "memory");
	return value;
}

struct WaitDeadline {
	bool              finite = false;
	Clock::time_point end {};
};

[[nodiscard]] WaitDeadline MakeDeadline(std::chrono::nanoseconds timeout) {
	const auto now       = Clock::now();
	const auto remaining = Clock::time_point::max() - now;
	return {true, timeout >= remaining ? Clock::time_point::max() : now + timeout};
}

void PollSignals(signal_poll_func_t signal_poll) {
	if (signal_poll != nullptr) {
		signal_poll();
	}
}

// The threads that wait, in the order they came, each under the very address it waits on: a wake releases waits on its own
// address only, whatever their width, and never one on a neighbouring byte. (A futex on the title's memory cannot do that:
// it is an aligned 32-bit word, so bytes share one and a 64-bit value does not fit.)
//
// No wake is lost: a wait queues itself first and looks at the value then, all of it. A store that comes with its wake is
// either seen by that look, or its wake finds the wait in the queue.
struct Waiter {
	explicit Waiter(const volatile void* address): address(reinterpret_cast<uintptr_t>(address)) {}

	const uintptr_t address;
	WaitSlot        slot;
	// Under the queue's lock:
	Waiter*  previous = nullptr;
	Waiter*  next     = nullptr;
	bool     queued   = false;
	uint64_t number   = 0; // of all that ever waited in this queue
	uint64_t last     = 0; // last eligible registration at the original wake
	// The thread's own, for LeaveWaits: a wait it was in when a guest signal's handler began this one.
	Waiter* outer = nullptr;
};

// The calling thread's innermost wait. Changed with the guest signal held off, or while the node is still there.
constinit thread_local Waiter* t_waiting = nullptr;

// The waits in all queues together, counted like those of each (Queue::waits) and at the same moments. Nearly every label the
// GPU writes is woken for while nobody waits anywhere, and labels lie all over: the count of a label's own queue is then
// seldom in the cache, this one stays there from label to label.
struct alignas(64) AllWaits {
	std::atomic<uint32_t> count {0};
};
AllWaits g_all_waits;

// Bound: a fixed number of queues, shared by the addresses that hash to them; a waiter lives on its thread's stack.
struct alignas(64) Queue {
	// The waits in the queue, each from before it looks at the value the last time: a wake that finds 0 has nothing to do.
	std::atomic<uint32_t> waits {0};
	std::mutex            mutex;
	uint64_t              number = 0;
	Waiter*               first  = nullptr;
	Waiter*               last   = nullptr;

	void Append(Waiter* waiter) {
		waiter->previous                       = last;
		(last != nullptr ? last->next : first) = waiter;
		last                                   = waiter;
		waiter->number                            = ++number;
		waiter->queued                            = true;
		waits.fetch_add(1, std::memory_order_seq_cst);
		g_all_waits.count.fetch_add(1, std::memory_order_seq_cst);
	}
	void Remove(Waiter* waiter) {
		(waiter->previous != nullptr ? waiter->previous->next : first) = waiter->next;
		(waiter->next != nullptr ? waiter->next->previous : last)      = waiter->previous;
		waiter->queued                                                 = false;
		waits.fetch_sub(1, std::memory_order_release);
		g_all_waits.count.fetch_sub(1, std::memory_order_release);
	}
};

Queue g_queues[1024];

// By 8-byte granule: the bytes of one share a queue.
Queue& QueueOf(uintptr_t address) {
	return g_queues[(static_cast<uint32_t>(address >> 3u) * 0x9e3779b1u) >> 22u];
}

// A queue's lock. The console's queues are in its kernel, where no signal handler of the title runs: here one is held off
// while the lock is held, as it could wait for a thread that needs this very queue. Guest memory is not touched under it
// either: a page fault may have to wait for the GPU's thread, which wakes through here.
class QueueLock {
public:
	explicit QueueLock(Queue& queue): m_lock(queue.mutex) {}
	QueueLock(const QueueLock&)            = delete;
	QueueLock& operator=(const QueueLock&) = delete;

private:
	Common::HostException::GuestSignalDispatchBlock m_block; // first: blocked before the lock, unblocked after it
	std::lock_guard<std::mutex> m_lock;
};

// Releases up to `count` waits whose address is in [first, end), which is within one granule, and whose number is not above
// `last`.
int Release(uintptr_t first, uintptr_t end, int32_t count, uint64_t last = UINT64_MAX) {
	std::atomic_thread_fence(std::memory_order_seq_cst);
	if (g_all_waits.count.load(std::memory_order_relaxed) == 0) {
		return 0;
	}
	Queue& queue = QueueOf(first);
	if (queue.waits.load(std::memory_order_relaxed) == 0) {
		return 0;
	}
	int             woken = 0;
	WaitWakes       wakes;
	const QueueLock lock(queue);
	for (Waiter* waiter = queue.first; waiter != nullptr && woken < count;) {
		Waiter* const next = waiter->next;
		if (waiter->address >= first && waiter->address < end && waiter->number <= last) {
			waiter->last = std::min(last, queue.number);
			queue.Remove(waiter);
			woken++;
			wakes.Release(&waiter->slot); // (its thread may be gone after this)
		}
		waiter = next;
	}
	return woken;
}

// True when released, false at the deadline.
bool SleepUntil(WaitSlot* slot, const WaitDeadline& deadline, signal_poll_func_t signal_poll) {
	for (;;) {
		bool released = false;
		if (deadline.finite) {
			const auto now = Clock::now();
			if (now >= deadline.end) {
				return slot->Released();
			}
			const auto left = std::chrono::ceil<std::chrono::microseconds>(deadline.end - now).count();
			released        = slot->Sleep(static_cast<uint32_t>(std::min<int64_t>(left, Common::GuestWaitSliceMicros())));
		} else {
			released = EndlessSleep(slot);
		}
		if (released) {
			return true;
		}
		PollSignals(signal_poll);
	}
}

template <typename T>
int WaitQueued(volatile T* address, T expected, const WaitDeadline& deadline, signal_poll_func_t signal_poll) {
	if (ReadValue(address) != expected) {
		return KERNEL_ERROR_EAGAIN;
	}

	Waiter waiter(address);
	Queue& queue = QueueOf(waiter.address);
	{
		const QueueLock lock(queue);
		waiter.outer = t_waiting;
		t_waiting    = &waiter;
		queue.Append(&waiter);
	}

#ifdef KYTY_ADDRESS_INTERLEAVING
	Registered(waiter.slot);
#endif
	const bool differs = ReadValue(address) != expected;
	if (!differs && SleepUntil(&waiter.slot, deadline, signal_poll)) {
		t_waiting = waiter.outer;
		std::atomic_signal_fence(std::memory_order_seq_cst); // before the node goes
		return OK;
	}
	{
		const QueueLock lock(queue);
		t_waiting = waiter.outer;
		if (waiter.queued) {
			queue.Remove(&waiter);
			return differs ? KERNEL_ERROR_EAGAIN : KERNEL_ERROR_ETIMEDOUT;
		}
	}
	if (differs) {
		// It never slept: the wake it got meanwhile was for the next of those that waited here then.
		(void)Release(waiter.address, waiter.address + 1, 1, waiter.last);
		return KERNEL_ERROR_EAGAIN;
	}
	return OK;
}

template <typename T>
int WaitImpl(volatile T* address, T expected, const WaitDeadline& deadline, signal_poll_func_t signal_poll) {
	if (!IsWaitAddress(address)) {
		return KERNEL_ERROR_EFAULT;
	}
	const int result = WaitQueued(address, expected, deadline, signal_poll);
	PollSignals(signal_poll);
	return result;
}

// The timeout goes in and out: what is left of it after a wake, 0 after a timeout, as it was when the value differs. A
// timeout of 0 has already passed: the wait times out without looking at the value or its address.
template <typename T>
int WaitMicros(volatile T* address, T expected, uint32_t* timeout_micros, signal_poll_func_t signal_poll) {
	if (timeout_micros == nullptr) {
		return WaitImpl(address, expected, WaitDeadline {}, signal_poll);
	}
	if (*timeout_micros == 0) {
		return KERNEL_ERROR_ETIMEDOUT;
	}
	const auto start  = Clock::now();
	const int  result = WaitImpl(address, expected, MakeDeadline(std::chrono::microseconds(*timeout_micros)), signal_poll);
	if (result == KERNEL_ERROR_ETIMEDOUT) {
		*timeout_micros = 0;
	} else if (result == OK) {
		const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
		*timeout_micros    = elapsed >= *timeout_micros ? 0u : *timeout_micros - static_cast<uint32_t>(elapsed);
	}
	return result;
}

} // namespace

int Wait8(volatile uint8_t* address, uint8_t expected, uint32_t* timeout_micros, signal_poll_func_t signal_poll) {
	return WaitMicros(address, expected, timeout_micros, signal_poll);
}

int Wait16(volatile uint16_t* address, uint16_t expected, uint32_t* timeout_micros, signal_poll_func_t signal_poll) {
	return WaitMicros(address, expected, timeout_micros, signal_poll);
}

int Wait32(volatile uint32_t* address, uint32_t expected, uint32_t* timeout_micros, signal_poll_func_t signal_poll) {
	return WaitMicros(address, expected, timeout_micros, signal_poll);
}

int Wait64(volatile uint64_t* address, uint64_t expected, uint32_t* timeout_micros, signal_poll_func_t signal_poll) {
	return WaitMicros(address, expected, timeout_micros, signal_poll);
}

int Wait64(volatile uint64_t* address, uint64_t expected, std::chrono::nanoseconds timeout,
           signal_poll_func_t signal_poll) {
	return WaitImpl(address, expected, MakeDeadline(timeout), signal_poll);
}

int Wake(volatile void* address, int32_t count) {
	const auto first = reinterpret_cast<uintptr_t>(address);
	// 0 and below wake one, as 1 does.
	return first == 0 ? 0 : Release(first, first + 1, std::max(count, 1));
}

void WakeStoredWord(volatile void* address) {
	const auto word = reinterpret_cast<uintptr_t>(address) & ~uintptr_t {3};
	(void)Release(word, word + 4, INT32_MAX);
}

bool HasWaiters(volatile void* address) {
	return QueueOf(reinterpret_cast<uintptr_t>(address)).waits.load(std::memory_order_seq_cst) != 0;
}

void LeaveWaits() {
	while (t_waiting != nullptr) {
		Waiter* const   waiter = t_waiting;
		Queue&          queue  = QueueOf(waiter->address);
		const QueueLock lock(queue);
		if (waiter->queued) {
			queue.Remove(waiter);
		}
		t_waiting = waiter->outer;
	}
}

} // namespace Libs::LibKernel::SyncOnAddress
