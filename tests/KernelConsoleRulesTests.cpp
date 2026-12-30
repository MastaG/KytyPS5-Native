// libkernel's answers where a PS5's were measured. Each case runs in a child process of its own, so its switches are read
// fresh and a case that ends the emulator is one failed case.
//   kernel_console_rules_tests [part of a case's name]
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "kernel/eventFlag.h"
#include "kernel/eventQueue.h"
#include "kernel/fileSystem.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "kernel/semaphore.h"
#include "kernel/syncOnAddress.h"
#include "kernel/titleClock.h"
#include "libs/errno.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>
#include <vector>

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
namespace FileSystem = Libs::LibKernel::FileSystem;
namespace Memory     = Libs::LibKernel::Memory;

constexpr uint32_t kFifo = 1;

// The races count their rounds here. A case that takes long because the machine is busy goes on, one that stands still is ended.
std::atomic<int> g_rounds {0};
void             Round() { g_rounds.fetch_add(1, std::memory_order_relaxed); }

void Fail(const char* text, long long got) {
	std::fprintf(stderr, "    failed: %s (got 0x%llx)\n", text, static_cast<unsigned long long>(got));
	std::fflush(stderr);
	std::_Exit(1);
}
void Check(bool value, const char* text) {
	if (!value) {
		Fail(text, 0);
	}
}
void Equal(int got, int want, const char* text) {
	if (got != want) {
		Fail(text, static_cast<unsigned>(got));
	}
}

// Handles by their bits, whatever type they have.
template <typename Handle>
Handle Bits(uint64_t bits) {
	static_assert(sizeof(Handle) == sizeof(bits));
	Handle handle {};
	std::memcpy(&handle, &bits, sizeof(bits));
	return handle;
}

void Settle() {
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
}

// ---- Semaphores and event flags ----

// ESRCH: an unknown and a null handle in poll, signal, cancel and delete (orezraey, PS5 13.60, AnyPS5 PR 11195), a deleted
// one in a wait (xXPBSXx, 11.60, PR 33151). A deleted handle is an unknown one in the other calls too.
void SemaDeleted() {
	Semaphore::KernelSema sem {};
	Equal(Semaphore::KernelCreateSema(&sem, "gone", kFifo, 1, 2, nullptr), OK, "create");
	Equal(Semaphore::KernelDeleteSema(sem), OK, "delete");
	uint32_t micros = 1000;
	Equal(Semaphore::KernelPollSema(sem, 1), KERNEL_ERROR_ESRCH, "poll of a deleted semaphore");
	Equal(Semaphore::KernelSignalSema(sem, 1), KERNEL_ERROR_ESRCH, "signal of a deleted semaphore");
	Equal(Semaphore::KernelWaitSema(sem, 1, &micros), KERNEL_ERROR_ESRCH, "wait on a deleted semaphore");
	Check(micros == 1000, "a refused wait leaves the timeout");
	Equal(Semaphore::KernelCancelSema(sem, 0, nullptr), KERNEL_ERROR_ESRCH, "cancel of a deleted semaphore");
	Equal(Semaphore::KernelDeleteSema(sem), KERNEL_ERROR_ESRCH, "second delete");
	for (const uint64_t bits: {uint64_t {0}, uint64_t {0x22}, uint64_t {0x7fffffff}, uint64_t {0x123456789}, ~uint64_t {0}}) {
		Equal(Semaphore::KernelPollSema(Bits<Semaphore::KernelSema>(bits), 1), KERNEL_ERROR_ESRCH, "poll of an unknown handle");
		Equal(Semaphore::KernelDeleteSema(Bits<Semaphore::KernelSema>(bits)), KERNEL_ERROR_ESRCH, "delete of an unknown handle");
	}
}

// ESRCH: a deleted handle in a wait and a poll, a null one in a set (xXPBSXx, PS5 11.60, AnyPS5 PR 33150). The other calls
// treat it alike.
void FlagDeleted() {
	EventFlag::KernelEventFlag ef {};
	Equal(EventFlag::KernelCreateEventFlag(&ef, "gone", 0x21, 1, nullptr), OK, "create");
	Equal(EventFlag::KernelDeleteEventFlag(ef), OK, "delete");
	uint64_t result = 7;
	uint32_t micros = 1000;
	Equal(EventFlag::KernelPollEventFlag(ef, 1, 2, &result), KERNEL_ERROR_ESRCH, "poll of a deleted flag");
	Equal(EventFlag::KernelWaitEventFlag(ef, 1, 2, &result, &micros), KERNEL_ERROR_ESRCH, "wait on a deleted flag");
	Equal(EventFlag::KernelSetEventFlag(ef, 1), KERNEL_ERROR_ESRCH, "set of a deleted flag");
	Equal(EventFlag::KernelClearEventFlag(ef, 0), KERNEL_ERROR_ESRCH, "clear of a deleted flag");
	Equal(EventFlag::KernelCancelEventFlag(ef, 0, nullptr), KERNEL_ERROR_ESRCH, "cancel of a deleted flag");
	Equal(EventFlag::KernelDeleteEventFlag(ef), KERNEL_ERROR_ESRCH, "second delete");
	Check(result == 7 && micros == 1000, "a refused call leaves its outputs");
	for (const uint64_t bits: {uint64_t {0}, uint64_t {0x22}, uint64_t {0x7fffffff}, uint64_t {0x123456789}, ~uint64_t {0}}) {
		Equal(EventFlag::KernelSetEventFlag(Bits<EventFlag::KernelEventFlag>(bits), 1), KERNEL_ERROR_ESRCH, "set of an unknown handle");
	}
}

// A handle names one kind of object: a flag's is no semaphore.
void HandleKinds() {
	Semaphore::KernelSema      sem {};
	EventFlag::KernelEventFlag ef {};
	Equal(Semaphore::KernelCreateSema(&sem, "kind", kFifo, 1, 2, nullptr), OK, "create a semaphore");
	Equal(EventFlag::KernelCreateEventFlag(&ef, "kind", 0x21, 1, nullptr), OK, "create a flag");
	uint64_t sem_bits = 0, ef_bits = 0;
	std::memcpy(&sem_bits, &sem, sizeof(sem_bits));
	std::memcpy(&ef_bits, &ef, sizeof(ef_bits));
	Equal(Semaphore::KernelPollSema(Bits<Semaphore::KernelSema>(ef_bits), 1), KERNEL_ERROR_ESRCH, "a flag as a semaphore");
	Equal(EventFlag::KernelSetEventFlag(Bits<EventFlag::KernelEventFlag>(sem_bits), 1), KERNEL_ERROR_ESRCH, "a semaphore as a flag");
	Equal(Semaphore::KernelPollSema(sem, 1), OK, "the semaphore is as it was");
}

// An old handle stays dead however often its place is used again.
void HandleReuse() {
	std::vector<Semaphore::KernelSema> old;
	for (int i = 0; i < 20000; i++) {
		Semaphore::KernelSema sem {};
		Equal(Semaphore::KernelCreateSema(&sem, "again", kFifo, 1, 1, nullptr), OK, "create");
		for (const auto& gone: old) {
			Check(std::memcmp(&gone, &sem, sizeof(sem)) != 0, "a handle is not given out twice");
		}
		Equal(Semaphore::KernelDeleteSema(sem), OK, "delete");
		if (i % 500 == 0) {
			old.push_back(sem);
		}
	}
	for (const auto& gone: old) {
		Equal(Semaphore::KernelPollSema(gone, 1), KERNEL_ERROR_ESRCH, "an old handle");
	}
}

// "Wait for the worker, then delete": the signal that released the waiter still runs while the object goes. Its answer is
// OK every time, as it was in time.
template <typename Make, typename Signal, typename WaitDelete>
void SignalAgainstDelete(int rounds, Make make, Signal signal, WaitDelete wait_delete) {
	using Handle = decltype(make());
	std::atomic<uint64_t> shared {0};
	std::atomic<int>      go {0}, done {0};
	std::thread           signaler([&] {
		for (int i = 1; i <= rounds; i++) {
			while (go.load(std::memory_order_acquire) != i) {
			}
			signal(Bits<Handle>(shared.load(std::memory_order_relaxed)));
			done.store(i, std::memory_order_release);
		}
	});
	for (int i = 1; i <= rounds; i++) {
		const Handle handle = make();
		uint64_t     bits   = 0;
		std::memcpy(&bits, &handle, sizeof(bits));
		shared.store(bits, std::memory_order_relaxed);
		go.store(i, std::memory_order_release);
		wait_delete(handle);
		while (done.load(std::memory_order_acquire) != i) {
		}
		Round();
	}
	signaler.join();
}

