// Kyty's own look at a stored copy of the QSSR library, once, so that nobody has to call `kyty_emulator --qssr-check`.
//
// At the start of a game, behind the one that takes its library, on a thread that nothing waits for. The look itself is made by another process, this program once
// more, at the lowest priority: Sony's code then runs for the first time where a crash of it, or its few hundred MiB, are not the game's. It ends with the game. Until
// its answer is in the store the host does without (host.h). It is made when a yes is missing, and again by another build of Kyty or another rule (Store::BeginLook).
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "graphics/picture/upscale/qssr/library.h"

namespace Picture::Upscale::Qssr {

// The word behind --qssr-check with which that process is started (Check's `missing`).
inline constexpr const char* kMissingOnly = "missing";

struct LookEnd {
	std::string why;            // there was no look, or not a whole one; empty: it has ended by itself
	bool        failed = false; // by its own doing, a crash or no end: after a few of these nobody looks again (Store::LookFailed)
};
// One line of the log when a look was made, or could not be. `run` makes it and waits. `kyty`: this build. `available_mib`: of memory, now.
void LookByItself(const Store& store, const std::string& kyty, long available_mib, const std::function<LookEnd()>& run);
// `run` for a game: `program`, which is Kyty's own, as another process, two minutes at most.
LookEnd LookInAnotherProcess(const std::string& program);
// What that process gets of the game's environment, for its answer stays: where the store and the program's libraries are, and QSSR's own switches. Any other of
// Kyty's could make a no of a yes, and what else a game is started with (an overlay that Steam loads into it) has nothing to do there.
std::vector<std::string> LookEnvironment(std::vector<std::string> of);
// That process, about itself, before it does anything: the last to get the processor and the first to go when memory runs out, under a name of its own (tools take a
// process with the program's name for a game).
void BecomeTheLook();

} // namespace Picture::Upscale::Qssr
