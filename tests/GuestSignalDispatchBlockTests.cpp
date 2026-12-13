// Common::HostException::GuestSignalDispatchBlock: blocks and restores the guest dispatch signal, nests, and keeps a
// guest handler out of a critical section on the thread that holds it (the pattern of pthread.cpp's NativeLock: a
// non-recursive mutex that a handler on the holding thread could take again).
#include "common/hostException.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <pthread.h>
#include <thread>

namespace {

namespace HostException = Common::HostException;

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "GuestSignalDispatchBlockTests: failed: %s\n", text);
		std::abort();
	}
}

bool DispatchBlocked() {
	sigset_t current;
	sigemptyset(&current);
	pthread_sigmask(SIG_BLOCK, nullptr, &current);
	return sigismember(&current, HostException::GuestSignalDispatchSignal()) == 1;
}

void TestBlockAndRestore() {
	HostException::SetGuestSignalDispatchBlocked(false);
	{
		HostException::GuestSignalDispatchBlock block;
		Check(DispatchBlocked(), "blocked inside the scope");
	}
	Check(!DispatchBlocked(), "unblocked after the scope");

	HostException::GuestSignalDispatchBlock block;
	Check(DispatchBlocked(), "blocked before End()");
	block.End();
	Check(!DispatchBlocked(), "unblocked at End()");
	block.End();
	Check(!DispatchBlocked(), "a second End() changes nothing");
}

void TestNested() {
	HostException::SetGuestSignalDispatchBlocked(true); // as inside a guest handler
	{
		HostException::GuestSignalDispatchBlock outer;
		{
			HostException::GuestSignalDispatchBlock inner;
			Check(DispatchBlocked(), "blocked in the inner scope");
		}
		Check(DispatchBlocked(), "an inner block leaves the outer one blocked");
	}
	Check(DispatchBlocked(), "a block taken while blocked leaves it blocked");
	HostException::SetGuestSignalDispatchBlocked(false);

	{
		HostException::GuestSignalDispatchBlock outer;
		{
			HostException::GuestSignalDispatchBlock inner;
		}
		Check(DispatchBlocked(), "an inner block ends without unblocking the outer one");
	}
	Check(!DispatchBlocked(), "the outer block unblocks at its end");
}

std::mutex        g_mutex;
std::atomic<bool> g_holding {false};
std::atomic<int>  g_handler_runs {0};
std::atomic<int>  g_handler_runs_while_held {0};

void Handler(int /*signal*/, siginfo_t* /*info*/, void* /*context*/) {
	// pthread.cpp's handler would lock the mutex here and never return when it interrupted the holder; this one only
	// records whether it interrupted it.
	if (g_holding.load(std::memory_order_relaxed)) {
		g_handler_runs_while_held.fetch_add(1, std::memory_order_relaxed);
	}
	g_handler_runs.fetch_add(1, std::memory_order_relaxed);
}

// A thread holds g_mutex (with the block when `blocked`) while the dispatch signal is sent to it. With the block the
// handler runs once, after the unlock; without it (the control) it runs while the mutex is held.
void TestHandlerWaitsForUnlock(bool blocked) {
	g_holding = false;
	g_handler_runs = 0;
	g_handler_runs_while_held = 0;
	std::atomic<bool> locked {false};
	std::atomic<bool> release {false};
	std::atomic<int>  runs_at_unlock {-1};

	std::thread holder([&] {
		HostException::SetGuestSignalDispatchBlocked(false);
		{
			HostException::GuestSignalDispatchBlock block;
			if (!blocked) {
				block.End();
			}
			std::unique_lock lock(g_mutex);
			g_holding = true;
			locked    = true;
			for (int i = 0; i < 2000 && !release; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			runs_at_unlock = g_handler_runs.load();
			g_holding      = false;
		} // unlock, then (blocked) unblock: the pending signal is delivered here
	});
	while (!locked) {
		std::this_thread::yield();
	}
	Check(pthread_kill(holder.native_handle(), HostException::GuestSignalDispatchSignal()) == 0, "pthread_kill");
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	release = true;
	holder.join();

	Check(g_handler_runs == 1, "the handler ran once");
	if (blocked) {
		Check(runs_at_unlock == 0, "with the block, no handler ran while the mutex was held");
		Check(g_handler_runs_while_held == 0, "with the block, the handler ran after the unlock");
	} else {
		Check(runs_at_unlock == 1, "control: without the block the handler ran while the mutex was held");
		Check(g_handler_runs_while_held == 1, "control: without the block the handler saw the mutex held");
	}
}

} // namespace

int main() {
	struct sigaction action {};
	action.sa_sigaction = Handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_SIGINFO | SA_RESTART;
	Check(sigaction(HostException::GuestSignalDispatchSignal(), &action, nullptr) == 0, "sigaction");

	TestBlockAndRestore();
	TestNested();
	TestHandlerWaitsForUnlock(false);
	TestHandlerWaitsForUnlock(true);
	std::puts("GuestSignalDispatchBlockTests: all passed");
	return 0;
}