void SemaSignalAgainstDelete() {
	SignalAgainstDelete(
	    300000,
	    [] {
		    Semaphore::KernelSema sem {};
		    Equal(Semaphore::KernelCreateSema(&sem, "race", kFifo, 0, 1, nullptr), OK, "create");
		    return sem;
	    },
	    [](Semaphore::KernelSema sem) { Equal(Semaphore::KernelSignalSema(sem, 1), OK, "the signal that released the waiter"); },
	    [](Semaphore::KernelSema sem) {
		    Equal(Semaphore::KernelWaitSema(sem, 1, nullptr), OK, "wait");
		    Equal(Semaphore::KernelDeleteSema(sem), OK, "delete after the wait");
	    });
}

void FlagSetAgainstDelete() {
	SignalAgainstDelete(
	    300000,
	    [] {
		    EventFlag::KernelEventFlag ef {};
		    Equal(EventFlag::KernelCreateEventFlag(&ef, "race", 0x21, 0, nullptr), OK, "create");
		    return ef;
	    },
	    [](EventFlag::KernelEventFlag ef) { Equal(EventFlag::KernelSetEventFlag(ef, 1), OK, "the set that released the waiter"); },
	    [](EventFlag::KernelEventFlag ef) {
		    Equal(EventFlag::KernelWaitEventFlag(ef, 1, 0x12, nullptr, nullptr), OK, "wait");
		    Equal(EventFlag::KernelDeleteEventFlag(ef), OK, "delete after the wait");
	    });
}

// Many threads create, use and delete while others signal whatever handle they saw last: live ones, and ones whose place
// holds another semaphore by now. A count must not reach a semaphore it was not meant for: each thread has some whose handle
// it tells nobody, and those stay empty.
void HandleChurn() {
	std::atomic<uint64_t>    slots[8] {};
	std::atomic<bool>        stop {false};
	std::atomic<uint64_t>    hits {0}, misses {0};
	std::vector<std::thread> threads;
	const auto               create = [] {
		Semaphore::KernelSema sem {};
		Equal(Semaphore::KernelCreateSema(&sem, "churn", kFifo, 0, 1, nullptr), OK, "create");
		return sem;
	};
	for (int t = 0; t < 4; t++) {
		threads.emplace_back([&, t] {
			for (int i = 0; i < 60000; i++) {
				const auto told   = create();
				const auto untold = create();
				uint64_t   bits   = 0;
				std::memcpy(&bits, &told, sizeof(bits));
				slots[(t * 2 + i) & 7].store(bits, std::memory_order_release);
				const int poll = Semaphore::KernelPollSema(told, 1);
				Check(poll == OK || poll == KERNEL_ERROR_EBUSY, "poll of a live semaphore");
				Equal(Semaphore::KernelDeleteSema(told), OK, "delete");
				Equal(Semaphore::KernelPollSema(untold, 1), KERNEL_ERROR_EBUSY, "nobody signaled the one nobody knows");
				Equal(Semaphore::KernelDeleteSema(untold), OK, "delete");
				Round();
			}
		});
	}
	for (int t = 0; t < 3; t++) {
		threads.emplace_back([&, t] {
			while (!stop.load(std::memory_order_relaxed)) {
				const auto sem = Bits<Semaphore::KernelSema>(slots[(t * 3) & 7].load(std::memory_order_acquire));
				const int  ret = Semaphore::KernelSignalSema(sem, 1);
				Check(ret == OK || ret == KERNEL_ERROR_ESRCH || ret == KERNEL_ERROR_EINVAL, "signal of whatever is there");
				(ret == KERNEL_ERROR_ESRCH ? misses : hits).fetch_add(1, std::memory_order_relaxed);
			}
		});
	}
	for (int t = 0; t < 4; t++) {
		threads[static_cast<size_t>(t)].join();
	}
	stop = true;
	for (size_t t = 4; t < threads.size(); t++) {
		threads[t].join();
	}
	Check(hits.load() != 0 && misses.load() != 0, "the signals met live and dead handles");
}

// A signal of 0 and one of -1 are refused (orezraey, PS5 13.60, AnyPS5 PR 11195).
void SemaSignalCounts() {
	Semaphore::KernelSema sem {};
	Equal(Semaphore::KernelCreateSema(&sem, "counts", kFifo, 1, 3, nullptr), OK, "create");
	Equal(Semaphore::KernelSignalSema(sem, 0), KERNEL_ERROR_EINVAL, "signal of 0");
	Equal(Semaphore::KernelSignalSema(sem, -1), KERNEL_ERROR_EINVAL, "signal of -1");
	Equal(Semaphore::KernelSignalSema(sem, INT32_MIN), KERNEL_ERROR_EINVAL, "signal of the lowest count");
	Equal(Semaphore::KernelSignalSema(sem, INT32_MAX), KERNEL_ERROR_EINVAL, "signal of the highest count");
	Equal(Semaphore::KernelPollSema(sem, 1), OK, "the count is as it was");
	Equal(Semaphore::KernelPollSema(sem, 1), KERNEL_ERROR_EBUSY, "and no higher");
}

// A waiter for 3, then one for 1; a signal of 1. A console serves nobody and a poll still gets the count; the next
// signals wake the queue in order (measured on a PS5 13.59, AnyPS5 PR 21061).
void SemaQueueHead() {
	Semaphore::KernelSema sem {};
	Equal(Semaphore::KernelCreateSema(&sem, "head", kFifo, 0, 10, nullptr), OK, "create");
	std::atomic<bool> three {false}, one {false};
	std::thread       a([&] {
		Equal(Semaphore::KernelWaitSema(sem, 3, nullptr), OK, "wait for 3");
		three = true;
	});
	Settle();
	std::thread b([&] {
		Equal(Semaphore::KernelWaitSema(sem, 1, nullptr), OK, "wait for 1");
		one = true;
	});
	Settle();
	Equal(Semaphore::KernelSignalSema(sem, 1), OK, "signal 1");
	Settle();
	Check(!three && !one, "nobody passes the head of the queue");
	Equal(Semaphore::KernelPollSema(sem, 1), OK, "a poll takes the free count");
	Equal(Semaphore::KernelSignalSema(sem, 3), OK, "signal 3");
	Settle();
	Check(three && !one, "the head is served first");
	Equal(Semaphore::KernelSignalSema(sem, 1), OK, "signal 1 more");
	a.join();
	b.join();
	Check(one.load(), "then the one behind it");
}

// The head times out: the count stays free and the waiter behind it sleeps on until the next signal.
void SemaQueueHeadTimeout() {
	Semaphore::KernelSema sem {};
	Equal(Semaphore::KernelCreateSema(&sem, "head", kFifo, 0, 10, nullptr), OK, "create");
	std::atomic<bool> one {false};
	std::thread       a([&] {
		uint32_t micros = 800000;
		Equal(Semaphore::KernelWaitSema(sem, 3, &micros), KERNEL_ERROR_ETIMEDOUT, "the head times out");
	});
	Settle();
	std::thread b([&] {
		Equal(Semaphore::KernelWaitSema(sem, 1, nullptr), OK, "wait for 1");
		one = true;
	});
	Settle();
	Equal(Semaphore::KernelSignalSema(sem, 1), OK, "signal 1");
	a.join();
	Settle();
	Check(!one, "a timeout hands no count on");
	Equal(Semaphore::KernelSignalSema(sem, 1), OK, "the next signal");
	b.join();
	Equal(Semaphore::KernelPollSema(sem, 1), OK, "one count is left");
}

// Off: the waiter behind the head is served, as before.
void SemaQueueHeadOff() {
	Semaphore::KernelSema sem {};
	Equal(Semaphore::KernelCreateSema(&sem, "head", kFifo, 0, 10, nullptr), OK, "create");
	std::thread a([&] { Equal(Semaphore::KernelWaitSema(sem, 3, nullptr), OK, "wait for 3"); });
	Settle();
	std::thread b([&] { Equal(Semaphore::KernelWaitSema(sem, 1, nullptr), OK, "wait for 1"); });
	Settle();
	Equal(Semaphore::KernelSignalSema(sem, 1), OK, "signal 1");
	b.join();
	Equal(Semaphore::KernelSignalSema(sem, 3), OK, "signal 3");
	a.join();
}

// ---- Time zone ----

