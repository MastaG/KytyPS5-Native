#include "kernel/eventFlag.h"
#include "libs/errno.h"

#include <atomic>
#include <fstream>
#include <latch>
#include <string>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

// Build a separate instance with scheduling points, leaving the normal hot paths uninstrumented.
namespace Libs::LibKernel::EventFlag::Interleaving {
std::latch empty {1}, queued {2}, publish {1}, published {1};
thread_local bool clearing = false;

void SawNoWaiters() {
	empty.count_down();
	publish.wait();
}
void Registered() { queued.count_down(); }
void BeforeValidation() {
	if (clearing) {
		clearing = false; // only the first attempt
		publish.count_down();
		published.wait();
	}
}
void Published() { published.count_down(); }
} // namespace Libs::LibKernel::EventFlag::Interleaving

#define KYTY_EVENT_FLAG_INTERLEAVING
#include "kernel/eventFlag.cpp"
#undef KYTY_EVENT_FLAG_INTERLEAVING

namespace {

namespace EventFlag = Libs::LibKernel::EventFlag;
using Libs::LibKernel::KERNEL_ERROR_EACCES;
using Libs::LibKernel::KERNEL_ERROR_ECANCELED;
using Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT;

constexpr uint32_t kMultiThread = 0x20;
constexpr uint32_t kAnd         = 0x01;
constexpr uint32_t kOr          = 0x02;
constexpr uint32_t kClearAll    = 0x10;
constexpr uint32_t kClearBits   = 0x20;

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "EventFlagTests: failed: %s\n", text);
		std::abort();
	}
}

EventFlag::KernelEventFlag Make(uint64_t bits) {
	EventFlag::KernelEventFlag ef = EventFlag::KERNEL_EVENT_FLAG_INVALID;
	Check(EventFlag::KernelCreateEventFlag(&ef, "test", kMultiThread, bits, nullptr) == OK, "create a flag");
	return ef;
}

void Settle() {
	std::this_thread::sleep_for(std::chrono::milliseconds(30));
}

// Set sees no waiters, then publishes after Clear has selected nobody from a snapshot of zero.
void TestClearSettlesConcurrentSet() {
	namespace Race = EventFlag::Interleaving;
	EventFlag::KernelEventFlag ef {};
	Check(Race::KernelCreateEventFlag(&ef, "clear-race", kMultiThread, 0, nullptr) == OK, "create race flag");
	std::thread setter([&] { Check(Race::KernelSetEventFlag(ef, 7) == OK, "concurrent set"); });
	Race::empty.wait();
	std::atomic<int> received {0};
	auto wait = [&] {
		uint64_t got = 0;
		const int ret = Race::KernelWaitEventFlag(ef, 1, kOr | kClearBits, &got, nullptr);
		if (ret == OK) {
			Check(got == 7, "waiter sees the set before the clear mask");
			received++;
		} else {
			Check(ret == KERNEL_ERROR_EACCES, "other waiter stays queued until deletion");
		}
	};
	std::thread first(wait), second(wait);
	Race::queued.wait();
	Race::clearing = true;
	Check(Race::KernelClearEventFlag(ef, 2) == OK, "clear all but bit 1");
	setter.join();
	uint64_t left = 0;
	Check(Race::KernelPollEventFlag(ef, 2, kAnd, &left) == OK && left == 2, "only the masked bit remains");
	Check(Race::KernelClearEventFlag(ef, 0) == OK, "zero mask clears all bits");
	Check(Race::KernelPollEventFlag(ef, 2, kAnd, &left) == Libs::LibKernel::KERNEL_ERROR_EBUSY && left == 0, "zero mask keeps nothing");
	Check(Race::KernelDeleteEventFlag(ef) == OK, "delete race flag");
	first.join();
	second.join();
	Check(received == 1, "exactly one clearing waiter receives the concurrent set");
}

