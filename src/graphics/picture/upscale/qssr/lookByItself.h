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
	std::string why;            // what stands in the way of an answer, in the words of the process where it had any; it says nothing when the answer is in the store
	bool        failed = false; // the look broke the process, or had its time and came to no end: after a few of these nobody looks again (Store::LookFailed)
};
// One line of the log when a look was made, or could not be. `run` makes it and waits. `kyty`: this build. `available_mib`: of memory, now.
// Why a look that was begun, or could not begin, has left no answer. "": it has, or there was none to make now.
std::string LookByItself(const Store& store, const std::string& kyty, long available_mib, const std::function<LookEnd()>& run);
// The same, and when an untested copy got a no, the next in order at once, for that is now the best. Why the last look has left no answer.
std::string LookAtEach(const Store& store, const std::string& kyty, const std::function<long()>& available_mib, const std::function<LookEnd()>& run);
struct LookTime { // for that process
	int most_ms = 120'000;
	// Of the processor, by the end of that: then it is the look that does not end. With less the game beside it, which goes first, may have kept it from its end.
	int own_ms = 60'000;
};
// `run` for a game: `program`, which is Kyty's own, as another process.
LookEnd LookInAnotherProcess(const std::string& program, LookTime time = {});
// What that process gets of the game's environment, for its answer stays: where the store and the program's libraries are, and QSSR's own switches. Any other of
// Kyty's could make a no of a yes, and what else a game is started with (an overlay that Steam loads into it) has nothing to do there.
std::vector<std::string> LookEnvironment(std::vector<std::string> of);
// That process, about itself, before it does anything: the last to get the processor and the first to go when memory runs out, under a name of its own (tools take a
// process with the program's name for a game).
void BecomeTheLook();

} // namespace Picture::Upscale::Qssr
