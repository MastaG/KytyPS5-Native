// What the calls of semaphores, event flags, mutexes and conditions and a wake on an address cost. Not a test: run by hand, before and
// after a change to their paths (build target kernel_sync_bench). Once with KYTY_SYNC_FASTPATH=0, once with 1 (the default); the other
// switches come from the environment.
//   kernel_sync_bench [rounds]
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "kernel/eventFlag.h"
#include "kernel/pthread.h"
#include "kernel/semaphore.h"
#include "kernel/syncOnAddress.h"
#include "libs/errno.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace Libs::LibKernel;

// Nanoseconds a round per thread, the middle of five runs. Each thread has an object of its own (`own`), or all share one.
template <typename Round>
double Time(int threads, int rounds, Round round) {
	std::vector<double> runs;
	for (int run = 0; run < 5; run++) {
		std::atomic<int>         ready {0};
		std::atomic<bool>        go {false};
		std::vector<std::thread> workers;
		std::vector<double>      ns(static_cast<size_t>(threads));
		for (int t = 0; t < threads; t++) {
			workers.emplace_back([&, t] {
				ready++;
				while (!go.load(std::memory_order_acquire)) {
				}
				const auto start = std::chrono::steady_clock::now();
				for (int i = 0; i < rounds; i++) {
					round(t);
				}
				ns[static_cast<size_t>(t)] =
				    std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / rounds;
			});
		}
		while (ready.load() != threads) {
			std::this_thread::yield();
		}
		go.store(true, std::memory_order_release);
		for (auto& w: workers) {
			w.join();
		}
		double sum = 0;
		for (const double v: ns) {
			sum += v;
		}
		runs.push_back(sum / threads);
	}
	std::sort(runs.begin(), runs.end());
	return runs[2];
}

void Ok(int result) {
	if (result != OK) {
		std::fprintf(stderr, "kernel_sync_bench: a call failed: 0x%x\n", static_cast<unsigned>(result));
		std::abort();
	}
}