struct ZoneRecord {
	int64_t time;
	int32_t standard; // seconds east of UTC
	int32_t daylight; // seconds in force
};
struct Minutes {
	int32_t east;
	int32_t daylight;
};
using UtcToLocal = int(KYTY_SYSV_ABI*)(int64_t utc, int64_t* local, ZoneRecord* record, uint64_t* zone_daylight);
using LocalToUtc = int(KYTY_SYSV_ABI*)(int64_t local, int64_t isdst, int64_t* utc, ZoneRecord* record, uint64_t* zone_daylight);
using GetZone    = int(KYTY_SYSV_ABI*)(Minutes* zone);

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

void Zone(const char* tz) {
	setenv("TZ", tz, 1);
	tzset();
}

int64_t Epoch(int year, int month, int day, int hour, int minute) {
	std::tm tm {};
	tm.tm_year = year - 1900;
	tm.tm_mon  = month - 1;
	tm.tm_mday = day;
	tm.tm_hour = hour;
	tm.tm_min  = minute;
	return timegm(&tm);
}

constexpr uint64_t kCell = 0xababababababababull; // the last argument is 32 bits wide: the upper half stays
constexpr uint64_t Cell(uint32_t value) { return (kCell & 0xffffffff00000000ull) | value; }

// A January and a July instant, whatever day it is today. The records are those of a console set to Central European time
// (PS5 11.60, AnyPS5's kernel-timezone-measured-1160).
void ZoneBothSeasons() {
	Zone("CET-1CEST,M3.5.0,M10.5.0/3");
	const auto to_local = Export<UtcToLocal>("-o5uEDpN+oY");
	const auto to_utc   = Export<LocalToUtc>("0NTHN1NKONI");
	struct {
		int64_t utc;
		int32_t daylight;
	} const instants[] = {{1767225600, 0}, {1782864000, 3600}, {1000000000, 3600}};
	for (const auto& at: instants) {
		int64_t    local = 0, utc = 0;
		ZoneRecord record {-1, -1, -1};
		uint64_t   amount = kCell;
		Equal(to_local(at.utc, &local, &record, &amount), OK, "to local");
		Check(local == at.utc + 3600 + at.daylight, "the local time has the daylight saving of its date");
		Check(record.standard == 3600 && record.daylight == at.daylight, "the record of the date");
		if (amount != Cell(3600)) {
			Fail("the zone's daylight amount, 32 bits, in winter as in summer", static_cast<long long>(amount));
		}
		record = {-1, -1, -1};
		amount = kCell;
		Equal(to_utc(local, at.daylight != 0, &utc, &record, &amount), OK, "to UTC");
		Check(utc == at.utc, "back to the instant");
		Check(record.standard == 3600 && record.daylight == at.daylight, "the record is filled to its end");
		Check(amount == Cell(3600), "the amount again");
	}
	Equal(to_local(0, nullptr, nullptr, nullptr), OK, "null outputs, to local");
	Equal(to_utc(0, 0, nullptr, nullptr, nullptr), OK, "null outputs, to UTC");
}

// The hour that comes twice goes by tm_isdst, the hour that never comes counts on from before the change.
void ZoneChangeHours() {
	Zone("CET-1CEST,M3.5.0,M10.5.0/3");
	const auto    to_utc = Export<LocalToUtc>("0NTHN1NKONI");
	const int64_t twice  = Epoch(2026, 10, 25, 2, 30);
	const int64_t never  = Epoch(2026, 3, 29, 2, 30);
	int64_t       utc    = 0;
	ZoneRecord    record {};
	Equal(to_utc(twice, 1, &utc, &record, nullptr), OK, "twice, daylight saving");
	Check(utc == Epoch(2026, 10, 25, 0, 30) && record.daylight == 3600, "the first of the two");
	Equal(to_utc(twice, 0, &utc, &record, nullptr), OK, "twice, standard time");
	Check(utc == Epoch(2026, 10, 25, 1, 30) && record.daylight == 0, "the second of the two");
	Equal(to_utc(twice, -1, &utc, &record, nullptr), OK, "twice, not said");
	Check(utc == Epoch(2026, 10, 25, 0, 30), "the first when the title does not say");
	Equal(to_utc(never, -1, &utc, &record, nullptr), OK, "never");
	Check(utc == Epoch(2026, 3, 29, 1, 30), "the offset from before the change");
}

void ZoneSouthAndNone() {
	Zone("AEST-10AEDT,M10.1.0,M4.1.0/3");
	const auto to_local = Export<UtcToLocal>("-o5uEDpN+oY");
	int64_t    local    = 0;
	ZoneRecord record {};
	uint64_t   amount = kCell;
	Equal(to_local(1767225600, &local, &record, &amount), OK, "January in the south");
	Check(local == 1767225600 + 39600 && record.standard == 36000 && record.daylight == 3600 && amount == Cell(3600), "summer there");
	Equal(to_local(1782864000, &local, &record, &amount), OK, "July in the south");
	Check(local == 1782864000 + 36000 && record.standard == 36000 && record.daylight == 0, "winter there");
}

void ZoneWithoutDaylight() {
	Zone("XXX-5:30");
	const auto to_local = Export<UtcToLocal>("-o5uEDpN+oY");
	int64_t    local    = 0;
	ZoneRecord record {};
	uint64_t   amount = kCell;
	Equal(to_local(1782864000, &local, &record, &amount), OK, "to local");
	Check(local == 1782864000 + 19800 && record.standard == 19800 && record.daylight == 0 && amount == Cell(0), "half an hour, no daylight");
}

// sceKernelGettimezone: minutes east of UTC and the daylight minutes in force (a PS5 on US Eastern answered -300 and 60 in
// summer, one on Central European time 60 and 0 in winter).
void ZoneNow() {
	for (const char* tz: {"CET-1CEST,M3.5.0,M10.5.0/3", "AEST-10AEDT,M10.1.0,M4.1.0/3", "EST5EDT,M3.2.0,M11.1.0"}) {
		Zone(tz);
		const std::time_t now = std::time(nullptr);
		std::tm           tm {};
		localtime_r(&now, &tm);
		const int daylight = tm.tm_isdst > 0 ? 60 : 0;
		Minutes   zone {-1, -1};
		Equal(Export<GetZone>("kOcnerypnQA")(&zone), OK, "get the zone");
		Check(zone.east == tm.tm_gmtoff / 60 - daylight && zone.daylight == daylight, "minutes east, daylight minutes");
	}
}

// ---- Waits on an address ----

struct GuestThread {
	Pthread              thread = nullptr;
	std::vector<uint8_t> stack  = std::vector<uint8_t>(1024 * 1024);

	void Start(pthread_entry_func_t entry, void* arg) {
		Common::Singleton<Loader::RuntimeLinker>::Instance();
		PthreadAttr attr = nullptr;
		Equal(PthreadAttrInit(&attr), OK, "thread attribute");
		Equal(PthreadAttrSetstack(&attr, stack.data(), stack.size()), OK, "thread stack");
		Equal(PthreadCreate(&thread, &attr, entry, arg, "LockTest"), OK, "create a thread");
		Equal(PthreadAttrDestroy(&attr), OK, "destroy the attribute");
	}
	void Join() { Equal(PthreadJoin(thread, nullptr), OK, "join"); }
};

uint32_t g_left_word = 0;

void KYTY_SYSV_ABI ExitInHandler(int /*signum*/, void* /*context*/) {
	PthreadExit(nullptr);
}

void* KYTY_SYSV_ABI WaitForWord(void* /*arg*/) {
	(void)SyncOnAddress::Wait32(&g_left_word, 0, nullptr, KernelPollPendingSignalsForCurrentThread);
	return nullptr;
}

// A signal handler that ends its thread leaves the wait it interrupted without a wake or a timeout. Nothing of that wait may
// stay behind: its place in the queue was on the stack that is gone.
void WaitLeftByExit() {
	const auto install = Export<int(KYTY_SYSV_ABI*)(int, void*)>("WkwEd3N7w0Y");
	const auto raise   = Export<int(KYTY_SYSV_ABI*)(Pthread, int)>("il03nluKfMk");
	Equal(install(30, reinterpret_cast<void*>(ExitInHandler)), OK, "install the handler");
	GuestThread gone;
	gone.Start(WaitForWord, nullptr);
	while (!SyncOnAddress::HasWaiters(&g_left_word)) {
		std::this_thread::yield();
	}
	Settle();
	Equal(raise(gone.thread, 30), OK, "raise");
	gone.Join();
	std::memset(gone.stack.data(), 0xff, gone.stack.size());
	Check(!SyncOnAddress::HasWaiters(&g_left_word), "nobody waits there");
	Equal(SyncOnAddress::Wake(&g_left_word, 1), 0, "and nobody is woken");
	std::thread next([] { Equal(SyncOnAddress::Wait32(&g_left_word, 0, nullptr), OK, "the next wait"); });
	while (SyncOnAddress::Wake(&g_left_word, 1) == 0) {
		std::this_thread::yield();
	}
	next.join();
}

