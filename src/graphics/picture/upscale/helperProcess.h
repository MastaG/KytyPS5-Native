// The upscaler's helper program as a process: which files it needs, its start, what its end says, and which shader set FSR 4 took in it.
//
// HLX FSR 4 and HLX DLSS are Windows libraries. The helper (beta/hlx-helper) loads them under Wine and serves frames on a socket (wire.h); it
// ends when Kyty closes that. One process serves one network, because memory is not given back inside it: another network, another process.
#pragma once
#include "common/childLauncher.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/upscalers.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Picture::Upscale {

// Where things are, from the run script. Empty is not unset: an unset one was never meant to be used.
struct HelperPaths {
	std::optional<std::string> home;            // KYTY_HLX_HOME: helper/, dlls/, wine-prefix/, cache/ and logs/
	std::optional<std::string> proton;          // KYTY_HLX_PROTON: the Proton whose bin/wine runs the helper, which checks the version itself
	std::optional<std::string> runtime_dir;     // XDG_RUNTIME_DIR, for the socket; unset: /tmp
	std::optional<std::string> external_socket; // KYTY_HLX_SOCKET: a helper somebody else has started; none is started then
};

// The helper is one program with two modes (beta/hlx-helper), each a process of its own: the upscalers', and frame generation (framegen/helix).
// Its file, and how Wine names one of this system.
std::string HelperProgram(const std::string& home);
std::string WinePath(const std::string& path);
// Its environment: Kyty's own (`environment`), with what it needs of Wine and `more`, which wins.
std::vector<std::string> HelperEnvironment(const std::string& home, const std::vector<std::string>& environment, std::vector<std::string> more);
// How it is started: through a shell that marks itself, and so the helper, as what the kernel ends first should memory run out. The library's arguments follow.
std::vector<std::string> HelperCommand(const std::string& home, const std::string& proton);

// Whether there is a helper to start, or one that runs already.
bool HelperSetUp(const HelperPaths& paths);
// Whether the library of this one is missing, where it does not come with the helper. Without a home one that is built here is not: to the player that
// means "not built yet", and HelperSetUp has the reason then.
bool LibraryMissing(const HelperPaths& paths, Kind kind);

// Whether a socket can have this path: the kernel takes 107 bytes.
bool SocketPathFits(const std::string& path);

// What is started for an upscaler, and the socket it will listen on.
struct HelperStart {
	Common::ChildLauncher::Request request;
	std::string                    socket;
};
// `paths` has a home and a Proton. `environment`: Kyty's own, NAME=value; the helper gets it with a few changes and reads its switches there.
HelperStart PrepareHelper(const HelperPaths& paths, Kind kind, const std::vector<std::string>& environment, int own_pid);
// Starts it, with a log line that says why not. The path of its socket, which is not there before the helper has come up; empty: not started. Waits for the
// launcher, 5 s at most, and makes the folders for its logs: for the start's own thread.
std::string StartHelper(const HelperPaths& paths, Kind kind, const std::vector<std::string>& environment, Common::ChildLauncher::Child* child);

// Whether the kernel ended the helper for lack of memory, with a log line then. `wait_status`: what ChildLauncher::Exited said. A SIGKILL is
// taken for that: the helper is what the kernel ends first (PrepareHelper), and the status of one Kyty has killed itself is never seen.
bool EndedForMemory(int wait_status);

struct HelperEnd {
	bool              known  = false; // there was one, it has ended by itself, and `status` is waitpid's
	int               status = 0;
	[[nodiscard]] int ExitCode() const; // -1: not known, or by a signal
	[[nodiscard]] int Signal() const;   // 0: none
};
// Connects to the socket of a helper that is still coming up: again and again, for `limit_sec` at most, or until `child` (null: somebody else's)
// has ended, because then nobody will answer. Empty: `err` is the last try's errno, `end` the helper's when that was it. Not tried at all where the path does not fit
// (ENAMETOOLONG).
OwnedFd ConnectToHelper(const std::string& socket, Common::ChildLauncher::Child* child, double limit_sec, int* err, HelperEnd* end);
// After its connection was closed, on which it ends: gives it `wait_ms`, then kills it. `child` is empty from then on.
HelperEnd StopHelper(Common::ChildLauncher::Child* child, int wait_ms);
// Waits until no helper that was started for this socket is left, or MonoSec() is `until`: what the launcher has started can have started the
// helper proper. The name alone does not tell whose it is (another Kyty's, or one started by hand), nor does the process group, which Wine's
// processes leave; the socket in its environment does, with this Kyty's own number in it.
void AwaitHelperGone(const std::string& socket, double until);
// What a process calls itself, for the log. Empty: there is none.
std::string ProcessName(int pid);

// Which shader set HLX FSR 4 took, when its skip list made it leave out one it tries first (hlxSkipNote.h): PPSA38500 needed 10.4 instead of
// 5.0 ms a frame that way, and nothing else says so. From the log the DLL writes as it is loaded. One object for the process. Note is for any thread; Started
// and Look read a file: for a thread that nobody waits for. `now`: MonoSec().
class TierNote {
public:
	explicit TierNote(const HelperPaths& paths);
	// A helper serves FSR 4 now. `process_start`: time() before its start, so that the log of a former one is not taken for its own (0: unknown).
	void Started(int64_t process_start, double now);
	void Stopped();
	// Looks again while the log says nothing yet: at most every 3 s, and 10 times a start. False: there is nothing to look for any more.
	bool Look(double now);
	// "tier 1 (skip list)", or empty: the first set, no skip list, or not known.
	[[nodiscard]] std::string Note() const;

private:
	const std::string  log_;   // empty: there is none
	mutable std::mutex mutex_; // for the rest. Not held while the file is read
	std::string        note_;
	uint32_t           start_         = 0; // counts them: what was read for a former one is not this one's
	int64_t            process_start_ = 0;
	int                reads_left_    = 0;
	double             next_read_     = 0.0;
};

} // namespace Picture::Upscale
