// MAKO FG's model as files: weights.bin and transport.spv (by Eugenio Segala, CC BY-NC 4.0; generator.h has the terms), read, checked and
// made ready for the GPU. Only the files' formats are Kyty's knowledge; Kyty ships neither file. No Vulkan.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Picture::FrameGen::Mako {

// weights.bin: "MFGTVQ", u16, u32 count, then per tensor: u32 name length, name, 4 u32 fields, f0*f1 weights, f1 biases. MAKO FG V1.33
// has mixture.0 (22, 8) and mixture.2 (8, 3): 211 floats, which the shaders read in file order.
constexpr size_t                  kWeights = 211;
std::optional<std::vector<float>> ParseWeights(std::span<const uint8_t> file, std::string* why);

// The storage image transport.spv writes (binding 0) is declared rgba8; for HDR10 frames the format word becomes another (a SPIR-V image
// format). Returns the number of image types changed (1 for V1.33).
constexpr uint32_t kSpirvRgb10A2 = 11;
int                PatchStorageFormat(std::vector<uint32_t>* words, uint32_t format);

struct Model {
	std::vector<float>    weights;
	std::vector<uint32_t> transport_sdr, transport_hdr; // the compositor, writing rgba8 and rgb10a2
	std::string           origin;                       // the files, for the log line that credits them
};
// Both files from `dir`. Empty: `why` says what is wrong, as text for the player.
std::optional<Model> LoadModel(const std::string& dir, std::string* why);

} // namespace Picture::FrameGen::Mako
