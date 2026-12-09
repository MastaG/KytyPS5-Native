#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVEBLACKBOX_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVEBLACKBOX_H_

#include <cstdint>

// The stall black box, emulator side (diagnostics, nativeBlackbox.cpp; every switch off by default, each env read once):
//   KYTY_BLACKBOX=1             at the watchdog's gfx stall (T1), and only when an agent has armed this process
//                               (/dev/shm/kyty-bb/armed-<pid>): an event directory with manifest.txt, the trigger file
//                               /dev/shm/kyty-bb/trigger-<pid>, then a hold of at most hold_ms until the agent writes
//                               done-<pid>; then the stop goes on exactly as without it. Also notes the title's modules as
//                               the loader maps them (a table of 128, the oldest evicted).
//   KYTY_BLACKBOX_HOLD_MS       3000; hard cap 4000; the hold also ends 3.5 s before the watchdog's deadline
//   KYTY_BLACKBOX_DIR           event directories; $XDG_DATA_HOME (or ~/.local/share) + /KytyPS5-Native/logs/blackbox.
//                               The newest 20 are kept (older ones are removed at the next start with the switch on)
//   KYTY_BLACKBOX_COREFILTER=1  writes 0x31 to /proc/self/coredump_filter at start (its own switch: shared anonymous
//                               memory, so all guest memory behind the memfd, stays out of any core)
// With KYTY_BLACKBOX=1 and KYTY_NATIVE_GPU_WATCH_HOOK=1 together only a warning is logged (the hook still runs).
// The protocol with the agent (kyty-blackbox.sh) is in BC250/blackbox-design.md and at BlackboxHold.

namespace Libs::Graphics::NativeGpu {

// KYTY_BLACKBOX is exactly "1" (read once).
bool BlackboxOn();

// KYTY_BLACKBOX=1 and an agent has armed this process now (/dev/shm/kyty-bb/armed-<pid> exists; one access()). The
// stall path checks this before it gathers anything for the manifest, so an unarmed process does no extra work.
bool BlackboxArmed();

// Once, at the native path's start (Shadow's InitWatch): the coredump filter (its own switch), and with KYTY_BLACKBOX=1
// the build id and load base, the run directory, the pruning of old event directories and the hook warning.
void BlackboxStartup(bool watch_hook);

// The loader, with KYTY_BLACKBOX=1 only: a module mapped (loaded) or about to be unmapped.
void BlackboxNoteModule(const char* name, uint64_t base, uint64_t size, bool loaded);

// One unmet wait or label for the manifest's label= lines.
struct BlackboxLabel {
	uint64_t addr     = 0;
	uint32_t expected = 0;
	uint32_t current  = 0;
	bool     read_ok  = false; // false: the CPU could not read it (current is meaningless)
	char     what[112] {};
};

// The watchdog's gfx stall path with KYTY_BLACKBOX=1, after the hang dump and the W watch flush, before the hang hook and
// the stop. `gpu_deadline_mono`: the watchdog's deadline (CLOCK_MONOTONIC seconds, what "deadline in N ms" counts to;
// amdgpu's timer is margin_ms later), infinite without a timeout. Returns after the hold (0 ms when not armed). The
// hold's absolute end is fixed before the manifest and trigger are written, so their write time comes out of the hold.
void BlackboxHold(const char* reason, double gpu_deadline_mono, double margin_ms, const char* hang_dump, const BlackboxLabel* labels,
                  uint32_t label_count);

// nativeWwatch.cpp, for the manifest: the program's code range (CmdTrapSetCode), the watches set now (W, and W's low
// dword as the CPU reads it now; up to `max`) and the W watch's record file (empty when the watch is off).
void     WwatchCode(uint64_t* lo, uint64_t* hi);
uint32_t WwatchSetWatches(uint64_t* w, uint32_t* now, bool* read_ok, uint32_t max);
bool     WwatchFilePath(char* out, uint32_t size);

} // namespace Libs::Graphics::NativeGpu

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVEBLACKBOX_H_
