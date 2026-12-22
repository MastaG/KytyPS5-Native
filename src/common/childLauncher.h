#ifndef KYTY_COMMON_CHILD_LAUNCHER_H_
#define KYTY_COMMON_CHILD_LAUNCHER_H_

#include <string>
#include <vector>

// Starts Kyty's child processes from a small process of its own, made before the GPU is opened.
//
// Why: a child made by the emulator itself has the emulator's open files until its exec closes them. One of them is the GPU
// (/dev/dri/renderD*), and amdgpu waits on every close of it until the context's jobs have ended (amdgpu_flush,
// drm_sched_entity_flush), without a limit. While a game renders that is seldom or never: posix_spawn did not return for 12 s,
// 66 s and more than 228 s (BC-250, 2026-12-22). The launcher never has the GPU open, so its children start at once.
//
// Linux only; elsewhere Spawn fails with ENOSYS.
namespace Common::ChildLauncher {

struct Child {
	int pid     = 0;  // its process group too; 0: none
	int exit_fd = -1; // a pidfd: readable once it has ended, whatever has become of the launcher
};

struct Request {
	std::string              program;             // a path (no search in PATH)
	std::vector<std::string> args;                // argv, the name included
	std::vector<std::string> env;                 // NAME=value, the whole environment
	std::string              log;                 // stdout and stderr go here (truncated); empty: the emulator's own
	int                      fd           = -1;   // one file of the emulator's for the child ...
	int                      fd_as        = -1;   // ... under this number
	bool                     ends_with_us = false; // when the emulator has gone, it has 2 s to end; then its process group is killed
};

// The emulator's environment, for Request::env.
std::vector<std::string> Environment();

// Makes the launcher. First thing in main: before any thread and before the GPU is opened. argv is used to give the launcher a
// command line of its own (the emulator's names the game, and tools look for it).
void Start(int argc, char** argv);

// 0, or an errno (the program's own when it cannot be started). Does not wait for the program; at most 5 s for the launcher, then
// ETIMEDOUT: the program was not started, or has been ended again. Later requests are not harmed by a late one.
int Spawn(const Request& request, Child* child);

// Whether the child has ended, waiting timeout_ms for it (a signal does not shorten that). True: `child` is empty again and
// *wait_status (may be null) is waitpid's status, or -1 when the launcher could not say. An empty child has ended.
bool Exited(Child& child, int timeout_ms, int* wait_status = nullptr);

// A signal to the child and what it has started (its process group). Its number cannot belong to another process: the launcher
// keeps an ended child until Exited has returned true.
void SignalGroup(const Child& child, int signal);

// SIGKILL to the group and up to timeout_ms for its end. False: it has not ended (stuck in the kernel) and is given up.
bool Kill(Child& child, int timeout_ms);

} // namespace Common::ChildLauncher

#endif // KYTY_COMMON_CHILD_LAUNCHER_H_
