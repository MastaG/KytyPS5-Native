// A guest thread canceled while it waits. For each kind of wait:
// - is it a cancellation point, where FreeBSD 11's libthr has one (pthread_testcancel(3); on a console not measured)? A wait that
//   is none goes on, and the cancel takes effect at the thread's next cancellation point;
// - is the object as useful to the other threads afterwards as if the thread had never waited?
// - does a wake that comes together with the cancel reach another waiter, if the canceled thread does not take it?
// Each case is a child process, which is ended when it stands still for the seconds it has: a race counts its rounds, so that a busy machine may take
// longer over all of them. If the child's main thread hangs in a lock, the test tells which thread holds it.
//   cancel_wait_tests [part of a case's name]
//   cancel_wait_tests k/n    the k-th of n parts, every n-th case: a build host runs the parts side by side
// With KYTY_TEST_HOST_CANCEL_TYPE=1 the cases named asynchronous give the host's thread that type: they must fail then.
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "kernel/barrier.h"
#include "kernel/eventFlag.h"
#include "kernel/eventQueue.h"
#include "kernel/pthread.h"
#include "kernel/semaphore.h"
#include "kernel/syncOnAddress.h"
#include "libs/errno.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Libs {
void InitLibKernel_1(Loader::SymbolDatabase* symbols);
}
namespace Libs::LibKernel {
void KernelPollPendingSignalsForCurrentThread();
}

namespace {

using namespace Libs::LibKernel;

constexpr KernelUseconds LONG = 30000000; // a timeout that must not be what ends a wait

void Check(bool value, const std::string& text) {
	if (!value) {
		std::printf("    failed: %s\n", text.c_str());
		std::fflush(stdout);
		std::_Exit(1);
	}
}

std::atomic<int>* g_rounds = nullptr; // done by this case so far; the parent looks at it

template <typename Predicate>
bool Within(int milliseconds, Predicate ready) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
	while (!ready()) {
		if (std::chrono::steady_clock::now() >= deadline) {
			return false;
		}
		std::this_thread::yield();
	}
	return true;
}

template <typename Function>
Function Export(const char* nid) {
	static Loader::SymbolDatabase* symbols = [] {
		auto* s = new Loader::SymbolDatabase;
		Libs::InitLibKernel_1(s);
		return s;
	}();
	const auto* symbol = symbols->FindByNid(nid, Loader::SymbolType::Func);
	Check(symbol != nullptr, "the export is there");
	return reinterpret_cast<Function>(symbol->vaddr);
}

// The system call a thread of this process is in: its number and arguments; false when it is in none.
bool InSystemCall(uint64_t tid, unsigned long long* number, unsigned long long (&arg)[4]) {
	std::ifstream file("/proc/self/task/" + std::to_string(tid) + "/syscall");
	std::string   line;
	std::getline(file, line);
	return std::sscanf(line.c_str(), "%llu 0x%llx 0x%llx 0x%llx 0x%llx", number, &arg[0], &arg[1], &arg[2], &arg[3]) == 5;
}

using SemInit = int(KYTY_SYSV_ABI*)(void*, int, unsigned int);
using SemCall = int(KYTY_SYSV_ABI*)(void*);
using SemWait = int(KYTY_SYSV_ABI*)(void*, uint32_t);

void* KYTY_SYSV_ABI Sleeper(void* arg);

struct Objects {
	PthreadRwlock              rwlock = nullptr;
	alignas(16) uint8_t        posix_sem[16] {};
	PthreadMutex               mutex = nullptr, held = nullptr;
	PthreadCond                cond    = nullptr;
	int                        tickets = 0; // under `mutex`
	EventQueue::KernelEqueue   queue   = 0;
	Pthread                    joinee  = nullptr;
	std::atomic<bool>          joinee_may_end {false}, once_may_end {false}, once_entered {false};
	alignas(16) uint8_t        once[16] {};
	Semaphore::KernelSema      sema {};
	EventFlag::KernelEventFlag flag {};
	uint32_t                   word    = 0;
	PthreadBarrier             barrier = nullptr;
} o;

