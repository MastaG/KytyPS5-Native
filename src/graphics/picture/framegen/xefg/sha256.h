#pragma once
#include <cstdint>
#include <span>
#include <string>

namespace Picture::FrameGen::Xefg {

std::string Sha256(std::span<const uint8_t> bytes);

} // namespace Picture::FrameGen::Xefg