// ---- The clock ----

// What sceKernelReadTsc has to answer for a reading of the host's TSC.
uint64_t GuestTsc(uint64_t host, uint64_t scale) {
	return scale == 0 ? host : static_cast<uint64_t>((static_cast<unsigned __int128>(host) * scale) >> 32u);
}

// Eight threads that read the clock first of all, then on: every reading lies between two of the host's TSC, at the title's
// rate from the first one, and none goes back.
void ClockReads() {
	const bool               scaled = std::getenv("KYTY_TEST_GUEST_TSC") != nullptr;
	constexpr int            READS  = 1000000;
	std::atomic<int>         ready {0};
	std::vector<std::thread> threads;
	struct First {
		uint64_t before, read, after;
	} first[8] {};
	for (int t = 0; t < 8; t++) {
		threads.emplace_back([&, t] {
			ready++;
			while (ready.load() != 8) {
			}
			first[t].before = __builtin_ia32_rdtsc();
			first[t].read   = KernelReadTsc();
			first[t].after  = __builtin_ia32_rdtsc();
			const uint64_t scale = scaled ? KernelGuestTscMultiplier() : 0;
			uint64_t       last  = first[t].read;
			for (int i = 0; i < READS; i++) {
				const uint64_t before = GuestTsc(__builtin_ia32_rdtsc(), scale);
				const uint64_t read   = KernelReadTsc();
				const uint64_t after  = GuestTsc(__builtin_ia32_rdtsc(), scale);
				if (read < before || read > after) {
					Fail("the host's clock at the title's rate", static_cast<long long>(read - before));
				}
				Check(read >= last, "never backwards");
				last = read;
			}
		});
	}
	for (auto& thread: threads) {
		thread.join();
	}
	const uint64_t scale = scaled ? KernelGuestTscMultiplier() : 0;
	for (const auto& f: first) {
		Check(f.read >= GuestTsc(f.before, scale) && f.read <= GuestTsc(f.after, scale), "the first reading is at the title's rate too");
	}
	const uint64_t tsc   = KernelReadTsc();
	const auto     start = std::chrono::steady_clock::now();
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	const double rate    = static_cast<double>(KernelReadTsc() - tsc) / seconds;
	const double want    = static_cast<double>(KernelGetTscFrequency());
	Check(rate > want * 0.97 && rate < want * 1.03, "at the frequency the title is told");
	Check(!scaled || want == 1.6e9, "1.6 GHz with --guest-tsc");
}

// How the title's clock stands against the host's: measured here once more, by the same two clocks. (It shows that the rate is the one of the number the
// title is told, with --guest-tsc too; not that the kernel's raw clock is the right one to measure by.)
void TitleClockAgainstTheHosts() {
	const auto read = [] {
		return ReadClocks([] { return KernelReadTsc(); },
		                  [] {
			                  timespec t {};
			                  ::clock_gettime(CLOCK_MONOTONIC_RAW, &t);
			                  return static_cast<uint64_t>(t.tv_sec) * 1000000000 + static_cast<uint64_t>(t.tv_nsec);
		                  });
	};
	(void)KernelTitleClockRate(); // (measures at its first call)
	const auto a = read();
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	const auto   measured = MeasureTsc(a, read());
	const double rate     = measured.hz / static_cast<double>(KernelGetTscFrequency());
	std::printf("title clock %.7f, measured again %.7f (good to %.2f ppm)\n", KernelTitleClockRate(), rate, measured.error * 1e6);
	Check(std::fabs(rate - KernelTitleClockRate()) < 2e-6 + measured.error, "the title clock's rate");
}

// ---- Calls on unused, destroyed or bad pthread objects ----

void CondUnusedDestroy() {
	PthreadCond cond = nullptr;
	Equal(PthreadCondDestroy(&cond), OK, "destroy a static condition nobody used");
	Equal(PthreadCondDestroy(nullptr), KERNEL_ERROR_EINVAL, "a null pointer");
	Equal(PthreadCondSignal(&cond), OK, "it still works");
	Equal(PthreadCondDestroy(&cond), OK, "destroy it used");
	Equal(PthreadCondDestroy(&cond), KERNEL_ERROR_EINVAL, "a second time");
	Equal(Libs::Posix::pthread_cond_destroy(&cond), 22, "a second time, POSIX");
}

void RwlockFirstUseTrywrlock() {
	PthreadRwlock lock = nullptr;
	Equal(PthreadRwlockTrywrlock(&lock), OK, "trywrlock sets a static lock up");
	Equal(PthreadRwlockUnlock(&lock), OK, "unlock");
	PthreadRwlock posix = nullptr;
	Equal(Libs::Posix::pthread_rwlock_trywrlock(&posix), 0, "the POSIX call as well");
}

void MutexattrBad() {
	PthreadMutexattr attr = nullptr;
	Equal(PthreadMutexattrSettype(&attr, 1), KERNEL_ERROR_EINVAL, "settype of an uninitialized attribute");
	Equal(PthreadMutexattrSetprotocol(&attr, 0), KERNEL_ERROR_EINVAL, "setprotocol of an uninitialized attribute");
	Equal(PthreadMutexattrDestroy(&attr), KERNEL_ERROR_EINVAL, "destroy of an uninitialized attribute");
	Equal(PthreadMutexattrDestroy(nullptr), KERNEL_ERROR_EINVAL, "destroy of null");
	PthreadMutex mutex = nullptr;
	Equal(PthreadMutexInit(&mutex, &attr, "default"), OK, "an uninitialized attribute is the default one");
	Equal(PthreadMutexLock(&mutex), OK, "lock");
	Equal(PthreadMutexLock(&mutex), KERNEL_ERROR_EDEADLK, "the default type checks errors");
	Equal(PthreadMutexUnlock(&mutex), OK, "unlock");
	Equal(PthreadMutexattrInit(&attr), OK, "init");
	Equal(PthreadMutexattrSetprotocol(&attr, 3), KERNEL_ERROR_EINVAL, "protocol 3");
	Equal(PthreadMutexattrSetprotocol(&attr, -1), KERNEL_ERROR_EINVAL, "protocol -1");
	Equal(PthreadMutexattrSetprotocol(&attr, 2), OK, "protocol 2");
	Equal(PthreadMutexattrDestroy(&attr), OK, "destroy");
	Equal(PthreadMutexattrDestroy(&attr), KERNEL_ERROR_EINVAL, "destroy twice");
}

void AttrBad() {
	PthreadAttr attr = nullptr;
	Equal(PthreadAttrInit(&attr), OK, "init");
	Equal(PthreadAttrSetdetachstate(&attr, 2), KERNEL_ERROR_EINVAL, "detach state 2");
	Equal(PthreadAttrSetinheritsched(&attr, 1), KERNEL_ERROR_ENOTSUP, "inherit 1");
	Equal(PthreadAttrSetinheritsched(&attr, 2), KERNEL_ERROR_ENOTSUP, "inherit 2");
	int state = -1, inherit = -1;
	Equal(PthreadAttrGetdetachstate(&attr, &state), OK, "read the detach state");
	Equal(PthreadAttrGetinheritsched(&attr, &inherit), OK, "read the inheritance");
	Check(state == 0 && inherit == 4, "a refused value changes nothing");
}

void OtherAttrsUninitialized() {
	PthreadCondattr   cond = nullptr;
	PthreadRwlockattr lock = nullptr;
	Equal(PthreadCondattrDestroy(&cond), KERNEL_ERROR_EINVAL, "a condition attribute");
	Equal(PthreadRwlockattrDestroy(&lock), KERNEL_ERROR_EINVAL, "a rwlock attribute");
	int type = 0;
	Equal(PthreadRwlockattrSettype(&lock, 1), KERNEL_ERROR_EINVAL, "its type");
	Equal(PthreadRwlockattrGettype(&lock, &type), KERNEL_ERROR_EINVAL, "its type, read");
	PthreadCond c = nullptr;
	Equal(PthreadCondInit(&c, &cond, "default"), OK, "an uninitialized attribute is the default one");
}

void CancelStateBad() {
	int old = 5;
	Equal(PthreadSetcancelstate(2, &old), KERNEL_ERROR_EINVAL, "state 2");
	Equal(PthreadSetcancelstate(-1, &old), KERNEL_ERROR_EINVAL, "state -1");
	Equal(PthreadSetcanceltype(1, &old), KERNEL_ERROR_EINVAL, "type 1");
	Check(old == 5, "a refused value writes nothing");
}