void KYTY_SYSV_ABI OnceRoutine() {
	o.once_entered = true;
	while (!o.once_may_end) {
		PthreadTestcancel();
		std::this_thread::yield();
	}
}

KernelTimespec InThirtySeconds() {
	KernelTimespec at {};
	Check(KernelClockGettime(0, &at) == OK, "read the clock");
	at.tv_sec += 30;
	return at;
}

enum class Timeout { None, Relative, Absolute };

int WaitTicket(Timeout timeout) {
	int result = PthreadMutexLock(&o.mutex);
	while (result == OK && o.tickets == 0) {
		if (timeout == Timeout::Absolute) {
			const KernelTimespec at = InThirtySeconds();
			result                  = PthreadCondTimedwaitAbs(&o.cond, &o.mutex, &at);
		} else {
			result = timeout == Timeout::Relative ? PthreadCondTimedwait(&o.cond, &o.mutex, LONG) : PthreadCondWait(&o.cond, &o.mutex);
		}
	}
	if (result == OK) {
		o.tickets--;
		result = PthreadMutexUnlock(&o.mutex);
	}
	return result;
}
void GiveTicket() {
	Check(PthreadMutexLock(&o.mutex) == OK, "lock the mutex");
	o.tickets++;
	Check(PthreadMutexUnlock(&o.mutex) == OK, "unlock the mutex");
	Check(PthreadCondSignal(&o.cond) == OK, "signal");
}
int WaitEvent(const KernelUseconds* timeout) {
	EventQueue::KernelEvent event {};
	int                     out = 0;
	return EventQueue::KernelWaitEqueue(o.queue, &event, 1, &out, timeout);
}
int Read(int result) { return result == OK ? PthreadRwlockUnlock(&o.rwlock) : result; }

struct Kind {
	const char* name;
	bool        cancellation_point;
	int (*wait)();
	void (*release)();     // lets one waiter go
	void (*use)();         // after the wait is over: the object serves others
	bool one_at_a_time;    // a release is for one waiter, whoever it is: the race with a cancel applies
};

// After a cancel of a waiting thread while main holds the write lock.
void UseRwlock() {
	Check(PthreadRwlockUnlock(&o.rwlock) == OK, "unlock");
	Check(PthreadRwlockTryrdlock(&o.rwlock) == OK, "a reader gets in: no writer is counted as waiting");
	Check(PthreadRwlockUnlock(&o.rwlock) == OK && PthreadRwlockWrlock(&o.rwlock) == OK, "a writer after it");
}
void UsePosixSem() {
	Check(Export<SemCall>("IKP8typ0QUk")(o.posix_sem) == 0, "sem_post");
	Check(*reinterpret_cast<volatile uint32_t*>(o.posix_sem + 4) == 0, "nobody is counted as waiting");
	Check(Export<SemCall>("YCV5dGGBcCo")(o.posix_sem) == 0, "sem_wait takes it");
}

