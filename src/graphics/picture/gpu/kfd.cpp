#include "graphics/picture/gpu/kfd.h"

#if defined(__linux__)
#include "graphics/picture/base/base.h"

#include <drm/amdgpu_drm.h>
#include <drm/drm.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/kfd_ioctl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <cerrno>
#include <cstring>

namespace Picture::Gpu {
namespace Prospero = Libs::Graphics::Prospero;
namespace {
constinit KfdOps g_ops;
} // namespace

void SetKfdOps(const KfdOps& ops) {
	g_ops = ops;
}

bool KfdBuffer::Create(uint64_t bytes, bool uncached) {
	if (g_ops.create == nullptr || !g_ops.create(bytes, uncached, &handle, &fd, &va, &kfd)) {
		return false;
	}
	size = bytes;
	void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		LogJson("{\"event\":\"error\",\"what\":\"mmap staging\",\"errno\":%d}", errno);
		return false;
	}
	cpu = static_cast<uint8_t*>(p);
	return true;
}

void KfdBuffer::Sync(bool start, bool read) const {
	dma_buf_sync s {};
	s.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | (read ? DMA_BUF_SYNC_READ : DMA_BUF_SYNC_RW);
	ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
}

namespace {
int KfdFd() {
	static const int kfd = open("/dev/kfd", O_RDWR | O_CLOEXEC); // the same KFD process as GemBacking's fd
	return kfd;
}
} // namespace

// Maps one of the server's shared textures (a DMA-BUF of RADV's) into this process's GPU VM through
// KFD, far above Kyty's own KFD allocations, and builds its T# from the image descriptor RADV keeps in
// the BO's metadata (ac_surface_compute_umd_metadata: [0] version, [1] vendor/device, [2..9] the
// descriptor with the base address cleared). Refuses anything compressed or not a plain 2D image.
bool ImportTexture(int fd, uint64_t va, uint64_t size, uint32_t format, uint32_t w, uint32_t h, ShaderTextureResource* out,
                   uint64_t* handle) {
	const int drm = g_ops.drm_fd != nullptr ? g_ops.drm_fd() : -1;
	const int kfd = KfdFd();
	if (drm < 0 || kfd < 0) {
		return false;
	}
	drm_prime_handle ph {};
	ph.fd = fd;
	if (ioctl(drm, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"prime import\",\"errno\":%d}", errno);
		return false;
	}
	drm_amdgpu_gem_metadata md {};
	md.handle = ph.handle;
	md.op     = AMDGPU_GEM_METADATA_OP_GET_METADATA;
	const int mr = ioctl(drm, DRM_IOCTL_AMDGPU_GEM_METADATA, &md);
	drm_gem_close gc {};
	gc.handle = ph.handle;
	ioctl(drm, DRM_IOCTL_GEM_CLOSE, &gc);
	if (mr != 0 || md.data.data_size_bytes < 40 || (md.data.data[0] != 1 && md.data.data[0] != 2) || (md.data.data[1] & 0xffffu) != 0x13fe) {
		LogJson("{\"event\":\"error\",\"what\":\"radv metadata\",\"bytes\":%u}", md.data.data_size_bytes);
		return false;
	}
	ShaderTextureResource t {};
	std::memcpy(t.fields, &md.data.data[2], 32);
	if (static_cast<uint32_t>(t.Format()) != format || t.Width5() + 1u != w || t.Height5() + 1u != h ||
	    t.Type() != Prospero::ImageType::kColor2D || t.MetaCompress() || t.LastLevel() != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"radv descriptor mismatch\",\"format\":%u,\"size\":[%u,%u],\"compress\":%d}",
		        static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u, t.MetaCompress() ? 1 : 0);
		return false;
	}
	kfd_ioctl_import_dmabuf_args a {};
	a.va_addr   = va;
	a.gpu_id    = g_ops.gpu_id();
	a.dmabuf_fd = static_cast<uint32_t>(fd);
	if (ioctl(kfd, AMDKFD_IOC_IMPORT_DMABUF, &a) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"kfd import dmabuf\",\"errno\":%d}", errno);
		return false;
	}
	uint32_t                         gpu = g_ops.gpu_id();
	kfd_ioctl_map_memory_to_gpu_args m {};
	m.handle               = a.handle;
	m.device_ids_array_ptr = reinterpret_cast<uintptr_t>(&gpu);
	m.n_devices            = 1;
	if (ioctl(kfd, AMDKFD_IOC_MAP_MEMORY_TO_GPU, &m) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"kfd map imported\",\"errno\":%d}", errno);
		kfd_ioctl_free_memory_of_gpu_args fr {};
		fr.handle = a.handle;
		ioctl(kfd, AMDKFD_IOC_FREE_MEMORY_OF_GPU, &fr);
		return false;
	}
	*handle     = a.handle;
	t.fields[0] = static_cast<uint32_t>(va >> 8u);
	t.fields[1] = (t.fields[1] & ~0xffu) | static_cast<uint32_t>((va >> 40u) & 0xffu);
	*out        = t;
	LogJson("{\"event\":\"hlx_texture\",\"va\":\"0x%llx\",\"bytes\":%llu,\"format\":%u,\"size\":[%u,%u],\"tile\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}",
	        static_cast<unsigned long long>(va), static_cast<unsigned long long>(size), format, w, h, static_cast<unsigned>(t.TileMode()),
	        t.fields[0], t.fields[1], t.fields[2], t.fields[3], t.fields[4], t.fields[5], t.fields[6], t.fields[7]);
	return true;
}

void FreeImports(const std::vector<uint64_t>& handles) {
	uint32_t gpu = g_ops.gpu_id != nullptr ? g_ops.gpu_id() : 0;
	for (const uint64_t h: handles) {
		kfd_ioctl_unmap_memory_from_gpu_args um {};
		um.handle               = h;
		um.device_ids_array_ptr = reinterpret_cast<uintptr_t>(&gpu);
		um.n_devices            = 1;
		ioctl(KfdFd(), AMDKFD_IOC_UNMAP_MEMORY_FROM_GPU, &um);
		kfd_ioctl_free_memory_of_gpu_args fr {};
		fr.handle = h;
		ioctl(KfdFd(), AMDKFD_IOC_FREE_MEMORY_OF_GPU, &fr);
	}
}

} // namespace Picture::Gpu
#endif
