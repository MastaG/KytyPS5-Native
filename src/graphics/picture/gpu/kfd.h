// Buffers in the GPU's address space: Kyty's own, and images another process made.
#pragma once
#include <cstdint>
#include <vector>

#include "graphics/shader/shaderBindings.h"

namespace Picture::Gpu {
using Libs::Graphics::ShaderTextureResource;

// What GemBacking does for these; filled by the front before the first use. `create` takes GemBacking's lock.
struct KfdOps {
	bool (*create)(uint64_t bytes, bool uncached, uint32_t* handle, int* fd, uint64_t* va, uint64_t* kfd) = nullptr;
	int (*drm_fd)()      = nullptr;
	uint32_t (*gpu_id)() = nullptr;
};
void SetKfdOps(const KfdOps& ops);

struct KfdBuffer {
	uint32_t handle = 0;
	int      fd     = -1;
	uint64_t va = 0, kfd = 0, size = 0;
	uint8_t* cpu = nullptr;
	bool     Create(uint64_t bytes, bool uncached);
	void     Sync(bool start, bool read) const;
};

bool ImportTexture(int fd, uint64_t va, uint64_t size, uint32_t format, uint32_t w, uint32_t h, ShaderTextureResource* out,
                   uint64_t* handle);
void FreeImports(const std::vector<uint64_t>& handles);

} // namespace Picture::Gpu