const Kind kKinds[] = {
    {"rwlock_read", false, [] { return Read(PthreadRwlockRdlock(&o.rwlock)); }, [] { Check(PthreadRwlockUnlock(&o.rwlock) == OK, "unlock"); }, UseRwlock, false},
    {"rwlock_write", false, [] { return Read(PthreadRwlockWrlock(&o.rwlock)); }, [] { Check(PthreadRwlockUnlock(&o.rwlock) == OK, "unlock"); }, UseRwlock, false},
    {"rwlock_timed_read", false, [] { return Read(PthreadRwlockTimedrdlock(&o.rwlock, LONG)); }, [] { Check(PthreadRwlockUnlock(&o.rwlock) == OK, "unlock"); }, UseRwlock, false},
    {"rwlock_timed_write", false, [] { return Read(PthreadRwlockTimedwrlock(&o.rwlock, LONG)); }, [] { Check(PthreadRwlockUnlock(&o.rwlock) == OK, "unlock"); }, UseRwlock, false},
    {"sem_wait", true, [] { return Export<SemCall>("YCV5dGGBcCo")(o.posix_sem); }, [] { Check(Export<SemCall>("IKP8typ0QUk")(o.posix_sem) == 0, "sem_post"); }, UsePosixSem, true},
    {"sem_reltimedwait_np", true, [] { return Export<SemWait>("4SbrhCozqQU")(o.posix_sem, LONG); }, [] { Check(Export<SemCall>("IKP8typ0QUk")(o.posix_sem) == 0, "sem_post"); }, UsePosixSem, true},
    {"sem_timedwait", true,
     [] {
	     const KernelTimespec at = InThirtySeconds();
	     return Export<int(KYTY_SYSV_ABI*)(void*, const KernelTimespec*)>("w5IHyvahg-o")(o.posix_sem, &at);
     },
     [] { Check(Export<SemCall>("IKP8typ0QUk")(o.posix_sem) == 0, "sem_post"); }, UsePosixSem, true},
    {"condition", true, [] { return WaitTicket(Timeout::None); }, GiveTicket, nullptr, true},
    {"condition_timed", true, [] { return WaitTicket(Timeout::Relative); }, GiveTicket, nullptr, true},
    {"condition_timed_absolute", true, [] { return WaitTicket(Timeout::Absolute); }, GiveTicket, nullptr, true},
    {"event_queue", true, [] { return WaitEvent(nullptr); }, [] { Check(EventQueue::KernelTriggerUserEvent(o.queue, 1, nullptr) == OK, "trigger"); },
     [] {
	     const KernelUseconds none = 0;
	     Check(EventQueue::KernelTriggerUserEvent(o.queue, 1, nullptr) == OK, "trigger");
	     Check(WaitEvent(&none) == OK, "the event is there");
     },
     true},
    {"event_queue_timed", true, [] { return WaitEvent(&LONG); }, [] { Check(EventQueue::KernelTriggerUserEvent(o.queue, 1, nullptr) == OK, "trigger"); },
     [] {
	     const KernelUseconds none = 0;
	     Check(EventQueue::KernelTriggerUserEvent(o.queue, 1, nullptr) == OK, "trigger");
	     Check(WaitEvent(&none) == OK, "the event is there");
     },
     true},
    {"join", true, [] { return PthreadJoin(o.joinee, nullptr); }, [] { o.joinee_may_end = true; },
     [] {
	     o.joinee_may_end = true;
	     Check(PthreadJoin(o.joinee, nullptr) == OK, "another thread can join it");
     },
     false},
    {"once", false, [] { return Export<int(KYTY_SYSV_ABI*)(void*, void (KYTY_SYSV_ABI*)())>("Z4QosVuAsA0")(o.once, OnceRoutine); }, [] { o.once_may_end = true; }, nullptr, false},
    {"mutex", false,
     [] {
	     const int result = PthreadMutexLock(&o.held);
	     return result == OK ? PthreadMutexUnlock(&o.held) : result;
     },
     [] { Check(PthreadMutexUnlock(&o.held) == OK, "unlock"); }, nullptr, false},
    {"semaphore", false, [] { return Semaphore::KernelWaitSema(o.sema, 1, nullptr); }, [] { Check(Semaphore::KernelSignalSema(o.sema, 1) == OK, "signal"); }, nullptr, false},
    {"event_flag", false, [] { return EventFlag::KernelWaitEventFlag(o.flag, 1, 2, nullptr, nullptr); }, [] { Check(EventFlag::KernelSetEventFlag(o.flag, 1) == OK, "set"); }, nullptr, false},
    {"address", false, [] { return SyncOnAddress::Wait32(&o.word, 0, nullptr, KernelPollPendingSignalsForCurrentThread); }, [] { Check(SyncOnAddress::Wake(&o.word, 1) == 1, "wake"); }, nullptr, false},
    {"barrier", false, [] { return PthreadBarrierWait(&o.barrier); }, [] { Check(PthreadBarrierWait(&o.barrier) == -1, "the last one"); }, nullptr, false},
    {"sleep", true, [] { return KernelUsleep(LONG); }, nullptr, nullptr, false},
};