// Eight threads, each waiting for its own bit and clearing it: each is released once, by its own bit, with it set.
void TestEachWaiterItsOwnBit() {
	auto                  ef = Make(0);
	std::atomic<int>      done {0};
	std::vector<uint64_t> got(8, 0);
	std::vector<std::thread> threads;
	for (int i = 0; i < 8; i++) {
		threads.emplace_back([&, i] {
			uint64_t result = 0;
			Check(EventFlag::KernelWaitEventFlag(ef, 1ull << i, kOr | kClearBits, &result, nullptr) == OK, "own bit wait");
			got[i] = result;
			done++;
		});
	}
	Settle();
	for (int i = 0; i < 8; i++) {
		Check(EventFlag::KernelSetEventFlag(ef, 1ull << i) == OK, "set one bit");
		Settle();
		Check(done.load() == i + 1, "only the waiter of that bit is released");
	}
	for (auto& t: threads) {
		t.join();
	}
	for (int i = 0; i < 8; i++) {
		Check((got[i] & (1ull << i)) != 0, "a waiter's result holds its bit");
	}
	uint64_t left = 0;
	Check(EventFlag::KernelPollEventFlag(ef, ~0ull, kOr, &left) != OK && left == 0, "every bit cleared by its waiter");
	EventFlag::KernelDeleteEventFlag(ef);
}

// One Set releases forty waiters, more than its list of wakes holds in place, round after round (superkeka,
// KytyPS5-Native a57cce471).
void TestOneSetReleasesMany() {
	constexpr int            waiters = 40, rounds = 200;
	auto                     go = Make(0), done = Make(0);
	std::atomic<int>         left {0};
	std::vector<std::thread> threads;
	for (int i = 0; i < waiters; i++) {
		threads.emplace_back([&] {
			for (int r = 0; r < rounds; r++) {
				Check(EventFlag::KernelWaitEventFlag(go, 1ull << (r % 2), kOr, nullptr, nullptr) == OK, "gang wait");
				if (left.fetch_sub(1) == 1) {
					EventFlag::KernelSetEventFlag(done, 1);
				}
			}
		});
	}
	for (int r = 0; r < rounds; r++) {
		left = waiters;
		EventFlag::KernelClearEventFlag(go, 0);
		EventFlag::KernelSetEventFlag(go, 1ull << (r % 2));
		uint32_t micros = 5'000'000;
		Check(EventFlag::KernelWaitEventFlag(done, 1, kOr | kClearBits, nullptr, &micros) == OK, "every waiter is released");
	}
	for (auto& t: threads) {
		t.join();
	}
	EventFlag::KernelDeleteEventFlag(go);
	EventFlag::KernelDeleteEventFlag(done);
}

// A Cancel, then a Delete, each releases forty waiters at once (ReleaseAll, more wakes than are held in place).
void TestCancelAndDeleteReleaseMany() {
	constexpr int            waiters = 40;
	auto                     ef      = Make(0);
	std::atomic<int>         canceled {0};
	std::atomic<int>         started {0};
	std::vector<std::thread> threads;
	for (int i = 0; i < waiters; i++) {
		threads.emplace_back([&] {
			started++;
			if (EventFlag::KernelWaitEventFlag(ef, 1, kOr, nullptr, nullptr) == KERNEL_ERROR_ECANCELED) {
				canceled++;
			}
		});
	}
	while (started.load() < waiters) {
		std::this_thread::yield();
	}
	Settle();
	Settle();
	Settle();
	int waiting = 0;
	Check(EventFlag::KernelCancelEventFlag(ef, 0, &waiting) == OK && waiting == waiters, "cancel counts forty waiters");
	for (auto& t: threads) {
		t.join();
	}
	threads.clear();
	Check(canceled.load() == waiters, "cancel releases forty waiters");

	std::atomic<int> deleted {0};
	started = 0;
	for (int i = 0; i < waiters; i++) {
		threads.emplace_back([&] {
			started++;
			if (EventFlag::KernelWaitEventFlag(ef, 1, kOr, nullptr, nullptr) == KERNEL_ERROR_EACCES) {
				deleted++;
			}
		});
	}
	while (started.load() < waiters) {
		std::this_thread::yield();
	}
	Settle();
	Settle();
	Settle();
	EventFlag::KernelDeleteEventFlag(ef);
	for (auto& t: threads) {
		t.join();
	}
	Check(deleted.load() == waiters, "delete releases forty waiters");
}

// Two threads wait for one bit that clears on release: one Set releases one of them, the next Set the other.
void TestClearOnReleaseHandsOff() {
	auto             ef = Make(0);
	std::atomic<int> done {0};
	auto             wait = [&] {
		Check(EventFlag::KernelWaitEventFlag(ef, 1, kOr | kClearAll, nullptr, nullptr) == OK, "hand-off wait");
		done++;
	};
	std::thread a(wait), b(wait);
	Settle();
	Check(EventFlag::KernelSetEventFlag(ef, 1) == OK, "first set");
	Settle();
	Check(done.load() == 1, "one set releases one waiter of a clearing flag");
	Check(EventFlag::KernelSetEventFlag(ef, 1) == OK, "second set");
	a.join();
	b.join();
	Check(done.load() == 2, "the second set releases the other");
	EventFlag::KernelDeleteEventFlag(ef);
}