// A static mutex of the adaptive kind (value 1) destroyed before its first use. What a console answers is not measured.
void AdaptiveStaticUnusedDestroy() {
	auto mutex = reinterpret_cast<PthreadMutex>(uintptr_t {1});
	Equal(PthreadMutexDestroy(&mutex), OK, "destroy it unused");
	Equal(PthreadMutexLock(&mutex), OK, "its first use still makes it");
	Equal(PthreadMutexUnlock(&mutex), OK, "unlock");
	Equal(PthreadMutexDestroy(&mutex), OK, "destroy it used");
}

// A static mutex of the plain kind destroyed before its first use: 0 with the rules (a PS5 Pro 11.60, our own probe), refused without.
void PlainStaticUnusedDestroy() {
	const char*  rules = std::getenv("KYTY_KERNEL_CONSOLE_RULES");
	PthreadMutex mutex = nullptr;
	Equal(PthreadMutexDestroy(&mutex), rules == nullptr || rules[0] != '0' ? OK : KERNEL_ERROR_EINVAL, "destroy it unused");
	Equal(PthreadMutexLock(&mutex), OK, "its first use still makes it");
	Equal(PthreadMutexUnlock(&mutex), OK, "unlock");
	Equal(PthreadMutexDestroy(&mutex), OK, "destroy it used");
}

// ---- Locks destroyed while a thread is on its way out ----

// Memory the allocator takes from what was just freed, full of ones: a lock read from it is held for ever.
struct Rubble {
	std::vector<void*> pieces;
	Rubble() {
		for (size_t size = 320; size <= 512; size += 16) {
			void* piece = std::malloc(size);
			std::memset(piece, 0xff, size);
			pieces.push_back(piece);
		}
	}
	~Rubble() {
		for (void* piece: pieces) {
			std::free(piece);
		}
	}
	Rubble(const Rubble&)            = delete;
	Rubble& operator=(const Rubble&) = delete;
};

struct Broadcasts {
	static constexpr int ROUNDS  = 20000;
	static constexpr int WAITERS = 3;

	PthreadMutex     mutex = nullptr;
	PthreadCond      cond  = nullptr;
	int              round = 0, waiting = 0; // under the mutex
	std::atomic<int> ready {0}, out {0};

	static void* KYTY_SYSV_ABI Wait(void* arg) {
		auto& t = *static_cast<Broadcasts*>(arg);
		for (int i = 1; i <= ROUNDS; i++) {
			while (t.ready.load() != i) {
				PthreadYield();
			}
			Equal(PthreadMutexLock(&t.mutex), OK, "lock");
			t.waiting++;
			while (t.round != i) {
				Equal(PthreadCondWait(&t.cond, &t.mutex), OK, "wait");
			}
			Equal(PthreadMutexUnlock(&t.mutex), OK, "unlock");
			t.out++;
		}
		return nullptr;
	}
};

// Broadcast, then destroy at once: the woken threads are still leaving the condition.
void CondBroadcastThenDestroy() {
	Broadcasts  t;
	GuestThread threads[Broadcasts::WAITERS];
	Equal(PthreadMutexInit(&t.mutex, nullptr, "m"), OK, "init");
	for (auto& thread: threads) {
		thread.Start(Broadcasts::Wait, &t);
	}
	for (int i = 1; i <= Broadcasts::ROUNDS; i++) {
		Equal(PthreadCondInit(&t.cond, nullptr, "c"), OK, "init");
		t.ready = i;
		for (bool all = false; !all;) {
			Equal(PthreadMutexLock(&t.mutex), OK, "lock");
			all = t.waiting == Broadcasts::WAITERS;
			if (all) {
				t.waiting = 0;
				t.round   = i;
			}
			Equal(PthreadMutexUnlock(&t.mutex), OK, "unlock");
			if (!all) {
				PthreadYield(); // (on a busy machine the waiters may be waiting for this processor)
			}
		}
		Equal(PthreadCondBroadcast(&t.cond), OK, "broadcast");
		Equal(PthreadCondDestroy(&t.cond), OK, "destroy at once");
		const Rubble rubble;
		while (t.out.load() != i * Broadcasts::WAITERS) {
			PthreadYield();
		}
		Round();
	}
	for (auto& thread: threads) {
		thread.Join();
	}
}

struct LastOneOut {
	static constexpr int ROUNDS = 100000;

	struct Shared {
		PthreadMutex mutex = nullptr;
		int          users = 2;
	};
	Shared           shared[2];
	std::atomic<int> ready {0}, done {0};

	static void Leave(Shared* s) {
		Equal(PthreadMutexLock(&s->mutex), OK, "lock");
		const bool last = --s->users == 0;
		Equal(PthreadMutexUnlock(&s->mutex), OK, "unlock");
		if (last) {
			Equal(PthreadMutexDestroy(&s->mutex), OK, "the last one destroys it");
			const Rubble rubble;
		}
	}
	static void* KYTY_SYSV_ABI Run(void* arg) {
		auto& t = *static_cast<LastOneOut*>(arg);
		for (int i = 1; i <= ROUNDS; i++) {
			while (t.ready.load() != i) {
			}
			Leave(&t.shared[i & 1]);
			t.done = i;
		}
		return nullptr;
	}
};

// Two threads give up a counted object; the last one destroys the mutex that guards the count, while the other may still
// be in its unlock.
void MutexUnlockThenDestroy() {
	LastOneOut  t;
	GuestThread thread;
	thread.Start(LastOneOut::Run, &t);
	for (int i = 1; i <= LastOneOut::ROUNDS; i++) {
		auto& s = t.shared[i & 1];
		s.users = 2;
		Equal(PthreadMutexInit(&s.mutex, nullptr, "m"), OK, "init");
		t.ready = i;
		LastOneOut::Leave(&s);
		while (t.done.load() != i) {
		}
		Round();
	}
	thread.Join();
}

// A handle copied and both copies destroyed: the title's error, refused the second time. The next locks are locks of their
// own.
void DestroyedThroughACopy() {
	PthreadMutex mutex = nullptr;
	Equal(PthreadMutexInit(&mutex, nullptr, "m"), OK, "init a mutex");
	PthreadMutex copy = mutex;
	Equal(PthreadMutexDestroy(&mutex), OK, "destroy it");
	Equal(PthreadMutexDestroy(&copy), KERNEL_ERROR_EINVAL, "destroy the copy");
	PthreadMutex mutexes[4] {};
	for (auto& m: mutexes) {
		Equal(PthreadMutexInit(&m, nullptr, "m"), OK, "init");
		Equal(PthreadMutexTrylock(&m), OK, "nobody holds a new mutex");
	}
	for (auto& m: mutexes) {
		Equal(PthreadMutexUnlock(&m), OK, "each has its own holder");
	}
	PthreadCond cond = nullptr;
	Equal(PthreadCondInit(&cond, nullptr, "c"), OK, "init a condition");
	PthreadCond cond_copy = cond;
	Equal(PthreadCondDestroy(&cond), OK, "destroy it");
	Equal(PthreadCondDestroy(&cond_copy), KERNEL_ERROR_EINVAL, "destroy the copy");
	PthreadCond conds[2] {};
	Equal(PthreadCondInit(&conds[0], nullptr, "c"), OK, "init");
	Equal(PthreadCondInit(&conds[1], nullptr, "c"), OK, "init");
	Check(conds[0] != conds[1], "two conditions are two");
}

// Two threads destroy the same lock at once: one does it, the other is refused, every time.
void DestroyedByTwoThreads() {
	constexpr int    ROUNDS = 100000;
	PthreadMutex     mutex  = nullptr;
	PthreadCond      cond   = nullptr;
	std::atomic<int> round {0}, done {0}, destroyed {0};
	const auto       destroy = [&] {
		for (int destroys = 0; destroys < 2; destroys++) {
			const int ret = destroys == 0 ? PthreadMutexDestroy(&mutex) : PthreadCondDestroy(&cond);
			Check(ret == OK || ret == KERNEL_ERROR_EINVAL, "destroyed or refused");
			destroyed += ret == OK ? 1 : 0;
		}
	};
	std::thread other([&] {
		for (int i = 1; i <= ROUNDS; i++) {
			while (round.load() != i) {
			}
			destroy();
			done = i;
		}
	});
	for (int i = 1; i <= ROUNDS; i++) {
		PthreadMutex second = nullptr;
		Equal(PthreadMutexInit(&mutex, nullptr, "m"), OK, "init");
		Equal(PthreadMutexInit(&second, nullptr, "m"), OK, "init another");
		Equal(PthreadCondInit(&cond, nullptr, "c"), OK, "init");
		Check(mutex != second, "two mutexes are two");
		round = i;
		destroy();
		while (done.load() != i) {
		}
		Equal(destroyed.exchange(0), 2, "each lock is destroyed once");
		Equal(PthreadMutexDestroy(&second), OK, "destroy the other");
		Round();
	}
	other.join();
}