const Kind*  g_kind   = nullptr;
std::atomic<uint64_t> g_canceled_tid {0};

struct GuestThread {
	Pthread              thread = nullptr;
	std::vector<uint8_t> stack  = std::vector<uint8_t>(256 * 1024);
	std::atomic<bool>    started {false}, over {false};
	std::atomic<int>     result {-1};

	void Start(pthread_entry_func_t entry) {
		PthreadAttr attr = nullptr;
		Check(PthreadAttrInit(&attr) == OK && PthreadAttrSetstack(&attr, stack.data(), stack.size()) == OK &&
		          PthreadCreate(&thread, &attr, entry, this, "CancelWait") == OK && PthreadAttrDestroy(&attr) == OK,
		      "create a thread");
		while (!started) {
			std::this_thread::yield();
		}
	}
	// In a futex call or a sleep, seen five times: in its wait.
	void UntilAsleep() const {
		int seen = 0;
		Check(Within(2000, [&] {
			      unsigned long long number = 0, arg[4] {};
			      const bool         asleep = InSystemCall(PthreadGetHostThreadId(thread), &number, arg) &&
			                          (number == SYS_futex || number == SYS_clock_nanosleep || number == SYS_nanosleep);
			      seen = asleep ? seen + 1 : 0;
			      std::this_thread::sleep_for(std::chrono::microseconds(200));
			      return seen >= 5;
		      }),
		      "the thread sleeps in its wait");
	}
	// True when the thread ended by a cancel.
	bool Join() {
		void* value = nullptr;
		Check(PthreadJoin(thread, &value) == OK, "join");
		return value == reinterpret_cast<void*>(-1);
	}
};

void* KYTY_SYSV_ABI Sleeper(void* /*arg*/) {
	while (!o.joinee_may_end) {
		std::this_thread::sleep_for(std::chrono::microseconds(100));
	}
	return nullptr;
}

// What a title's own cleanup does after a canceled wait on a condition: unlock the mutex, which the thread holds again. (Here
// in a thread-specific value's destructor.)
PthreadKey       g_unlock_key = 0;
std::atomic<int> g_unlocked {0};

void KYTY_SYSV_ABI UnlockAtExit(void* mutex) {
	g_unlocked += PthreadMutexUnlock(static_cast<PthreadMutex*>(mutex)) == OK ? 1 : 0;
}

void* KYTY_SYSV_ABI Waiting(void* arg) {
	auto& me = *static_cast<GuestThread*>(arg);
	Check(PthreadSetspecific(g_unlock_key, &o.mutex) == OK, "set the thread's value");
	me.started = true;
	me.result  = g_kind->wait();
	me.over    = true;
	PthreadTestcancel();
	return nullptr;
}

GuestThread* g_joinee = nullptr;

