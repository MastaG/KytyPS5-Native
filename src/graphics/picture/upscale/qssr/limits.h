// Which sizes the QSSR library takes. Known before there is a frame, so the menu asks here as well.
#pragma once
#include "graphics/picture/base/base.h"

namespace Picture::Upscale::Qssr {

inline constexpr Size     kLargestOutput      = {3840, 2160};
inline constexpr uint32_t kOutputSideMultiple = 8;
inline constexpr uint32_t kMostScale          = 5; // of each side

constexpr bool MakesOutput(Size output) {
	return output.w != 0 && output.h != 0 && output.w <= kLargestOutput.w && output.h <= kLargestOutput.h && output.w % kOutputSideMultiple == 0 && output.h % kOutputSideMultiple == 0;
}
// From so many lines to that many.
constexpr bool TooFewLines(uint32_t render, uint32_t output) {
	return render != 0 && render * kMostScale < output;
}

} // namespace Picture::Upscale::Qssr