// ---- KYTY_KERNEL_CONSOLE_RULES ----

// A destroyed lock is refused until it is initialized again (PS5 13.60: rwlock and mutex hugodearaujo, AnyPS5 PR 4080 and
// 4158; condition orezraey, PR 10177).
void DestroyedLocks() {
	PthreadMutex mutex = nullptr;
	Equal(PthreadMutexInit(&mutex, nullptr, "m"), OK, "init a mutex");
	Equal(PthreadMutexDestroy(&mutex), OK, "destroy it");
	Equal(PthreadMutexLock(&mutex), KERNEL_ERROR_EINVAL, "lock");
	Equal(PthreadMutexTrylock(&mutex), KERNEL_ERROR_EINVAL, "trylock");
	Equal(PthreadMutexUnlock(&mutex), KERNEL_ERROR_EINVAL, "unlock");
	Equal(PthreadMutexDestroy(&mutex), KERNEL_ERROR_EINVAL, "destroy again");
	PthreadCond cond = nullptr;
	Equal(PthreadCondInit(&cond, nullptr, "c"), OK, "init a condition");
	Equal(PthreadCondDestroy(&cond), OK, "destroy it");
	Equal(PthreadCondSignal(&cond), KERNEL_ERROR_EINVAL, "signal");
	Equal(PthreadCondBroadcast(&cond), KERNEL_ERROR_EINVAL, "broadcast");
	PthreadRwlock lock = nullptr;
	Equal(PthreadRwlockInit(&lock, nullptr, "r"), OK, "init a rwlock");
	Equal(PthreadRwlockWrlock(&lock), OK, "take it");
	Equal(PthreadRwlockDestroy(&lock), OK, "destroy it held");
	Equal(PthreadRwlockUnlock(&lock), KERNEL_ERROR_EINVAL, "unlock");
	Equal(PthreadRwlockRdlock(&lock), KERNEL_ERROR_EINVAL, "rdlock");
	Equal(PthreadRwlockTrywrlock(&lock), KERNEL_ERROR_EINVAL, "trywrlock");
	Equal(PthreadRwlockDestroy(&lock), KERNEL_ERROR_EINVAL, "destroy again");
	Equal(PthreadMutexInit(&mutex, nullptr, "m"), OK, "a new mutex in its place");
	Equal(PthreadMutexLock(&mutex), OK, "works");
	Equal(PthreadCondInit(&cond, nullptr, "c"), OK, "a new condition in its place");
	Equal(PthreadCondSignal(&cond), OK, "works");
	Equal(PthreadRwlockInit(&lock, nullptr, "r"), OK, "a new rwlock in its place");
	Equal(PthreadRwlockRdlock(&lock), OK, "works");
}

void DestroyedLocksOff() {
	PthreadMutex mutex = nullptr;
	Equal(PthreadMutexInit(&mutex, nullptr, "m"), OK, "init a mutex");
	Equal(PthreadMutexDestroy(&mutex), OK, "destroy it");
	Equal(PthreadMutexDestroy(&mutex), KERNEL_ERROR_EINVAL, "destroy again");
	Equal(PthreadMutexLock(&mutex), OK, "made again by its next use, as before");
	Equal(PthreadMutexUnlock(&mutex), OK, "unlock");
	PthreadCond cond = nullptr;
	Equal(PthreadCondInit(&cond, nullptr, "c"), OK, "init a condition");
	Equal(PthreadCondDestroy(&cond), OK, "destroy it");
	Equal(PthreadCondSignal(&cond), OK, "made again");
	PthreadRwlock lock = nullptr;
	Equal(PthreadRwlockInit(&lock, nullptr, "r"), OK, "init a rwlock");
	Equal(PthreadRwlockWrlock(&lock), OK, "take it");
	Equal(PthreadRwlockDestroy(&lock), KERNEL_ERROR_EBUSY, "a held one stays");
	Equal(PthreadRwlockUnlock(&lock), OK, "unlock");
	Equal(PthreadRwlockDestroy(&lock), OK, "destroy it");
	Equal(PthreadRwlockDestroy(&lock), OK, "and again");
	Equal(PthreadRwlockRdlock(&lock), OK, "made again");
}

// FreeBSD 11, pthread_rwlock_rdlock(3) and pthread_rwlock_wrlock(3): the try calls answer EBUSY whenever they would have to
// wait. Does that hold when the caller itself is in the way, and does the refused try leave the lock as it was?
void RwlockTryByHolder() {
	for (const bool holds_write: {false, true}) {
		for (const bool tries_write: {false, true}) {
			PthreadRwlock lock = nullptr;
			Equal(holds_write ? PthreadRwlockWrlock(&lock) : PthreadRwlockRdlock(&lock), OK, "hold it");
			const bool waits = holds_write || tries_write;
			Equal(tries_write ? PthreadRwlockTrywrlock(&lock) : PthreadRwlockTryrdlock(&lock), waits ? KERNEL_ERROR_EBUSY : OK,
			      tries_write ? "try to write" : "try to read");
			Equal(tries_write ? Libs::Posix::pthread_rwlock_trywrlock(&lock) : Libs::Posix::pthread_rwlock_tryrdlock(&lock), waits ? 16 : 0,
			      "the POSIX call");
			for (int holds = waits ? 1 : 3; holds > 0; holds--) {
				Equal(PthreadRwlockUnlock(&lock), OK, "as many unlocks as locks");
			}
			Equal(PthreadRwlockTrywrlock(&lock), OK, "then it is free");
			Equal(PthreadRwlockUnlock(&lock), OK, "unlock");
		}
	}
}

// A call another of the title's threads makes. (A thread without a Pthread of its own is refused whatever it asks.)
struct OtherThreadOnRwlock {
	PthreadRwlock* lock;
	int            result = OK;

	int Call(pthread_entry_func_t entry) {
		GuestThread thread;
		thread.Start(entry, this);
		thread.Join();
		return result;
	}
	static void* KYTY_SYSV_ABI Unlock(void* arg) {
		auto* self   = static_cast<OtherThreadOnRwlock*>(arg);
		self->result = PthreadRwlockUnlock(self->lock);
		return nullptr;
	}
	static void* KYTY_SYSV_ABI ReadAndUnlock(void* arg) {
		auto* self   = static_cast<OtherThreadOnRwlock*>(arg);
		self->result = PthreadRwlockTryrdlock(self->lock);
		if (self->result == OK) {
			self->result = PthreadRwlockUnlock(self->lock);
		}
		return nullptr;
	}
};

// The writer that asks for its own lock with a timeout (orezraey, PS5 13.60, AnyPS5 PR 11230): the time runs out, all of it,
// and it is still the writer.
void RwlockTimedByWriter() {
	PthreadRwlock lock = nullptr;
	Equal(PthreadRwlockWrlock(&lock), OK, "write");
	for (const bool write: {false, true}) {
		const auto start = std::chrono::steady_clock::now();
		Equal(write ? PthreadRwlockTimedwrlock(&lock, 30000) : PthreadRwlockTimedrdlock(&lock, 30000), KERNEL_ERROR_ETIMEDOUT, "wait for itself");
		Check(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(30), "the whole time");
	}
	OtherThreadOnRwlock other {&lock};
	Equal(other.Call(OtherThreadOnRwlock::Unlock), KERNEL_ERROR_EPERM, "nobody else may unlock it");
	Equal(PthreadRwlockUnlock(&lock), OK, "the writer unlocks once");
	Equal(PthreadRwlockRdlock(&lock), OK, "and it is free");
	// A reader that asks to write (a PS5 Pro 11.60, our own probe); it stays the only reader and no writer is left waiting.
	Equal(PthreadRwlockTimedwrlock(&lock, 30000), KERNEL_ERROR_ETIMEDOUT, "a reader waits to write");
	Equal(other.Call(OtherThreadOnRwlock::ReadAndUnlock), OK, "others still read");
	Equal(PthreadRwlockUnlock(&lock), OK, "the reader unlocks");
	Equal(PthreadRwlockTrywrlock(&lock), OK, "and it is free again");
}

void RwlockCodesOff() {
	PthreadRwlock lock = nullptr;
	Equal(PthreadRwlockWrlock(&lock), OK, "write");
	Equal(PthreadRwlockTrywrlock(&lock), KERNEL_ERROR_EDEADLK, "trywrlock, as before");
	Equal(PthreadRwlockTimedwrlock(&lock, 1000), KERNEL_ERROR_EDEADLK, "timedwrlock, as before");
	Equal(PthreadRwlockTryrdlock(&lock), OK, "tryrdlock, as before");
}