void SetUp() {
	Common::Singleton<Loader::RuntimeLinker>::Instance();
	Check(PthreadKeyCreate(&g_unlock_key, UnlockAtExit) == OK, "thread-specific key");
	Check(PthreadRwlockInit(&o.rwlock, nullptr, "r") == OK && PthreadRwlockWrlock(&o.rwlock) == OK, "rwlock");
	Check(Export<SemInit>("pDuPEf3m4fI")(o.posix_sem, 0, 0) == 0, "POSIX semaphore");
	Check(PthreadMutexInit(&o.mutex, nullptr, "m") == OK && PthreadCondInit(&o.cond, nullptr, "c") == OK, "condition");
	Check(PthreadMutexInit(&o.held, nullptr, "h") == OK && PthreadMutexLock(&o.held) == OK, "mutex");
	Check(EventQueue::KernelCreateEqueue(&o.queue, "q") == OK && EventQueue::KernelAddUserEventEdge(o.queue, 1) == OK, "event queue");
	Check(Semaphore::KernelCreateSema(&o.sema, "s", 1, 0, 4, nullptr) == OK, "semaphore");
	Check(EventFlag::KernelCreateEventFlag(&o.flag, "f", 0x21, 0, nullptr) == OK, "flag");
	Check(PthreadBarrierInit(&o.barrier, nullptr, 2, "b") == OK, "barrier");
	const std::string kind = g_kind->name;
	if (kind == "join") {
		g_joinee = new GuestThread;
		PthreadAttr attr = nullptr;
		Check(PthreadAttrInit(&attr) == OK && PthreadAttrSetstack(&attr, g_joinee->stack.data(), g_joinee->stack.size()) == OK &&
		          PthreadCreate(&o.joinee, &attr, Sleeper, nullptr, "Joinee") == OK,
		      "create the thread to join");
	} else if (kind == "once") {
		static GuestThread first;
		first.Start(Waiting);
		Check(Within(2000, [] { return o.once_entered.load(); }), "the first thread is in the routine");
	}
}

// Tells, two seconds into a hang of the main thread, what it waits for.
void WatchMainThread() {
	std::thread([main = static_cast<uint64_t>(getpid())] {
		std::this_thread::sleep_for(std::chrono::seconds(2));
		unsigned long long number = 0, arg[4] {};
		if (InSystemCall(main, &number, arg) && number == SYS_futex) {
			// glibc's mutex: the lock word, a count, the thread that holds it.
			const auto* word = reinterpret_cast<const volatile int32_t*>(arg[0]);
			if (word[2] != 0 && static_cast<uint64_t>(word[2]) == g_canceled_tid.load()) {
				std::printf("    main hangs in a lock that thread %d holds: the canceled one\n", word[2]);
			} else {
				std::printf("    main hangs in a futex call, not in a lock of the canceled thread\n");
			}
		} else {
			std::printf("    main hangs, not in a futex call\n");
		}
		std::fflush(stdout);
	}).detach();
}

void CancelInWait() {
	SetUp();
	GuestThread guest;
	guest.Start(Waiting);
	guest.UntilAsleep();
	g_canceled_tid = PthreadGetHostThreadId(guest.thread);
	WatchMainThread();
	Check(PthreadCancel(guest.thread) == OK, "cancel");
	if (g_kind->cancellation_point) {
		Check(guest.Join() && !guest.over, "the wait is a cancellation point");
	} else {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		if (!guest.over && Within(0, [&] {
			    unsigned long long number = 0, arg[4] {};
			    return !InSystemCall(g_canceled_tid, &number, arg);
		    })) {
			std::printf("    (the thread left the wait by the cancel)\n");
		}
		g_kind->release();
		Check(Within(1500, [&] { return guest.over.load(); }), "the wait is no cancellation point: it ends when it is released");
		Check(guest.result == OK, "with OK");
		Check(guest.Join(), "and the cancel takes effect at the next cancellation point");
		if (std::string(g_kind->name).starts_with("rwlock")) {
			Check(PthreadRwlockWrlock(&o.rwlock) == OK, "main takes the lock again");
		}
	}
	if (g_kind->use != nullptr) {
		g_kind->use();
	} else if (std::string(g_kind->name).starts_with("condition")) {
		Check(g_unlocked == 1, "the canceled thread came back with the title's mutex held, and its own cleanup unlocked it");
		Check(PthreadMutexTrylock(&o.mutex) == OK && PthreadMutexUnlock(&o.mutex) == OK, "the mutex serves others");
		Check(PthreadCondSignal(&o.cond) == OK && PthreadCondBroadcast(&o.cond) == OK && PthreadCondDestroy(&o.cond) == OK, "the condition serves others");
	}
}