// An And wait is released only when all its bits are there; its result has both.
void TestAndWaitsForAll() {
	auto             ef = Make(0);
	std::atomic<int> done {0};
	uint64_t         result = 0;
	std::thread      t([&] {
        Check(EventFlag::KernelWaitEventFlag(ef, 3, kAnd, &result, nullptr) == OK, "and wait");
        done++;
    });
	Settle();
	EventFlag::KernelSetEventFlag(ef, 1);
	Settle();
	Check(done.load() == 0, "one of two bits does not release an And wait");
	EventFlag::KernelSetEventFlag(ef, 2);
	t.join();
	Check(result == 3, "the And wait sees both bits");
	EventFlag::KernelDeleteEventFlag(ef);
}

// A timed wait times out; a cancel releases every waiter with ECANCELED and says how many there were.
void TestTimeoutAndCancel() {
	auto     ef     = Make(0);
	uint32_t micros = 20000;
	Check(EventFlag::KernelWaitEventFlag(ef, 1, kOr, nullptr, &micros) == KERNEL_ERROR_ETIMEDOUT && micros == 0, "a timed wait times out");
	std::atomic<int> canceled {0};
	std::vector<std::thread> threads;
	for (int i = 0; i < 3; i++) {
		threads.emplace_back([&, i] {
			if (EventFlag::KernelWaitEventFlag(ef, 1ull << i, kOr, nullptr, nullptr) == KERNEL_ERROR_ECANCELED) {
				canceled++;
			}
		});
	}
	Settle();
	int waiting = 0;
	Check(EventFlag::KernelCancelEventFlag(ef, 0, &waiting) == OK && waiting == 3, "cancel counts the waiters");
	for (auto& t: threads) {
		t.join();
	}
	Check(canceled.load() == 3, "cancel releases every waiter");
	EventFlag::KernelDeleteEventFlag(ef);
}

// Times thread `tid` of this process went to sleep and was woken (Linux).
long Switches(pid_t tid) {
	std::ifstream in("/proc/self/task/" + std::to_string(tid) + "/status");
	std::string   line;
	while (std::getline(in, line)) {
		if (line.rfind("voluntary_ctxt_switches:", 0) == 0) {
			return std::stol(line.substr(24));
		}
	}
	return -1;
}

// A thread waiting for bit 63 is not woken by 2,000 sets of bit 0 that no one waits for. Woken on every set, eight
// such waiters took about six hardware threads of the BC-250 in a title's job system.
void TestOthersBitsDoNotWake() {
	auto               ef = Make(0);
	std::atomic<pid_t> tid {0};
	std::thread        t([&] {
        tid = gettid();
        Check(EventFlag::KernelWaitEventFlag(ef, 1ull << 63, kOr, nullptr, nullptr) == OK, "bit 63 wait");
    });
	Settle();
	const long before = Switches(tid);
	for (int i = 0; i < 2000; i++) {
		EventFlag::KernelSetEventFlag(ef, 1);
		EventFlag::KernelClearEventFlag(ef, ~1ull);
	}
	const long after = Switches(tid);
	std::printf("EventFlagTests: a waiter for another bit woke %ld times in 2,000 sets\n", after - before);
	Check(before >= 0 && after - before < 100, "sets of bits no one waits for do not wake a waiter");
	EventFlag::KernelSetEventFlag(ef, 1ull << 63);
	t.join();
	EventFlag::KernelDeleteEventFlag(ef);
}

// A timed wait that a Set releases returns OK with the time it had left.
void TestTimedWaitReleased() {
	auto        ef     = Make(0);
	uint32_t    micros = 2000000;
	int         ret    = -1;
	std::thread t([&] { ret = EventFlag::KernelWaitEventFlag(ef, 4, kOr | kClearBits, nullptr, &micros); });
	Settle();
	EventFlag::KernelSetEventFlag(ef, 4);
	t.join();
	Check(ret == OK, "a released timed wait returns OK");
	Check(micros > 0 && micros < 2000000, "a released timed wait has time left");
	EventFlag::KernelDeleteEventFlag(ef);
}