void Run(int rounds) {
	Common::InitializeThreads();
	Common::Subsystems subsystems;
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();
	subsystems.Initialize<PthreadLifecycle>();
	PthreadInitSelfForMainThread();

	const char* fast   = std::getenv("KYTY_SYNC_FASTPATH");
	std::printf("kernel_sync_bench: %d rounds, KYTY_SYNC_FASTPATH=%s, ns a round and thread\n", rounds, fast != nullptr ? fast : "unset");

	for (const int threads: {1, 4}) {
		std::vector<Semaphore::KernelSema>      sem(static_cast<size_t>(threads));
		std::vector<EventFlag::KernelEventFlag> ef(static_cast<size_t>(threads));
		for (int t = 0; t < threads; t++) {
			Ok(Semaphore::KernelCreateSema(&sem[static_cast<size_t>(t)], "bench", 1, 0, 0x7fff, nullptr));
			Ok(EventFlag::KernelCreateEventFlag(&ef[static_cast<size_t>(t)], "bench", 0x21, 0, nullptr));
		}
		const double sem_own = Time(threads, rounds, [&](int t) {
			Ok(Semaphore::KernelSignalSema(sem[static_cast<size_t>(t)], 1));
			Ok(Semaphore::KernelWaitSema(sem[static_cast<size_t>(t)], 1, nullptr));
		});
		const double sem_one = Time(threads, rounds / 4, [&](int) {
			Ok(Semaphore::KernelSignalSema(sem[0], 1));
			Ok(Semaphore::KernelWaitSema(sem[0], 1, nullptr));
		});
		const double ef_own = Time(threads, rounds, [&](int t) {
			Ok(EventFlag::KernelSetEventFlag(ef[static_cast<size_t>(t)], 1));
			Ok(EventFlag::KernelWaitEventFlag(ef[static_cast<size_t>(t)], 1, 0x22, nullptr, nullptr));
		});
		const double ef_one = Time(threads, rounds / 4, [&](int t) {
			Ok(EventFlag::KernelSetEventFlag(ef[0], 1ull << t));
			Ok(EventFlag::KernelWaitEventFlag(ef[0], 1ull << t, 0x22, nullptr, nullptr));
		});
		const double life = Time(threads, rounds / 10, [&](int) {
			Semaphore::KernelSema s {};
			Ok(Semaphore::KernelCreateSema(&s, "bench", 1, 0, 1, nullptr));
			Ok(Semaphore::KernelDeleteSema(s));
		});
		std::printf("%d thread%s: semaphore signal+wait own %.1f, shared %.1f; event flag set+wait own %.1f, shared %.1f; "
		            "semaphore create+delete %.0f\n",
		            threads, threads == 1 ? " " : "s", sem_own, sem_one, ef_own, ef_one, life);
		for (int t = 0; t < threads; t++) {
			Ok(Semaphore::KernelDeleteSema(sem[static_cast<size_t>(t)]));
			Ok(EventFlag::KernelDeleteEventFlag(ef[static_cast<size_t>(t)]));
		}
	}

	for (const int threads: {1, 4, 12}) {
		const double mutex_life = Time(threads, rounds / 4, [&](int) {
			PthreadMutex m = nullptr;
			Ok(PthreadMutexInit(&m, nullptr, nullptr));
			Ok(PthreadMutexDestroy(&m));
		});
		const double cond_life = Time(threads, rounds / 4, [&](int) {
			PthreadCond c = nullptr;
			Ok(PthreadCondInit(&c, nullptr, nullptr));
			Ok(PthreadCondDestroy(&c));
		});
		std::printf("%d thread%s: init+destroy mutex %.0f, condition %.0f\n", threads, threads == 1 ? " " : "s", mutex_life, cond_life);
	}
	uint32_t     word = 0;
	const double wake = Time(1, rounds, [&](int) { (void)SyncOnAddress::Wake(&word, 1); });
	std::printf("1 thread : wake on an address nobody waits on %.1f\n", wake);

	// The locks need a guest thread: this one. Uncontended, as most are.
	PthreadMutex mutex  = nullptr;
	PthreadCond  cond   = nullptr;
	Ok(PthreadMutexInit(&mutex, nullptr, "bench"));
	Ok(PthreadCondInit(&cond, nullptr, "bench"));
	std::vector<double> lock_runs, cond_runs;
	for (int run = 0; run < 5; run++) {
		auto start = std::chrono::steady_clock::now();
		for (int i = 0; i < rounds; i++) {
			Ok(PthreadMutexLock(&mutex));
			Ok(PthreadMutexUnlock(&mutex));
		}
		lock_runs.push_back(std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / rounds);
		start = std::chrono::steady_clock::now();
		for (int i = 0; i < rounds; i++) {
			Ok(PthreadCondSignal(&cond));
		}
		cond_runs.push_back(std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / rounds);
	}
	std::sort(lock_runs.begin(), lock_runs.end());
	std::sort(cond_runs.begin(), cond_runs.end());
	std::printf("1 thread : mutex lock+unlock %.2f, condition signal without a waiter %.2f\n", lock_runs[2], cond_runs[2]);
}

} // namespace

int main(int argc, char** argv) {
	const int rounds = argc > 1 ? std::atoi(argv[1]) : 1000000;
	std::setvbuf(stdout, nullptr, _IOLBF, 0);
	// A process each: the switches are read once.
	for (const bool fast: {false, true}) {
		const pid_t child = fork();
		if (child == 0) {
			alarm(90);
			setenv("KYTY_SYNC_FASTPATH", fast ? "1" : "0", 1);
			Run(rounds);
			std::fflush(stdout);
			std::_Exit(0);
		}
		int status = 0;
		if (child < 0 || waitpid(child, &status, 0) != child || status != 0) {
			std::fprintf(stderr, "kernel_sync_bench: a run failed\n");
			return 1;
		}
	}
	return 0;
}