// Two waiters; one is canceled and one release comes, at about the same time. Whoever the release goes to, it is not lost. In half of the rounds the
// release is a little later than the cancel, in the others the cancel. 150 rounds, and more until both have come first: on a busy machine one of them may seldom do.
void CancelAgainstRelease() {
	SetUp();
	int canceled = 0, rounds = 0;
	for (; rounds < 150 || ((canceled == 0 || canceled == rounds) && rounds < 6000); rounds++) {
		const int   round = rounds;
		GuestThread first, second;
		first.Start(Waiting);
		first.UntilAsleep();
		second.Start(Waiting);
		second.UntilAsleep();
		g_canceled_tid = PthreadGetHostThreadId(first.thread);
		std::atomic<bool> up {false}, go {false};
		const auto        later = [delay = (round * 37) % 150 * 1000](bool who) {
			for (volatile int i = 0; who && i < delay; i = i + 1) {
			}
		};
		const bool        cancel_later = round / 2 % 2 != 0;
		std::thread       canceler([&] {
			up = true;
			while (!go) {
			}
			later(cancel_later);
			const int result = PthreadCancel(first.thread);
			Check(result == OK || result == KERNEL_ERROR_ESRCH, "cancel"); // (the thread may be through already)
		});
		while (!up) { // (a thread takes longer to start than the longest delay: the release would come first in nearly every round, on a busy machine in all)
			std::this_thread::yield();
		}
		go = true;
		later(!cancel_later);
		g_kind->release();
		canceler.join();
		Check(Within(5000, [&] { return first.over || second.over; }) , "the release reaches one of the two");
		if (!second.over) {
			g_kind->release();
			Check(Within(1500, [&] { return second.over.load(); }), "a second release reaches the other");
		} else {
			canceled++;
		}
		Check(second.result == OK, "with OK");
		(void)first.Join();
		(void)second.Join();
		++*g_rounds;
	}
	std::printf("    (past the canceled thread in %d of %d rounds)\n", canceled, rounds);
	Check(canceled != 0 && canceled != rounds, "both happened: the release went to the first thread, and past it");
}

// The thread that runs pthread_once's routine is canceled in it: the routine counts as not run and another thread runs it.
void CancelInOnceRoutine() {
	SetUp();
	WatchMainThread();
	o.once_entered = false;
	auto* const once = Export<int(KYTY_SYSV_ABI*)(void*, void (KYTY_SYSV_ABI*)())>("Z4QosVuAsA0");
	alignas(16) static uint8_t control[16] {};
	static GuestThread first, second;
	static const Kind  kind {"", false, [] { return Export<int(KYTY_SYSV_ABI*)(void*, void (KYTY_SYSV_ABI*)())>("Z4QosVuAsA0")(control, OnceRoutine); }, nullptr, nullptr, false};
	g_kind = &kind;
	first.Start(Waiting);
	Check(Within(1500, [] { return o.once_entered.load(); }), "the first thread is in the routine");
	second.Start(Waiting);
	second.UntilAsleep();
	o.once_entered = false;
	Check(PthreadCancel(first.thread) == OK, "cancel");
	Check(first.Join() && !first.over, "the routine is left by the cancel");
	Check(Within(1500, [] { return o.once_entered.load(); }), "the waiting thread runs the routine");
	o.once_may_end = true;
	Check(!second.Join() && second.result == 0, "to its end");
	static int again = 0;
	Check(once(control, [] { again++; }) == 0 && again == 0, "it is done");
}

