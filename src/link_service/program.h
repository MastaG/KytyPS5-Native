#ifndef EMULATOR_SRC_LINK_SERVICE_PROGRAM_H_
#define EMULATOR_SRC_LINK_SERVICE_PROGRAM_H_

#include <cstdint>
#include <string>
#include <vector>

namespace Libs::LinkService {

// Runs a program with these words, never through a shell, and waits for its end: `most_ms` at most, then it is ended. Its status, or -1; `out`: the first of what it says.
int RunProgram(const std::vector<std::string>& words, int most_ms, std::string* out = nullptr);

// When a process has begun, in the system's own ticks since the start of the machine; 0: there is none with this number. Another one that gets the number later has another.
[[nodiscard]] uint64_t BeganAt(int process);
// Those whose parent it is.
[[nodiscard]] std::vector<int> ChildrenOf(int process);

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_PROGRAM_H_
