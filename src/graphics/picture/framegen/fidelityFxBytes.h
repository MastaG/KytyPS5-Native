// How much memory FidelityFX takes for frames of a size, before anything is made: its images as the SDK's source lists them (3rdparty/
// fidelityfx, ...Create), held against what it really allocates by picture_generator_tests. No Vulkan.
#pragma once
#include "graphics/picture/base/base.h"

namespace Picture::FrameGen {

// An image on this board: whole blocks of 64 KiB. `mips`: with all smaller levels.
uint64_t ImageBytes(Size size, uint32_t pixel_bytes, bool mips = false);

// Optical flow between pictures of `size`, with the vectors that come out, without the picture itself.
uint64_t OpticalFlowBytes(Size size);

// Frame interpolation into frames of `frame`, with depth and motion of at most `guides`, with the three images it shares with its caller.
uint64_t InterpolationBytes(Size frame, Size guides);

// The backend for so many contexts: its bookkeeping in the process (without the few KiB of the device's extension names), and the buffer its
// constants go through.
uint64_t BackendBytes(uint32_t contexts);

} // namespace Picture::FrameGen
