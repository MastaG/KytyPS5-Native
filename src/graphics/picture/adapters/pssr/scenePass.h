// The projection of the scene on the PSSR route: the packet carries no camera, but a pass that the game runs before it has the matrix.
#pragma once
#include <cstdint>

#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters::Pssr {

struct ScenePass { // where the matrix is, found in a capture of the title
	uint64_t shader_hash = 0; // of a compute shader; 0: not known for this title
	uint32_t constants   = 0; // the offset of the pointer to its constants in the table that the user data points to
	uint32_t projection  = 0; // the offset of the matrix in the constants
};

class SceneProjection {
public:
	explicit SceneProjection(const ScenePass& pass): pass_(pass) {}

	// The matrix, 16 floats column by column, when the dispatch of `shader` with the descriptor table `table` is that pass and it can be read
	// now. Any thread, for every dispatch of the game's.
	bool Read(uint64_t shader, uint64_t table, float (&projection)[16]);

private:
	const ScenePass          pass_;
	Gpu::ShaderClasses<bool> is_pass_ {4096};
};

} // namespace Picture::Adapters::Pssr