// A cancel that is there already when the thread comes to sem_wait takes effect in it, also when there is a count to take
// (FreeBSD 11, sem_new.c). The count stays.
void CancelPendingAtSemWait() {
	SetUp();
	Check(Export<SemCall>("IKP8typ0QUk")(o.posix_sem) == 0, "sem_post");
	static std::atomic<bool> canceled {false};
	static const Kind        kind {"", true,
	                               [] {
		                        Check(PthreadSetcancelstate(1, nullptr) == OK, "hold cancels off");
		                        while (!canceled) {
			                        std::this_thread::yield();
		                        }
		                        Check(PthreadSetcancelstate(0, nullptr) == OK, "let them in");
		                        return Export<SemCall>("YCV5dGGBcCo")(o.posix_sem);
	                        },
	                        nullptr, nullptr, false};
	g_kind = &kind;
	GuestThread guest;
	guest.Start(Waiting);
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	Check(PthreadCancel(guest.thread) == OK, "cancel");
	canceled = true;
	Check(guest.Join() && !guest.over, "canceled in sem_wait");
	int value = -1;
	Check(Export<int(KYTY_SYSV_ABI*)(void*, int*)>("Bq+LRV-N6Hk")(o.posix_sem, &value) == 0 && value == 1, "the count is still there");
}

// The thread asks for the asynchronous cancel type, which may not reach the host's thread: that one would be canceled anywhere,
// also while it holds the object's own lock.
void AskForAsynchronousCancel() {
	if (std::getenv("KYTY_TEST_HOST_CANCEL_TYPE") != nullptr) {
		(void)pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, nullptr);
		return;
	}
	int old = -1;
	Check(PthreadSetcanceltype(2, &old) == OK && (old == 0 || old == 2), "ask for the asynchronous type");
	Check(PthreadSetcanceltype(2, &old) == OK && old == 2, "it is told back");
}

const Kind* g_asked_kind = nullptr;

void CancelAsynchronousInWait() {
	static Kind kind = *g_kind;
	g_asked_kind     = g_kind;
	kind.wait        = [] {
                AskForAsynchronousCancel();
                return g_asked_kind->wait();
	};
	g_kind = &kind;
	CancelInWait();
}

// Takes the lock and gives it back until it is canceled, which may only happen where it does not hold it.
void* KYTY_SYSV_ABI LockAndUnlock(void* arg) {
	AskForAsynchronousCancel();
	static_cast<GuestThread*>(arg)->started = true;
	for (;;) {
		Check(g_kind->wait() == OK, "lock and unlock");
		PthreadTestcancel();
	}
}

// Canceled at every moment from the end of a wait on.
void CancelAsynchronousAfterWait() {
	SetUp();
	for (int round = 0; round < 300; round++) {
		GuestThread guest;
		guest.Start(LockAndUnlock);
		guest.UntilAsleep();
		g_canceled_tid = PthreadGetHostThreadId(guest.thread);
		Check(PthreadRwlockUnlock(&o.rwlock) == OK, "unlock");
		for (volatile int i = 0; i < round * 100; i = i + 1) {
		}
		Check(PthreadCancel(guest.thread) == OK, "cancel");
		Check(guest.Join(), "the thread was canceled");
		Check(PthreadRwlockTrywrlock(&o.rwlock) == OK, "nobody holds the lock");
		++*g_rounds;
	}
}

struct Mode {
	const char* name;
	const char* env[3]; // "NAME=value"
};
const Mode kModes[] = {
    {"", {}},
    {"_with_timer", {"KYTY_WAIT_NO_TIMER=0"}},
    {"_fastpath", {"KYTY_SYNC_FASTPATH=1"}},
    {"_old_rules", {"KYTY_KERNEL_CONSOLE_RULES=0"}},
    {"_fastpath_old_rules", {"KYTY_SYNC_FASTPATH=1", "KYTY_KERNEL_CONSOLE_RULES=0"}},
};

struct Test {
	const char* name;
	void (*run)();
	int  seconds;
	bool race;
};
const Test kTests[] = {{"cancel_", CancelInWait, 5, false}, {"race_", CancelAgainstRelease, 20, true}, {"cancel_in_routine_of_", CancelInOnceRoutine, 5, false},
                       {"cancel_pending_at_", CancelPendingAtSemWait, 5, false},
                       {"cancel_asynchronous_in_", CancelAsynchronousInWait, 5, false},
                       {"cancel_asynchronous_after_", CancelAsynchronousAfterWait, 10, false}};

