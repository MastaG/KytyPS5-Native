// The number in the names of a dump's files, for the generators' diagnostic dumps.
#pragma once
#include <string>

namespace Picture::FrameGen {

// The first number nobody has: `name(n)` is not in `dir` yet, and is made there, empty, so that nobody else takes it. Generators come and go
// with the player's choice and the free memory, and a dump of the one before may still be on its way to disk. -1: `dir` cannot be written to.
int ClaimDumpNumber(const std::string& dir, std::string (*name)(int n));

} // namespace Picture::FrameGen
