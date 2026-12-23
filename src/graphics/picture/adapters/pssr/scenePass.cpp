#include "graphics/picture/adapters/pssr/scenePass.h"

#if defined(__linux__)
#include <unordered_map>

#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Pssr {
namespace {
// Asked at every dispatch of the game's: each shader is hashed once a thread. The map is emptied when it is full, since a game loads and
// unloads its code.
bool IsPass(const ScenePass& pass, uint64_t shader) {
	constexpr size_t                               kMaxShaders = 4096;
	thread_local std::unordered_map<uint64_t, bool> known;
	if (const auto it = known.find(shader); it != known.end()) return it->second;
	const uint64_t hash = Gpu::CodeHash64(shader);
	if (hash == 0) return false; // (not readable now: asked again)
	if (known.size() >= kMaxShaders) known.clear();
	return known.emplace(shader, hash == pass.shader_hash).first->second;
}
} // namespace

bool ReadProjection(const ScenePass& pass, uint64_t shader, uint64_t table, float (&projection)[16]) {
	if (pass.shader_hash == 0 || shader == 0 || table < 0x10000 || !IsPass(pass, shader)) return false;
	uint64_t constants = 0;
	return Gpu::TryRead(table + pass.constants, &constants, sizeof(constants)) == sizeof(constants) &&
	       Gpu::TryRead(constants + pass.projection, projection, sizeof(projection)) == sizeof(projection);
}

} // namespace Picture::Adapters::Pssr
#endif
