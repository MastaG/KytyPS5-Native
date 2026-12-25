// The pass that puts the scene and the effects made from it together, between the game's TAA and its last pass.
//
// An upscaler at the last pass wants the scene as the game drew it, each frame with another jitter. The effects (glow, exposure, depth of field) are made for
// the TAA's result: from the raw scene the glow of every small light changes with the jitter, and the upscaler takes that for the picture. So the TAA runs,
// all of the game's passes read what it wrote, and in this one draw the scene is the raw one instead.
#pragma once
#include <array>
#include <cstdint>
#include <optional>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters::Composite {

class EffectsPassShader {
public:
	bool Is(uint64_t shader, const Facts::EffectsPass& pass); // false as well while the shader cannot be read

private:
	Gpu::ShaderClasses<bool> is_pass_ {4096};
};

// Whether the pass can read the TAA's input where it reads the TAA's result: one size, one format, and an exposure of 1, for the TAA applies it.
bool RawSceneFits(const CapturedFrame& taa);

struct EffectsTable { // what the draw reads its images through
	std::array<uint32_t, Facts::EffectsPass::kMostTable / 4> words {};
	Gpu::Texture                                              scene {};
};
std::optional<EffectsTable> ReadEffectsTable(const uint32_t* ud, uint32_t have, const Facts::EffectsPass& pass); // nothing: not readable now
// A copy of it with `scene` as the scene, for the user data pair pass.user_data: its address.
uint64_t WriteEffectsTable(const Gpu::ControlPage& page, uint32_t slot, const EffectsTable& table, const Facts::EffectsPass& pass, const Gpu::Texture& scene);

} // namespace Picture::Adapters::Composite