// A mutex tried again by its holder (obSCEne, PS5 12.40, MIT; xXPBSXx, 11.60, AnyPS5 PR 32958).
void AdaptiveTrylock() {
	const bool       on   = std::getenv("KYTY_KERNEL_CONSOLE_RULES") == nullptr;
	PthreadMutexattr attr = nullptr;
	Equal(PthreadMutexattrInit(&attr), OK, "init");
	for (int type = 1; type <= 4; type++) {
		if (type == 2) {
			continue;
		}
		PthreadMutex mutex = nullptr;
		Equal(PthreadMutexattrSettype(&attr, type), OK, "type");
		Equal(PthreadMutexInit(&mutex, &attr, "m"), OK, "init");
		Equal(PthreadMutexTrylock(&mutex), OK, "take it");
		Equal(PthreadMutexTrylock(&mutex), type == 4 && on ? KERNEL_ERROR_EINVAL : KERNEL_ERROR_EBUSY, "try it again");
		Equal(PthreadMutexUnlock(&mutex), OK, "unlock");
	}
}

// A static mutex of the adaptive kind stays of that kind when it is destroyed before its first use.
void AdaptiveStaticKept() {
	auto mutex = reinterpret_cast<PthreadMutex>(uintptr_t {1});
	Equal(PthreadMutexDestroy(&mutex), OK, "destroy it unused");
	Equal(PthreadMutexLock(&mutex), OK, "use it");
	Equal(PthreadMutexTrylock(&mutex), KERNEL_ERROR_EINVAL, "the adaptive kind's answer to its holder");
	Equal(PthreadMutexUnlock(&mutex), OK, "unlock");
}

// User events come in the order they were triggered, one still set goes behind the others (PS5 13.59, AnyPS5's notes).
void UserEventOrder() {
	EventQueue::KernelEqueue queue = 0;
	Equal(EventQueue::KernelCreateEqueue(&queue, "order"), OK, "create");
	for (int id: {1, 2, 3}) {
		Equal(EventQueue::KernelAddUserEvent(queue, id), OK, "add");
	}
	EventQueue::KernelEvent events[4] {};
	KernelUseconds          none = 0;
	int                     out  = 0;
	const auto              take = [&](int num, std::vector<uintptr_t> want, const char* text) {
		Equal(EventQueue::KernelWaitEqueue(queue, events, num, &out, &none), OK, text);
		Check(out == static_cast<int>(want.size()), text);
		for (int i = 0; i < out; i++) {
			if (events[i].ident != want[static_cast<size_t>(i)]) {
				Fail(text, static_cast<long long>(events[i].ident));
			}
		}
	};
	for (int id: {2, 1, 3}) {
		Equal(EventQueue::KernelTriggerUserEvent(queue, id, nullptr), OK, "trigger");
	}
	take(4, {2, 1, 3}, "the order of the triggers");
	take(4, {2, 1, 3}, "the same at the next wait");
	for (int id: {1, 1, 3, 2}) {
		Equal(EventQueue::KernelTriggerUserEvent(queue, id, nullptr), OK, "trigger what is set already");
	}
	take(4, {2, 1, 3}, "a second trigger moves nothing");
	take(1, {2}, "one at a time");
	take(1, {1}, "one at a time");
	take(4, {3, 2, 1}, "the reported ones went behind");
}

// A batch map that gives memory a type (operation 4): direct memory takes it, flexible memory is refused and keeps its protection (a PS5 Pro
// 11.60, our own probe). Off: flexible memory takes the protection.
void BatchRetype() {
	const char* rules  = std::getenv("KYTY_KERNEL_CONSOLE_RULES");
	const bool  on     = rules == nullptr || rules[0] != '0';
	void*       memory = nullptr;
	Equal(Memory::KernelMapNamedFlexibleMemory(&memory, 0x4000, 3, 0, "m"), OK, "map flexible memory");
	Memory::KernelBatchMapEntry entry {memory, 0, 0x4000, 1, 3, 0, 4};
	int                         done = -1;
	Equal(Memory::KernelBatchMap2(&entry, 1, &done, 0), on ? KERNEL_ERROR_EOPNOTSUPP : OK, "type and protection");
	Equal(done, on ? 0 : 1, "entries done");
	int protection = -1;
	Equal(Memory::KernelQueryMemoryProtection(memory, nullptr, nullptr, &protection), OK, "query");
	Equal(protection, on ? 3 : 1, "its protection");
}

// ---- Plain codes ----

// -1 is no descriptor: EBADF (close and read: obSCEne, PS5 12.40, MIT; the others: FreeBSD 11, read(2), write(2), stat(2)). Closing 0 to 2
// is EPERM (orezraey, PS5 13.60, AnyPS5 PR 10136).
void BadDescriptors() {
	char                 buffer[16] {};
	FileSystem::FileStat st {};
	Equal(FileSystem::KernelClose(-1), KERNEL_ERROR_EBADF, "close");
	Equal(static_cast<int>(FileSystem::KernelRead(-1, buffer, sizeof(buffer))), KERNEL_ERROR_EBADF, "read");
	Equal(static_cast<int>(FileSystem::KernelPread(-1, buffer, sizeof(buffer), 0)), KERNEL_ERROR_EBADF, "pread");
	Equal(static_cast<int>(FileSystem::KernelPwrite(-1, buffer, sizeof(buffer), 0)), KERNEL_ERROR_EBADF, "pwrite");
	Equal(FileSystem::KernelFstat(-1, &st), KERNEL_ERROR_EBADF, "fstat");
	Equal(FileSystem::KernelClose(1), KERNEL_ERROR_EPERM, "the standard ones stay as they are");
}

// The error of an event is its fflags; flags and data say nothing (PS5 13.40, AnyPS5 PR 7965).
void EventError() {
	struct {
		uint16_t flags;
		uint32_t fflags;
		intptr_t data;
		uint32_t want;
	} const cases[] = {{0x4000, 0, 22, 0},          {0x4000, 0, -1, 0},         {0, 0, 0, 0},
	                   {0x4000, 5, 0, 0x80020005},  {0x4000, 5, 22, 0x80020005}, {0, 7, 22, 0x80020007},
	                   {0x8000, 3, 9, 0x80020003}};
	for (const auto& c: cases) {
		EventQueue::KernelEvent event {};
		event.filter = EventQueue::KERNEL_EVFILT_USER;
		event.flags  = c.flags;
		event.fflags = c.fflags;
		event.data   = c.data;
		Equal(EventQueue::KernelGetEventError(&event), static_cast<int>(c.want), "the event's error");
	}
	// Kyty counts occurrences in the fflags of these two; a console's hold 0, so there is no error to report.
	for (const int16_t filter: {EventQueue::KERNEL_EVFILT_VIDEO_OUT, EventQueue::KERNEL_EVFILT_GRAPHICS}) {
		EventQueue::KernelEvent event {};
		event.filter = filter;
		event.fflags = 1;
		Equal(EventQueue::KernelGetEventError(&event), 0, "a flip or an interrupt is no error");
	}
}

// _umtx_op's wait is over with 0 when the value already differs, its wake answers 0.
void UmtxDiffers() {
	const auto umtx = Export<int(KYTY_SYSV_ABI*)(volatile void*, int, uint64_t, void*, const void*)>("04AjkP0jO9U");
	uint64_t   word = 5;
	const KernelTimespec none {0, 0};
	Equal(umtx(&word, 2, 4, nullptr, nullptr), 0, "wait for another value");
	Equal(umtx(&word, 2, 4, nullptr, &none), 0, "the same with a timeout");
	Equal(umtx(&word, 2, 5, nullptr, &none), -1, "the value it has times out");
	Equal(umtx(&word, 3, 1, nullptr, nullptr), 0, "wake nobody");
	Equal(umtx(nullptr, 3, 1, nullptr, nullptr), 0, "wake on a null address");
	Equal(umtx(nullptr, 2, 0, nullptr, nullptr), -1, "wait on a null address");
}

