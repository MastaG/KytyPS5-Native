#include "graphics/picture/adapters/pssr/scenePass.h"

#if defined(__linux__)
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Pssr {

bool SceneProjection::Read(uint64_t shader, uint64_t table, float (&projection)[16]) {
	if (pass_.shader_hash == 0 || shader == 0 || table < 0x10000) return false;
	if (!is_pass_.Of(shader, [this](uint64_t, uint64_t hash) { return hash == pass_.shader_hash; }).value_or(false)) return false;
	uint64_t constants = 0;
	return Gpu::TryRead(table + pass_.constants, &constants, sizeof(constants)) == sizeof(constants) &&
	       Gpu::TryRead(constants + pass_.projection, projection, sizeof(projection)) == sizeof(projection);
}

} // namespace Picture::Adapters::Pssr
#endif
