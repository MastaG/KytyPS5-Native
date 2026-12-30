// One picture for the QSSR library: what goes in, whether the library can take it, and the structure that it reads.
//
// Pure functions. The library checks nearly all of this itself and answers with a number; Kyty asks first, for a reason in words, and so that a value that no
// title has sent yet does not get into Sony's code. What only the library knows (which formats an input may have) is left to its answer.
#pragma once
#include <cstdint>
#include <string>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/inFrame.h"
#include "libs/mfsr2Parameters.h"

namespace Picture::Upscale::Qssr {

using Inputs = InFramePicture;

inline constexpr Size     kLargestOutput      = {3840, 2160};
inline constexpr uint32_t kOutputSideMultiple = 8;
inline constexpr uint32_t kMostScale          = 5; // of each side

// Whether there can be a context for this output; empty: yes.
std::string OutputTrouble(Size output);
// The same for one whose network makes `network`, and a filter of the library's the output from it.
std::string NetworkTrouble(Size network, Size output);
// Why a context for `output`, with such a network, cannot take this picture; empty: it can.
std::string Trouble(const Inputs& in, Size output, Size network);
inline std::string Trouble(const Inputs& in, Size output) { return Trouble(in, output, output); }

// What the library reads. It points into `in`, which has to stay until the call is over.
Libs::LibPsml::Mfsr2::DispatchParameters ParametersOf(const Inputs& in, bool reset);

} // namespace Picture::Upscale::Qssr