void RunChild(const Mode& mode, const Kind& kind, const Test& test) {
	alarm(300); // (should the parent be gone)
	for (const char* env: mode.env) {
		if (env != nullptr) {
			putenv(const_cast<char*>(env));
		}
	}
	Common::InitializeThreads();
	Common::Subsystems subsystems;
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();
	subsystems.Initialize<PthreadLifecycle>();
	PthreadInitSelfForMainThread();
	g_kind = &kind;
	test.run();
	std::fflush(stdout);
	std::_Exit(0);
}

} // namespace

int main(int argc, char** argv) {
	using Clock      = std::chrono::steady_clock;
	const auto start = Clock::now();
	void*      page  = mmap(nullptr, sizeof(*g_rounds), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (page == MAP_FAILED) {
		std::printf("CancelWaitTests: no shared memory\n");
		return 1;
	}
	g_rounds       = new (page) std::atomic<int>(0);
	unsigned   part = 0, parts = 0;
	char       end   = 0;
	const bool split = argc > 1 && std::sscanf(argv[1], "%u/%u%c", &part, &parts, &end) == 2;
	if (split && (part == 0 || part > parts)) {
		std::printf("CancelWaitTests: no part %s\n", argv[1]);
		return 1;
	}
	unsigned all = 0;
	int      ran = 0, failed = 0;
	for (const auto& mode: kModes) {
		for (const auto& test: kTests) {
			for (const auto& kind: kKinds) {
				const std::string name = std::string(test.name) + kind.name + mode.name;
				if ((test.run == CancelInOnceRoutine && std::string(kind.name) != "once") ||
				    (test.run == CancelPendingAtSemWait && std::string(kind.name) != "sem_wait") ||
				    ((test.run == CancelAsynchronousInWait || test.run == CancelAsynchronousAfterWait) &&
				     !std::string(kind.name).starts_with("rwlock")) ||
				    (test.race && !kind.one_at_a_time)) {
					continue;
				}
				all++;
				if (split ? (all - 1) % parts != part - 1 : argc > 1 && name.find(argv[1]) == std::string::npos) {
					continue;
				}
				if (Clock::now() - start > std::chrono::seconds(300)) {
					std::printf("CancelWaitTests: the time is up\n");
					return 1;
				}
				ran++;
				std::fflush(stdout);
				*g_rounds         = 0;
				const pid_t child = fork();
				if (child == 0) {
					RunChild(mode, kind, test);
				}
				int   status = 0, rounds = 0;
				pid_t ended = child > 0 ? 0 : -1;
				for (auto last = Clock::now(); ended == 0;) {
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
					ended = waitpid(child, &status, WNOHANG);
					if (const int now = *g_rounds; now != rounds) {
						rounds = now;
						last   = Clock::now();
					}
					if (ended == 0 && (Clock::now() - last > std::chrono::seconds(test.seconds) || Clock::now() - start > std::chrono::seconds(300))) {
						(void)kill(child, SIGALRM);
						ended = waitpid(child, &status, 0);
					}
				}
				const bool ok = ended == child && status == 0;
				failed += ok ? 0 : 1;
				std::printf("%s %s%s\n", ok ? "ok     " : "FAILED ", name.c_str(), ok ? "" : WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM ? " (hangs)" : WIFSIGNALED(status) ? " (signal)" : "");
			}
		}
		if (failed != 0 && !split) {
			break; // the other switches would tell the same
		}
	}
	std::printf("CancelWaitTests: %d of %d ok\n", ran - failed, split ? static_cast<int>(all) : ran);
	return failed == 0 && ran != 0 ? 0 : 1;
}
