// `kyty_emulator --qssr-check`, without a game running. What it writes are Kyty's own words, numbers and import codes, and of the library its build text and its
// checksum: never a byte of it, nor what it says itself.
#pragma once
#include <cstdio>

#include "graphics/picture/gpu/call.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "loader/symbolDatabase.h"

namespace Picture::Upscale::Qssr {

const char* Name(Taken::Step step);

// Loads the best copy, asks it for the size of a context at the usual output sizes, looks whether a context has a copy of the weights, has it write the
// commands of a few made-up pictures at each of these sizes and in each color space (dispatchLook.h), lets the library go, and keeps the sizes and whether the look was
// as it should be with the copy: without that QSSR does not start (host.h). `functions` and what else has to be there: Module::Load. `walk`: LookAtDispatch. `kyty`: this build of Kyty, for ContextSizes. No GPU, no title.
// 0: all of it went well, or there is no copy.
int Check(const Store& store, const Loader::SymbolDatabase& functions, Gpu::CallWalk walk, const char* kyty, std::FILE* out);

} // namespace Picture::Upscale::Qssr