// _umtx_op's wake answers 0 whatever it woke; a count of 0 or less wakes one, as FreeBSD's loop does.
void UmtxWakeCounts() {
	const auto               umtx = Export<int(KYTY_SYSV_ABI*)(volatile void*, int, uint64_t, void*, const void*)>("04AjkP0jO9U");
	uint64_t                 word = 5;
	std::atomic<int>         returned {0};
	std::vector<std::thread> waiters;
	for (int i = 0; i < 5; i++) {
		waiters.emplace_back([&] {
			Equal(umtx(&word, 2, 5, nullptr, nullptr), 0, "woken");
			returned++;
		});
	}
	Settle();
	Settle();
	int expected = 0;
	for (const int32_t count: {0, -1, 1, 2}) {
		expected += count > 1 ? count : 1;
		Equal(umtx(&word, 3, static_cast<uint64_t>(static_cast<int64_t>(count)), nullptr, nullptr), 0, "wake");
		while (returned.load() < expected) {
			std::this_thread::yield();
		}
		Settle();
		Equal(returned.load(), expected, "as many as the count, at least one");
	}
	for (auto& waiter: waiters) {
		waiter.join();
	}
}

struct Case {
	const char* name;
	void (*run)();
	const char* env; // "NAME=1" or null
};

const Case kCases[] = {
    {"sema_deleted", SemaDeleted, nullptr},
    {"sema_deleted_fastpath", SemaDeleted, "KYTY_SYNC_FASTPATH=1"},
    {"flag_deleted", FlagDeleted, nullptr},
    {"flag_deleted_fastpath", FlagDeleted, "KYTY_SYNC_FASTPATH=1"},
    {"handle_kinds", HandleKinds, nullptr},
    {"handle_reuse", HandleReuse, nullptr},
    {"sema_signal_against_delete", SemaSignalAgainstDelete, nullptr},
    {"sema_signal_against_delete_fastpath", SemaSignalAgainstDelete, "KYTY_SYNC_FASTPATH=1"},
    {"flag_set_against_delete", FlagSetAgainstDelete, nullptr},
    {"flag_set_against_delete_fastpath", FlagSetAgainstDelete, "KYTY_SYNC_FASTPATH=1"},
    {"handle_churn", HandleChurn, nullptr},
    {"handle_churn_fastpath", HandleChurn, "KYTY_SYNC_FASTPATH=1"},
    {"zone_both_seasons", ZoneBothSeasons, nullptr},
    {"zone_change_hours", ZoneChangeHours, nullptr},
    {"zone_south", ZoneSouthAndNone, nullptr},
    {"zone_without_daylight", ZoneWithoutDaylight, nullptr},
    {"zone_now", ZoneNow, nullptr},
    {"wait_left_by_exit", WaitLeftByExit, nullptr},
    {"umtx_differs", UmtxDiffers, nullptr},
    {"umtx_wake_counts", UmtxWakeCounts, nullptr},
    {"clock_reads", ClockReads, nullptr},
    {"clock_reads_guest_tsc", ClockReads, "KYTY_TEST_GUEST_TSC=1"},
    {"title_clock", TitleClockAgainstTheHosts, nullptr},
    {"title_clock_guest_tsc", TitleClockAgainstTheHosts, "KYTY_TEST_GUEST_TSC=1"},
    {"cond_unused_destroy", CondUnusedDestroy, nullptr},
    {"rwlock_first_use_trywrlock", RwlockFirstUseTrywrlock, nullptr},
    {"mutexattr_bad", MutexattrBad, nullptr},
    {"attr_bad", AttrBad, nullptr},
    {"other_attrs_uninitialized", OtherAttrsUninitialized, nullptr},
    {"cancel_state_bad", CancelStateBad, nullptr},
    {"adaptive_static_unused_destroy", AdaptiveStaticUnusedDestroy, nullptr},
    {"sema_signal_counts", SemaSignalCounts, nullptr},
    {"sema_signal_counts_fastpath", SemaSignalCounts, "KYTY_SYNC_FASTPATH=1"},
    {"bad_descriptors", BadDescriptors, nullptr},
    {"event_error", EventError, nullptr},
    {"cond_broadcast_then_destroy", CondBroadcastThenDestroy, nullptr},
    {"mutex_unlock_then_destroy", MutexUnlockThenDestroy, nullptr},
    {"mutex_unlock_then_destroy_fast", MutexUnlockThenDestroy, "KYTY_GUEST_MUTEX_FAST=1"},
    {"destroyed_through_a_copy", DestroyedThroughACopy, nullptr},
    {"destroyed_by_two_threads", DestroyedByTwoThreads, nullptr},
    {"rules_off_sema_queue_head", SemaQueueHeadOff, "KYTY_KERNEL_CONSOLE_RULES=0"},
    {"rules_off_destroyed_locks", DestroyedLocksOff, "KYTY_KERNEL_CONSOLE_RULES=0"},
    {"rules_off_rwlock_codes", RwlockCodesOff, "KYTY_KERNEL_CONSOLE_RULES=0"},
    {"rules_off_adaptive_trylock", AdaptiveTrylock, "KYTY_KERNEL_CONSOLE_RULES=0"},
    {"rules_off_batch_retype", BatchRetype, "KYTY_KERNEL_CONSOLE_RULES=0"},
    {"rules_off_unused_mutex", PlainStaticUnusedDestroy, "KYTY_KERNEL_CONSOLE_RULES=0"},
    {"rules_unused_mutex", PlainStaticUnusedDestroy, nullptr},
    {"rules_batch_retype", BatchRetype, nullptr},
    {"rules_sema_queue_head", SemaQueueHead, nullptr},
    {"rules_sema_queue_head_timeout", SemaQueueHeadTimeout, nullptr},
    {"rules_destroyed_locks", DestroyedLocks, nullptr},
    {"rules_rwlock_try_by_holder", RwlockTryByHolder, nullptr},
    {"rules_rwlock_timed_by_writer", RwlockTimedByWriter, nullptr},
    {"rules_adaptive_static_kept", AdaptiveStaticKept, nullptr},
    {"rules_adaptive_trylock", AdaptiveTrylock, nullptr},
    {"rules_user_event_order", UserEventOrder, nullptr},
};

// The alarm of a case: 30 seconds without a round, or the end of the time that all of them have.
time_t g_end = 0;
void   OnAlarm(int) {
	static int seen = 0;
	const int  now  = g_rounds.load(std::memory_order_relaxed);
	timespec   at {};
	clock_gettime(CLOCK_MONOTONIC, &at);
	if (now == seen || at.tv_sec >= g_end) {
		(void)signal(SIGALRM, SIG_DFL);
		(void)raise(SIGALRM);
		return;
	}
	seen = now;
	alarm(static_cast<unsigned>(std::min<time_t>(30, g_end - at.tv_sec)));
}

int RunChild(const Case& c) {
	Common::InitializeThreads();
	Common::Subsystems subsystems;
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction  = Config::LogDirection::Silent;
	options.guest_tsc_enabled = std::getenv("KYTY_TEST_GUEST_TSC") != nullptr;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();
	subsystems.Initialize<PthreadLifecycle>();
	subsystems.Initialize<Memory::Lifecycle>();
	PthreadInitSelfForMainThread();
	c.run();
	std::fflush(stdout);
	std::_Exit(0);
}

} // namespace

int main(int argc, char** argv) {
	const auto start  = std::chrono::steady_clock::now();
	int        failed = 0, ran = 0;
	for (const auto& c: kCases) {
		if (argc > 1 && std::strstr(c.name, argv[1]) == nullptr) {
			continue;
		}
		ran++;
		std::fflush(stdout);
		// A case that hangs costs 30 seconds (one of the races up to 60, if it has done some rounds), all of them together four minutes.
		const auto left = 240 - std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count();
		if (left < 1) {
			failed++;
			std::printf("FAILED  %s (not run: the time is up)\n", c.name);
			continue;
		}
		const pid_t child = fork();
		if (child == 0) {
			timespec now {};
			clock_gettime(CLOCK_MONOTONIC, &now);
			g_end = now.tv_sec + left;
			(void)signal(SIGALRM, OnAlarm);
			alarm(left < 30 ? static_cast<unsigned>(left) : 30u);
			if (c.env != nullptr) {
				putenv(const_cast<char*>(c.env));
			}
			return RunChild(c);
		}
		int status = 0;
		if (child < 0 || waitpid(child, &status, 0) != child) {
			std::perror("KernelConsoleRulesTests: fork");
			return 1;
		}
		const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
		failed += ok ? 0 : 1;
		if (ok) {
			std::printf("ok      %s\n", c.name);
		} else if (WIFSIGNALED(status)) {
			std::printf("FAILED  %s (signal %d)\n", c.name, WTERMSIG(status));
		} else {
			std::printf("FAILED  %s (exit %d)\n", c.name, WEXITSTATUS(status));
		}
	}
	std::printf("KernelConsoleRulesTests: %d of %d ok\n", ran - failed, ran);
	return failed == 0 ? 0 : 1;
}
