// The projection of the scene on the PSSR route: the packet carries no camera, but a pass that the game runs before it has the matrix.
#pragma once
#include <cstdint>

#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters::Pssr {

class SceneProjection {
public:
	explicit SceneProjection(const Facts::ScenePass& pass): pass_(pass) {}

	// The matrix, 16 floats column by column, when the dispatch of `shader` with the descriptor table `table` is that pass and it can be read
	// now. Any thread, for every dispatch of the game's.
	bool Read(uint64_t shader, uint64_t table, float (&projection)[16]);

private:
	const Facts::ScenePass   pass_;
	Gpu::ShaderClasses<bool> is_pass_ {4096};
};

} // namespace Picture::Adapters::Pssr