// Deleting a flag releases its waiters with EACCES.
void TestDeleteReleasesWaiters() {
	auto             ef = Make(0);
	std::atomic<int> deleted {0};
	std::vector<std::thread> threads;
	for (int i = 0; i < 3; i++) {
		threads.emplace_back([&] {
			if (EventFlag::KernelWaitEventFlag(ef, 1, kOr, nullptr, nullptr) == KERNEL_ERROR_EACCES) {
				deleted++;
			}
		});
	}
	Settle();
	EventFlag::KernelDeleteEventFlag(ef);
	for (auto& t: threads) {
		t.join();
	}
	Check(deleted.load() == 3, "delete releases every waiter");
}

double Seconds(std::chrono::steady_clock::time_point start) {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// Two threads pass a token back and forth 20,000 times: no hand-off is lost or waits out a poll slice.
void TestPingPong() {
	auto             ef = Make(0);
	constexpr int    rounds = 20000;
	const auto       start  = std::chrono::steady_clock::now();
	std::thread      t([&] {
        for (int i = 0; i < rounds; i++) {
            Check(EventFlag::KernelWaitEventFlag(ef, 1, kOr | kClearBits, nullptr, nullptr) == OK, "ping wait");
            EventFlag::KernelSetEventFlag(ef, 2);
        }
    });
	for (int i = 0; i < rounds; i++) {
		EventFlag::KernelSetEventFlag(ef, 1);
		Check(EventFlag::KernelWaitEventFlag(ef, 2, kOr | kClearBits, nullptr, nullptr) == OK, "pong wait");
	}
	t.join();
	const double s = Seconds(start);
	std::printf("EventFlagTests: %d round trips in %.3f s\n", rounds, s);
	Check(s < 5.0, "round trips do not wait out poll slices");
	EventFlag::KernelDeleteEventFlag(ef);
}

// A job system's fork and join: eight workers each wait for their own bit and clear it, do a little, and set their
// done bit; the main thread sets all eight and waits for all eight done bits, 5,000 times.
void TestForkJoin() {
	auto             jobs = Make(0);
	auto             done = Make(0);
	constexpr int    workers = 8;
	constexpr int    rounds  = 5000;
	std::atomic<int> work {0};
	std::vector<std::thread> threads;
	for (int w = 0; w < workers; w++) {
		threads.emplace_back([&, w] {
			for (int i = 0; i < rounds; i++) {
				uint64_t result = 0;
				Check(EventFlag::KernelWaitEventFlag(jobs, 1ull << w, kOr | kClearBits, &result, nullptr) == OK, "job wait");
				Check((result & (1ull << w)) != 0, "a job wait's result holds its bit");
				work.fetch_add(1, std::memory_order_relaxed);
				EventFlag::KernelSetEventFlag(done, 1ull << w);
			}
		});
	}
	const auto     start = std::chrono::steady_clock::now();
	const uint64_t all   = (1ull << workers) - 1;
	for (int i = 0; i < rounds; i++) {
		EventFlag::KernelSetEventFlag(jobs, all);
		uint64_t result = 0;
		Check(EventFlag::KernelWaitEventFlag(done, all, kAnd | kClearAll, &result, nullptr) == OK, "join wait");
		Check(result == all, "the join sees every done bit");
		Check(work.load() == (i + 1) * workers, "every worker ran once per round");
	}
	for (auto& t: threads) {
		t.join();
	}
	const double s = Seconds(start);
	std::printf("EventFlagTests: %d fork-joins of %d workers in %.3f s\n", rounds, workers, s);
	Check(s < 20.0, "fork-joins do not wait out poll slices");
	EventFlag::KernelDeleteEventFlag(jobs);
	EventFlag::KernelDeleteEventFlag(done);
}

// Many threads set and wait with clears at once: each Set of a bit is taken by exactly one waiter.
void TestNoBitLostOrDoubled() {
	auto             ef = Make(0);
	constexpr int    producers = 4;
	constexpr int    consumers = 4;
	constexpr int    each      = 20000;
	std::atomic<int> taken {0};
	std::atomic<int> outstanding {0};
	std::vector<std::thread> threads;
	for (int c = 0; c < consumers; c++) {
		threads.emplace_back([&] {
			for (;;) {
				uint32_t micros = 200000;
				const int ret   = EventFlag::KernelWaitEventFlag(ef, 1, kOr | kClearAll, nullptr, &micros);
				if (ret == KERNEL_ERROR_ETIMEDOUT) {
					return;
				}
				Check(ret == OK, "consumer wait");
				taken++;
				outstanding--;
			}
		});
	}
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
	for (int p = 0; p < producers; p++) {
		threads.emplace_back([&] {
			for (int i = 0; i < each; i++) {
				// One bit at a time: set it again only once it was taken.
				while (outstanding.load() != 0) {
					if (std::chrono::steady_clock::now() > deadline) {
						return;
					}
					std::this_thread::yield();
				}
				int expected = 0;
				if (outstanding.compare_exchange_strong(expected, 1)) {
					EventFlag::KernelSetEventFlag(ef, 1);
				} else {
					i--;
				}
			}
		});
	}
	for (auto& t: threads) {
		t.join();
	}
	std::printf("EventFlagTests: %d bits set, %d taken\n", producers * each, taken.load());
	Check(taken.load() == producers * each, "each set bit is taken once");
	EventFlag::KernelDeleteEventFlag(ef);
}

// The shared bit (0x100) is taken and changes nothing else; other unknown bits are still refused.
void TestSharedAttribute() {
	using Libs::LibKernel::KERNEL_ERROR_EINVAL;
	for (uint32_t attr: {0x100u, 0x101u, 0x102u, 0x110u, 0x120u, 0x121u}) {
		EventFlag::KernelEventFlag ef = EventFlag::KERNEL_EVENT_FLAG_INVALID;
		Check(EventFlag::KernelCreateEventFlag(&ef, "shared", attr, 1, nullptr) == OK, "create a shared flag");
		Check(EventFlag::KernelPollEventFlag(ef, 1, kOr, nullptr) == OK, "a shared flag holds its bits");
		Check(EventFlag::KernelDeleteEventFlag(ef) == OK, "delete a shared flag");
	}
	for (uint32_t attr: {0x200u, 0x300u, 0x103u, 0x130u, 0x140u}) {
		EventFlag::KernelEventFlag ef = EventFlag::KERNEL_EVENT_FLAG_INVALID;
		Check(EventFlag::KernelCreateEventFlag(&ef, "odd", attr, 0, nullptr) == KERNEL_ERROR_EINVAL, "refuse an unknown attribute");
	}
}

} // namespace

