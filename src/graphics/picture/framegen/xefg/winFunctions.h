#pragma once
#include <string_view>

namespace Picture::FrameGen::Xefg {

[[nodiscard]] const void* FindWinFunction(std::string_view name);
[[nodiscard]] const void* FindWinStream(std::string_view name);

} // namespace Picture::FrameGen::Xefg
