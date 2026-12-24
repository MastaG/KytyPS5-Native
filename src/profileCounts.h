// An emulator that counts what its code does, for the compiler (src/profileGuided.cmake, KYTY_PGO=COUNT): how the counts get to a file. In any other
// build there is nothing here.
//
// Such an emulator is ended by a signal or _exit, not by a return from main, so the compiler's own writer at the end of a program would often never run.
// With KYTY_PGO_DIR=<an existing folder> (none: nothing is written) a thread writes the counts there every KYTY_PGO_EVERY seconds (30; 0: only when
// asked), at an orderly stop, and when a file named `write` appears there. A file named `reset` begins anew, for a run whose loading shall not count.
// One file a run, <title>-<build id>-<start time>-<pid>.profraw, each time the whole of it so far: written under another name and moved, so a file
// with that name is complete whatever ends the emulator.
#pragma once
#include <string>

namespace ProfileCounts {

#if defined(KYTY_PGO_COUNT)
inline constexpr bool kCounts = true;
void Start(const std::string& title); // once, when the title is known
void Write();                         // now. Any thread, not in a signal handler
#else
inline constexpr bool kCounts = false;
inline void Start(const std::string& /*title*/) {}
inline void Write() {}
#endif

// Said where such an emulator could be taken for one to use: in the log at its start and in the Home menu's build line. It is slower than any other.
#define KYTY_PROFILE_COUNTS_MARK "COUNTS FOR THE COMPILER (KYTY_PGO=COUNT), not a build to use"

} // namespace ProfileCounts