int main(int argc, char** argv) {
	alarm(60); // a lost wake ends the test, not the build's patience
	TestClearSettlesConcurrentSet();
	TestSharedAttribute();
	TestOthersBitsDoNotWake();
	TestEachWaiterItsOwnBit();
	TestOneSetReleasesMany();
	TestCancelAndDeleteReleaseMany();
	TestClearOnReleaseHandsOff();
	TestAndWaitsForAll();
	TestTimeoutAndCancel();
	TestTimedWaitReleased();
	TestDeleteReleasesWaiters();
	TestPingPong();
	TestForkJoin();
	TestNoBitLostOrDoubled();
	// Once more with the released waiters woken outside the flag's lock by Set (KYTY_EVENT_FLAG_WAKE_UNLOCKED), then
	// by every call that releases them (KYTY_WAIT_WAKE_AFTER_LOCK, the first without the second). Each switch is
	// read at its first use, so each run is a fresh image.
	if (argc > 0 && std::getenv("KYTY_WAIT_WAKE_AFTER_LOCK") == nullptr) {
		if (std::getenv("KYTY_EVENT_FLAG_WAKE_UNLOCKED") == nullptr) {
			std::printf("EventFlagTests: passed, again with KYTY_EVENT_FLAG_WAKE_UNLOCKED=1\n");
			setenv("KYTY_EVENT_FLAG_WAKE_UNLOCKED", "1", 1);
		} else {
			std::printf("EventFlagTests: passed, again with KYTY_WAIT_WAKE_AFTER_LOCK=1\n");
			unsetenv("KYTY_EVENT_FLAG_WAKE_UNLOCKED");
			setenv("KYTY_WAIT_WAKE_AFTER_LOCK", "1", 1);
		}
		std::fflush(stdout);
		execv("/proc/self/exe", argv);
		std::perror("execv");
		return 1;
	}
	std::printf("EventFlagTests: all passed\n");
	return 0;
}
