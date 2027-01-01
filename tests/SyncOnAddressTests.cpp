#include "kernel/syncOnAddress.h"

#include "libs/errno.h"

#include <atomic>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <semaphore>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <csignal>
#include <ctime>
#include <sys/syscall.h>
#include <unistd.h>
#endif

// Stop each wait between registration and its second read, outside the queue lock.
namespace Libs::LibKernel::SyncOnAddress::Interleaving {
std::binary_semaphore queued{0};
thread_local std::binary_semaphore *resume = nullptr;
void Registered(const auto &slot) {
  queued.release();
  if (resume != nullptr) {
    resume->acquire();
    if (!slot.Released()) {
      std::fprintf(stderr, "SyncOnAddressTests: original waiter did not receive the wake\n");
      std::abort();
    }
  }
}
} // namespace Libs::LibKernel::SyncOnAddress::Interleaving

#define KYTY_ADDRESS_INTERLEAVING
#include "kernel/syncOnAddress.cpp"
#undef KYTY_ADDRESS_INTERLEAVING

namespace {

using Libs::LibKernel::SyncOnAddress::Wait32;
using Libs::LibKernel::SyncOnAddress::Wait64;
using Libs::LibKernel::SyncOnAddress::Wake;

std::atomic<int> g_signal_poll_count{0};

// What has been done so far: each check, and now and then the rounds of a race. The alarm looks at it.
std::atomic<unsigned> g_steps{0};
std::atomic<const char *> g_last{"the start"};

#if defined(__linux__)
// A lost wake ends the test, not the build's patience: 30 seconds in which nothing was done, or five minutes in all. A busy machine may
// take its time for the rounds of the races.
constexpr unsigned STANDSTILL_SECONDS = 30;
void OnAlarm(int) {
  static unsigned seen = 0;
  static unsigned alarms = 0;
  const unsigned now = g_steps.load(std::memory_order_relaxed);
  if (now == seen || ++alarms >= 300 / STANDSTILL_SECONDS) {
    const char *const what = now == seen ? "SyncOnAddressTests: stands still after: " : "SyncOnAddressTests: the time is up after: ";
    const char *const last = g_last.load(std::memory_order_relaxed);
    (void)!write(2, what, std::strlen(what));
    (void)!write(2, last, std::strlen(last));
    (void)!write(2, "\n", 1);
    _exit(1);
  }
  seen = now;
  alarm(STANDSTILL_SECONDS);
}
#endif

void Check(bool value, const char *text) {
  g_steps.fetch_add(1, std::memory_order_relaxed);
  g_last.store(text, std::memory_order_relaxed);
  if (!value) {
    std::fprintf(stderr, "SyncOnAddressTests: failed: %s\n", text);
    std::abort();
  }
}

template <typename T> void Store(T *address, T value) {
  std::atomic_ref<T>(*address).store(value, std::memory_order_release);
}

void CountSignalPoll() {
  g_signal_poll_count.fetch_add(1, std::memory_order_relaxed);
}

// The answers of a PS5 (payload on firmware 13.60, AnyPS5 PR 8725).
void TestInvalidAddress() {
  uint32_t timeout = 1000;
  Check(Wait32(nullptr, 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_EFAULT && timeout == 1000,
        "wait32 on a null address faults and leaves the timeout");
  Check(Wait64(nullptr, 0, nullptr) == Libs::LibKernel::KERNEL_ERROR_EFAULT, "wait64 on a null address faults");
  timeout = 0;
  Check(Wait32(nullptr, 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "a timeout of 0 has passed, whatever the address");
  Check(Wake(nullptr, 1) == 0 && Wake(nullptr, -1) == 0, "nobody waits on a null address");
  uint64_t aligned = 0;
  Check(Wake(&aligned, 1) == 0 && Wake(&aligned, 0) == 0 && Wake(&aligned, -1) == 0, "nobody waits here");
}

// Waits in a thread until it is told, and says what the wait returned.
template <typename Wait> struct Waiter {
  std::atomic<int> result{1};
  std::atomic<bool> finished{false};
  std::atomic<bool> started{false};
  std::thread thread;
  explicit Waiter(Wait wait)
      : thread([this, wait] {
          started.store(true);
          result.store(wait());
          finished.store(true);
        }) {
    while (!started.load()) {
      std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
  }
};

// A waiting thread, seen from outside. Once it was in the futex call of its wait, whose word is on its own stack, it is in the queue, also between two slices
// of its sleep, until a wake or its timeout: from then on a single wake has to find it.
class Sleeper {
public:
  void IsThisThread() {
#if defined(__linux__)
    m_stack = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    m_tid.store(static_cast<int>(syscall(SYS_gettid)), std::memory_order_release);
#endif
  }
  void UntilAsleep() const {
#if defined(__linux__)
    while (!Asleep()) { // (the alarm ends it)
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(55));
#endif
  }

private:
#if defined(__linux__)
  bool Asleep() const {
    const int tid = m_tid.load(std::memory_order_acquire);
    char name[64];
    std::snprintf(name, sizeof(name), "/proc/self/task/%d/syscall", tid);
    std::FILE *file = tid != 0 ? std::fopen(name, "r") : nullptr;
    if (file == nullptr) {
      return false;
    }
    long number = -1;
    unsigned long long word = 0;
    const bool in_call = std::fscanf(file, "%ld 0x%llx", &number, &word) == 2; // ("running" when in none)
    std::fclose(file);
    const uint64_t apart = word > m_stack ? word - m_stack : m_stack - word;
    return in_call && number == SYS_futex && apart < 64 * 1024;
  }
#endif
  uintptr_t m_stack = 0; // written before m_tid
  std::atomic<int> m_tid{0};
};

// A wake of waiters that end only by one: again until it finds somebody, as a thread may not sleep yet.
int WakeSoon(volatile void *address, int count) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  int woken = 0;
  while ((woken = Wake(address, count)) == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return woken;
}

void TestByteAndHalfwordWaits() {
  using Libs::LibKernel::SyncOnAddress::Wait16;
  using Libs::LibKernel::SyncOnAddress::Wait8;
  alignas(uint64_t) uint8_t bytes[8] = {};
  uint32_t timeout = 20000;
  Check(Wait8(bytes + 1, 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "a byte wait on an odd address times out");
  timeout = 1000;
  Check(Wait8(bytes + 1, 1, &timeout) == Libs::LibKernel::KERNEL_ERROR_EAGAIN, "a mismatched byte returns at once");
  timeout = 1000;
  Check(Wait16(reinterpret_cast<uint16_t *>(bytes + 4), 1, &timeout) == Libs::LibKernel::KERNEL_ERROR_EAGAIN,
        "a mismatched halfword returns at once");

  // A store to a neighbour in the futex word does not end the wait; the wake of the waited byte does.
  Waiter waiter([&] {
    uint32_t long_timeout = 5000000;
    return Wait8(bytes + 1, 0, &long_timeout);
  });
  __atomic_store_n(bytes, 9, __ATOMIC_RELEASE);
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  Check(!waiter.finished.load(), "a neighbour's store does not end a byte wait");
  __atomic_store_n(bytes + 1, 1, __ATOMIC_RELEASE);
  Check(Wake(bytes + 1, INT_MAX) == 1, "the wake finds the byte's waiter");
  waiter.thread.join();
  Check(waiter.result.load() == OK, "the byte wait ends with OK");
}

// A misaligned value compares and waits like an aligned one; a wake must name the same address.
void TestMisalignedWaits() {
  alignas(uint64_t) uint8_t bytes[24] = {};
  uint32_t timeout = 2000;
  Check(Wait32(reinterpret_cast<uint32_t *>(bytes + 1), 7, &timeout) == Libs::LibKernel::KERNEL_ERROR_EAGAIN &&
            timeout == 2000, "a misaligned word that differs");
  Check(Wait32(reinterpret_cast<uint32_t *>(bytes + 1), 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT &&
            timeout == 0, "a misaligned word times out");
  timeout = 2000;
  Check(Wait64(reinterpret_cast<uint64_t *>(bytes + 9), 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "a misaligned doubleword times out");
  for (const int offset : {1, 2, 3, 4}) {
    Waiter waiter([&, offset] {
      uint32_t long_timeout = 5000000;
      return offset == 4 ? Wait64(reinterpret_cast<uint64_t *>(bytes + 4), 0, &long_timeout)
                         : Wait32(reinterpret_cast<uint32_t *>(bytes + offset), 0, &long_timeout);
    });
    Check(Wake(bytes + offset - 1, INT_MAX) == 0 && Wake(bytes + offset + 1, INT_MAX) == 0,
          "a wake of a neighbour's address finds nobody");
    Check(WakeSoon(bytes + offset, 1) == 1, "a wake of the same address does");
    waiter.thread.join();
    Check(waiter.result.load() == OK, "the misaligned wait ends with OK");
  }
}

// Four bytes of one word with a waiter each: a wake of one goes to its own waiter, never to a neighbour's.
void TestBytesOfOneWord() {
  using Libs::LibKernel::SyncOnAddress::Wait8;
  alignas(uint32_t) uint8_t bytes[4] = {};
  std::atomic<int> returned[4] = {};
  std::vector<std::thread> waiters;
  for (int i = 0; i < 4; i++) {
    waiters.emplace_back([&, i] {
      uint32_t timeout = 5000000;
      Check(Wait8(bytes + i, 0, &timeout) == OK, "each byte's waiter is woken");
      returned[i].store(1);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  for (const int i : {3, 1, 2, 0}) {
    while (Wake(bytes + i, 1) == 0) {
      Check(std::chrono::steady_clock::now() < deadline, "a wake of one finds the byte's own waiter");
      std::this_thread::yield();
    }
    while (returned[i].load() == 0) {
      Check(std::chrono::steady_clock::now() < deadline, "the thread that was meant wakes");
      std::this_thread::yield();
    }
    Check(Wake(bytes + i, INT_MAX) == 0, "and nobody else waits there");
  }
  for (auto &waiter : waiters) {
    waiter.join();
  }
}

// Only the upper half of a 64-bit value changes, each time with one wake: a wait that misses it runs into its timeout.
// Two threads hand each other the turn, so that the change comes at every moment of the other's way to sleep.
void TestUpperHalfIsNotMissed() {
  constexpr uint64_t ROUNDS = 200000;
  alignas(64) uint64_t words[2][8] = {};
  const auto wait_for = [&](uint64_t *word, uint64_t old) {
    while (std::atomic_ref<uint64_t>(*word).load(std::memory_order_acquire) == old) {
      uint32_t timeout = 5000000;
      Check(Wait64(word, old, &timeout) != Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT, "a change of the upper half is missed");
    }
  };
  const auto turn = [](uint64_t *word, uint64_t round) {
    Store(word, round << 32u);
    (void)Wake(word, 1);
  };
  std::thread other([&] {
    for (uint64_t i = 1; i <= ROUNDS; i++) {
      wait_for(words[0], (i - 1) << 32u);
      turn(words[1], i);
    }
  });
  for (uint64_t i = 1; i <= ROUNDS; i++) {
    turn(words[0], i);
    wait_for(words[1], (i - 1) << 32u);
  }
  other.join();
}

// A store made for the GPU wakes whoever waits in its word.
void TestStoredWord() {
  using Libs::LibKernel::SyncOnAddress::WakeStoredWord;
  uint32_t words[2] = {};
  std::atomic<bool> finished{false};
  std::thread waiter([&] {
    uint32_t timeout = 5000000;
    Check(Wait32(&words[1], 0, &timeout) == OK, "the stored word's waiter is woken");
    finished.store(true);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  WakeStoredWord(&words[0]);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  Check(!finished.load(), "the word before it does not matter");
  while (!finished.load()) {
    WakeStoredWord(&words[1]);
    std::this_thread::yield();
  }
  waiter.join();
}

void TestWakeCountsWaiters() {
  uint32_t         word = 0;
  Sleeper          sleepers[3];
  std::thread      waiters[3];
  for (int i = 0; i < 3; i++) {
    waiters[i] = std::thread([&, i] {
      sleepers[i].IsThisThread();
      uint32_t timeout = 20000000;
      (void)Wait32(&word, 0, &timeout);
    });
  }
  for (const auto& sleeper: sleepers) {
    sleeper.UntilAsleep();
  }
  Check(Wake(&word, INT_MAX) == 3, "wake says how many it woke");
  for (auto& t: waiters) {
    t.join();
  }
  Check(Wake(&word, INT_MAX) == 0, "nobody to wake");
}

void TestMismatchReturnsImmediately() {
  uint32_t word = 7;
  uint64_t word64 = UINT64_C(0x100000000);
  uint32_t timeout = 500000;
  const auto start = std::chrono::steady_clock::now();
  Check(Wait32(&word, 6, &timeout, CountSignalPoll) == Libs::LibKernel::KERNEL_ERROR_EAGAIN,
        "a mismatch says so without parking");
  Check(Wait64(&word64, 0, &timeout, CountSignalPoll) == Libs::LibKernel::KERNEL_ERROR_EAGAIN,
        "wait64 compares all 64 bits");
  Check(std::chrono::steady_clock::now() - start <
            std::chrono::milliseconds(400), // (one that slept would have taken its 500)
        "mismatched value is a fast path");
  Check(g_signal_poll_count.load(std::memory_order_relaxed) >= 2,
        "mismatch remains a guest signal safe-point");
}

void TestTimeout() {
  uint32_t word = 0;
  uint32_t timeout = 20000;
  const auto start = std::chrono::steady_clock::now();
  Check(Wait32(&word, 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "matching value times out");
  const auto elapsed = std::chrono::steady_clock::now() - start;
  Check(elapsed >= std::chrono::milliseconds(10),
        "timeout does not return too early");
  Check(elapsed < std::chrono::milliseconds(500), "timeout remains bounded");

  timeout = 0;
  Check(Wait32(&word, 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "zero timeout polls a matching value");
  word = 1;
  Check(Wait32(&word, 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "zero timeout does not look at the value");

  timeout = 20000;
  Check(Wait32(&word, 1, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT && timeout == 0,
        "a timeout leaves nothing of it");
  timeout = 5000000;
  Check(Wait32(&word, 0, &timeout) == Libs::LibKernel::KERNEL_ERROR_EAGAIN && timeout == 5000000,
        "a mismatched value leaves the timeout as it was");
  timeout = 5000000;
  Waiter waiter([&] { return Wait32(&word, 1, &timeout); });
  Check(WakeSoon(&word, 1) == 1, "wake it");
  waiter.thread.join();
  Check(waiter.result.load() == OK && timeout > 3000000 && timeout < 5000000,
        "a wake leaves what is left of the timeout");
}

void TestValueChangeAndWake() {
  uint64_t word = 0;
  uint32_t timeout = 1000000;
  std::atomic<bool> ready{false};
  int result = Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT;

  std::thread waiter([&] {
    ready.store(true, std::memory_order_release);
    result = Wait64(&word, 0, &timeout);
  });
  while (!ready.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  Store(&word, UINT64_C(0x100000000));
  Check(Wake(&word, 1) >= 0, "wake-one succeeds");
  waiter.join();
  Check(result == OK, "a value change plus wake releases the waiter");
}

void TestNanosecondTimeout() {
  uint64_t word = 0;
  const auto start = std::chrono::steady_clock::now();
  Check(Wait64(&word, 0, std::chrono::milliseconds(1)) ==
            Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "64-bit timespec wait expires");
  Check(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(1),
        "timespec wait preserves its deadline");
  Check(Wait64(&word, 0, std::chrono::nanoseconds(0)) ==
            Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT,
        "zero timespec polls a matching value");
  Check(Wait64(&word, 1, std::chrono::nanoseconds(0)) == Libs::LibKernel::KERNEL_ERROR_EAGAIN,
        "zero timespec looks at the value (_umtx_op makes this a 0)");

  g_signal_poll_count.store(0, std::memory_order_relaxed);
  std::thread waker([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    Store(&word, UINT64_C(0x100000000));
    Check(Wake(&word, 1) >= 0, "wake releases a long timespec wait");
  });
  const int result = Wait64(&word, 0, std::chrono::nanoseconds::max(), CountSignalPoll);
  waker.join();
  Check(result == OK, "long timespec wait does not overflow its deadline");
  Check(g_signal_poll_count.load(std::memory_order_relaxed) >= 1,
        "a wait ends at a guest signal safe-point");
}

void TestForwardedWakeCutoff() {
  namespace Race = Libs::LibKernel::SyncOnAddress::Interleaving;
  uint32_t word = 0;
  std::binary_semaphore a{0}, b{0};
  auto mismatched = [&](std::binary_semaphore *resume) {
    Race::resume = resume;
    Check(Race::Wait32(&word, 0, nullptr, nullptr) == Libs::LibKernel::KERNEL_ERROR_EAGAIN,
          "original waiter forwards on mismatch");
  };
  std::thread first(mismatched, &a);
  Race::queued.acquire();
  std::thread second(mismatched, &b);
  Race::queued.acquire();
  Store(&word, 1u);
  Check(Race::Wake(&word, 1) == 1, "wake A while only A and B are registered");
  std::thread late([&] { Check(Race::Wait32(&word, 1, nullptr, nullptr) == OK, "C receives a new wake"); });
  Race::queued.acquire();
  a.release();
  first.join();
  b.release();
  second.join();
  Check(Race::Wake(&word, 1) == 1, "C is still waiting after A and B forward the old wake");
  late.join();
}

void TestWakeOneThenAll() {
  constexpr int WAITER_COUNT = 4;
  uint32_t word = 0;
  uint32_t timeout = 20000000;
  Sleeper sleepers[WAITER_COUNT];
  std::atomic<int> returned{0};
  int results[WAITER_COUNT] = {};
  std::vector<std::thread> waiters;

  for (int i = 0; i < WAITER_COUNT; i++) {
    waiters.emplace_back([&, i] {
      uint32_t own_timeout = timeout;
      sleepers[i].IsThisThread();
      results[i] = Wait32(&word, 0, &own_timeout);
      returned.fetch_add(1, std::memory_order_release);
    });
  }
  for (const auto &sleeper : sleepers) {
    sleeper.UntilAsleep();
  }
  // One call each: a wake that stops too early is seen by what it returns, and by who is still there.
  Check(Wake(&word, 1) == 1, "wake-one succeeds with multiple waiters");
  const auto one_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (returned.load(std::memory_order_acquire) == 0 &&
         std::chrono::steady_clock::now() < one_deadline) {
    std::this_thread::yield();
  }
  Check(returned.load(std::memory_order_acquire) == 1,
        "wake-one releases exactly one waiter");

  const auto two_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  Check(Wake(&word, 2) == 2, "wake-two succeeds");
  while (returned.load(std::memory_order_acquire) < 3 &&
         std::chrono::steady_clock::now() < two_deadline) {
    std::this_thread::yield();
  }
  Check(returned.load(std::memory_order_acquire) == 3,
        "wake-two releases exactly two more waiters");

  Check(Wake(&word, INT_MAX) == 1, "wake-all succeeds");
  for (auto &waiter : waiters) {
    waiter.join();
  }
  Check(returned.load(std::memory_order_acquire) == WAITER_COUNT,
        "wake-all releases the remaining waiters");
  for (int result : results) {
    Check(result == OK, "explicitly woken waiters return success");
  }
}

void TestAddressesAreIsolated() {
  uint32_t first = 0;
  uint32_t second = 0;
  uint32_t first_timeout = 10000000;
  uint32_t second_timeout = 10000000;
  std::atomic<int> ready{0};
  std::atomic<bool> first_returned{false};
  std::atomic<bool> second_returned{false};
  int first_result = 0;
  int second_result = 0;

  std::thread first_waiter([&] {
    ready.fetch_add(1, std::memory_order_release);
    first_result = Wait32(&first, 0, &first_timeout);
    first_returned.store(true, std::memory_order_release);
  });
  std::thread second_waiter([&] {
    ready.fetch_add(1, std::memory_order_release);
    second_result = Wait32(&second, 0, &second_timeout);
    second_returned.store(true, std::memory_order_release);
  });
  while (ready.load(std::memory_order_acquire) != 2) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(55));
  Check(WakeSoon(&first, 1) == 1, "first address wakes");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!first_returned.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(55));
  Check(first_returned.load(std::memory_order_acquire),
        "first address waiter returned");
  Check(!second_returned.load(std::memory_order_acquire),
        "waking one address does not release another address");
  Check(WakeSoon(&second, 1) == 1, "second address wakes");

  first_waiter.join();
  second_waiter.join();
  Check(first_result == OK && second_result == OK,
        "isolated waiters return success");
}

void TestCompareRegisterWakeRace() {
  for (int i = 0; i < 100; i++) {
    uint32_t word = 0;
    uint32_t timeout = 500000;
    std::atomic<bool> ready{false};
    int result = Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT;
    std::thread waiter([&] {
      ready.store(true, std::memory_order_release);
      result = Wait32(&word, 0, &timeout);
    });
    while (!ready.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    Store(&word, uint32_t{1});
    (void)Wake(&word, 1);
    waiter.join();
    Check(result == OK || result == Libs::LibKernel::KERNEL_ERROR_EAGAIN,
          "compare/register/wake race never loses progress");
  }
}

// A count of 0 or less wakes one, as 1 does. (The test of before had 0 wake nobody, which nobody had measured.)
void TestWakeCountsBelowOne() {
  uint32_t word = 0;
  std::atomic<int> returned{0};
  std::vector<std::thread> waiters;
  for (int i = 0; i < 4; i++) {
    waiters.emplace_back([&] {
      uint32_t timeout = 5000000;
      Check(Wait32(&word, 0, &timeout) == OK, "a waiter is woken");
      returned.fetch_add(1);
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  int woken = 0;
  for (const int count : {0, -1, -2, INT_MIN}) {
    Check(WakeSoon(&word, count) == 1, "a count below one wakes one");
    woken++;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (returned.load() < woken && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Check(returned.load() == woken, "exactly one");
  }
  for (auto &waiter : waiters) {
    waiter.join();
  }
}

// Threads in pairs: one waits for the other's store, answers, and waits again at once, while the other stores and wakes when
// it has the answer, each round a little later than the one before, up to some microseconds, and from the start again. So the
// store and the wake come at every moment of the wait's way to sleep, its last look at the value included. Returns how often a wait
// ran into its timeout although the value had changed: a wake was lost. It stops at the tenth.
int CountLostWakes(int pairs, int rounds) {
  using Libs::LibKernel::SyncOnAddress::WakeStoredWord;
  struct alignas(64) Pair {
    uint32_t word = 0;
    alignas(64) std::atomic<uint32_t> answer{0};
  };
  std::vector<Pair> all(pairs);
  std::atomic<int> lost{0};
  std::vector<std::thread> threads;
  for (int p = 0; p < pairs; p++) {
    threads.emplace_back([&, p] {
      auto &pair = all[p];
      for (uint32_t i = 0; i < static_cast<uint32_t>(rounds) && lost.load() < 10; i++) {
        while (std::atomic_ref<uint32_t>(pair.word).load(std::memory_order_acquire) == i) {
          uint32_t timeout = 1000000; // (longer than a busy machine keeps the other thread from its wake)
          if (Wait32(&pair.word, i, &timeout) == Libs::LibKernel::KERNEL_ERROR_ETIMEDOUT &&
              std::atomic_ref<uint32_t>(pair.word).load(std::memory_order_acquire) != i) {
            lost++;
          }
        }
        pair.answer.store(i + 1, std::memory_order_release);
        if (i % 1024 == 0) {
          g_steps.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
    threads.emplace_back([&, p] {
      auto &pair = all[p];
      for (uint32_t i = 1; i <= static_cast<uint32_t>(rounds) && lost.load() < 10; i++) {
        for (volatile uint32_t later = i % 2000; later != 0; later = later - 1) {
        }
        Store(&pair.word, i);
        if ((i & 1u) != 0) {
          (void)Wake(&pair.word, INT_MAX);
        } else {
          WakeStoredWord(&pair.word);
        }
        while (pair.answer.load(std::memory_order_acquire) != i && lost.load() < 10) {
        }
      }
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }
  return lost.load();
}

void TestNoWakeIsLost() {
  Check(CountLostWakes(1, 400000) == 0, "one pair: no wake is lost");
  Check(CountLostWakes(4, 100000) == 0, "four pairs: no wake is lost");
}

} // namespace

// sync_on_address_tests: all of it, then all of it once more with the switch that changes the sleep off.
// sync_on_address_tests 1/2, 2/2: the first, the second: a build host runs them side by side.
int main(int argc, char **argv) {
#if defined(KYTY_TEST_BROKEN_WAKE_ORDER)
  // Built over a wait that looks at the value too early (targets sync_on_address_broken_order and _count).
  alarm(120);
  const int lost = CountLostWakes(1, 1000000);
  std::printf("a wait that looks too early: %d wakes lost\n", lost);
  return lost != 0 ? 0 : 1;
#endif
#if defined(__linux__)
  (void)std::signal(SIGALRM, OnAlarm);
  alarm(STANDSTILL_SECONDS);
  const char *part = argc > 1 ? argv[1] : "";
  if (*part != '\0') {
    const bool second = std::strcmp(part, "2/2") == 0;
    if (!second && std::strcmp(part, "1/2") != 0) {
      std::printf("SyncOnAddressTests: there are two parts, not %s\n", part);
      return 1;
    }
    if (second) {
      setenv("KYTY_WAIT_NO_TIMER", "0", 1);
    } else {
      unsetenv("KYTY_WAIT_NO_TIMER");
    }
  }
#else
  const char *part = "";
#endif
  TestForwardedWakeCutoff();
  TestInvalidAddress();
  TestMismatchReturnsImmediately();
  TestTimeout();
  TestByteAndHalfwordWaits();
  TestMisalignedWaits();
  TestBytesOfOneWord();
  TestUpperHalfIsNotMissed();
  TestNoWakeIsLost();
  TestStoredWord();
  TestWakeCountsWaiters();
  TestValueChangeAndWake();
  TestNanosecondTimeout();
  TestWakeOneThenAll();
  TestAddressesAreIsolated();
  TestCompareRegisterWakeRace();
  TestWakeCountsBelowOne();
#if defined(__linux__)
  if (*part != '\0') {
    std::printf("SyncOnAddressTests: passed with KYTY_WAIT_NO_TIMER %s\nSyncOnAddressTests: 1 of 2 ok\n", std::getenv("KYTY_WAIT_NO_TIMER") != nullptr ? "0" : "not set"); // (the build script reads the last line)
    return 0;
  }
  // Once more with the switch that changes the sleep off.
  if (std::getenv("KYTY_WAIT_NO_TIMER") == nullptr) {
    std::printf("SyncOnAddressTests: passed, again with KYTY_WAIT_NO_TIMER=0\n");
    std::fflush(stdout);
    setenv("KYTY_WAIT_NO_TIMER", "0", 1);
    alarm(0);
    execv("/proc/self/exe", argv);
    std::perror("SyncOnAddressTests: execv");
    return 1;
  }
#endif
  (void)argc, (void)argv;
  std::printf("SyncOnAddressTests: all passed\n");
  return 0;
}
