// `kyty_emulator --qssr-check`, without a game running. What it writes are Kyty's own words, numbers and import codes, and of the library its build text and its
// checksum: never a byte of it, nor what it says itself.
#pragma once
#include <cstdio>
#include <string>
#include <string_view>

#include "graphics/picture/gpu/call.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "loader/symbolDatabase.h"

namespace Picture::Upscale::Qssr {

const char* Name(Taken::Step step);

// Loads the best copy, asks it for the size of a context at the usual output sizes, looks whether a context has a copy of the weights, has it write the
// commands of a few made-up pictures at each of these sizes and in each color space (dispatchLook.h), lets the library go, and keeps the sizes and whether the look was
// as it should be with the copy: without that QSSR does not start (host.h). The same for its own resizing to 4K, whose no only leaves that to Kyty. `functions` and what else has to be there: Module::Load. `walk`: LookAtDispatch. `kyty`: this build of Kyty, for ContextSizes. No GPU, no title.
// 0: all of it went well, or there is no copy.
// `missing`: only what the copy has no yes for (lookByItself.h); with the first yes there, the resizing alone, and that yes stays whatever comes of it.
int Check(const Store& store, const Loader::SymbolDatabase& functions, Gpu::CallWalk walk, const char* kyty, std::FILE* out, bool missing = false);
// Why it has left no answer, from all that such a process has written: the last failure it named, or what Kyty ended itself with. "": it has said nothing of that kind.
// Fit for a line of the log and for a row.
std::string WhyNoAnswer(std::string_view written);

} // namespace Picture::Upscale::Qssr
