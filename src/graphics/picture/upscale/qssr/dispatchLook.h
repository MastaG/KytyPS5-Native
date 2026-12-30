// What a dispatch of the QSSR library does, seen on the processor alone: a part of `kyty_emulator --qssr-check`.
//
// The library writes commands for made-up images; it never looks at one, and no GPU runs anything. What it leaves behind answers where the numbers of a picture
// are: in its commands, or in the context, where the next picture would write over them (host.h stands on the first). What the GPU would write for a picture's
// commands (labels, fills) the look writes in its place, so that the processor is seen when it takes a label back that the GPU still needs.
#pragma once
#include <cstdint>
#include <cstdio>
#include <span>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/call.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "graphics/picture/upscale/qssr/module.h"

namespace Picture::Upscale::Qssr {

struct Difference { // of two pieces of memory of one size
	uint64_t    bytes = 0, places = 0; // that differ; a place ends where 16 bytes and more are alike
	uint64_t    first = 0, last = 0;   // of those bytes, from the beginning
	friend bool operator==(const Difference&, const Difference&) = default;
};
Difference Compare(std::span<const uint8_t> a, std::span<const uint8_t> b);

// The lowest place in the memory [at, at + bytes) that these commands name, from its beginning; `bytes`: they name none. An address stands in two words after each
// other, as it is, or without its last 8 bits, as in the description of an image.
uint64_t LowestNamed(std::span<const uint8_t> commands, uint64_t at, uint64_t bytes);

// For each of these output sizes, in each color space: makes a context and commands for a few pictures, and writes a line for each thing it finds: numbers and Kyty's
// own words, nothing of the library's. False, if only at one of them: a picture was refused that should not be, or taken that should not be, its commands are none
// that the translator takes (`walk`, which also says what they write), or the numbers of a picture are not where the host takes them to be. Then the host does not
// start (host.h).
bool LookAtDispatch(const Module& module, std::span<const Size> outputs, Gpu::CallWalk walk, std::FILE* out);
// The same for contexts for `output` with each of these networks. False: the host leaves the resizing to Kyty.
bool LookAtResizing(const Module& module, Size output, std::span<const Size> networks, Gpu::CallWalk walk, std::FILE* out);

} // namespace Picture::Upscale::Qssr
