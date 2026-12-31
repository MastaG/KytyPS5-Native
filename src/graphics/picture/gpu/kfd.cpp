#include "graphics/picture/gpu/kfd.h"

#if defined(__linux__)
#include <drm/amdgpu_drm.h>
#include <drm/drm.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/kfd_ioctl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <iterator>

namespace Picture::Gpu {
namespace {
constinit KfdOps g_ops; // constant-initialised: no initialiser of this file can run after SetKfdOps and undo it

// The process's KFD context: the same one the memory backend's own file refers to.
int KfdFd() {
	static const int fd = open("/dev/kfd", O_RDWR | O_CLOEXEC);
	return fd;
}
uint32_t GpuId() {
	return g_ops.gpu_id != nullptr ? g_ops.gpu_id() : 0;
}

// What the image's maker stored with it; no data when the kernel does not tell.
bool ReadMetadata(int drm, int fd, drm_amdgpu_gem_metadata* out) {
	drm_prime_handle prime {};
	prime.fd = fd;
	if (ioctl(drm, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"prime import\",\"errno\":%d}", errno);
		return false;
	}
	out->handle = prime.handle;
	out->op     = AMDGPU_GEM_METADATA_OP_GET_METADATA;
	if (ioctl(drm, DRM_IOCTL_AMDGPU_GEM_METADATA, out) != 0) out->data.data_size_bytes = 0;
	drm_gem_close close {};
	close.handle = prime.handle;
	ioctl(drm, DRM_IOCTL_GEM_CLOSE, &close);
	return true;
}
} // namespace

void SetKfdOps(const KfdOps& ops) {
	g_ops = ops;
}

OwnedBuffer::OwnedBuffer(OwnedBuffer&& from) noexcept
    : handle_(from.handle_), fd_(from.fd_), va_(from.va_), kfd_(from.kfd_), size_(from.size_), cpu_(from.cpu_), keep_(from.keep_) {
	from.Forget();
}

OwnedBuffer& OwnedBuffer::operator=(OwnedBuffer&& from) noexcept {
	if (this == &from) return *this;
	if (!keep_) Free();
	handle_ = from.handle_, fd_ = from.fd_, va_ = from.va_, kfd_ = from.kfd_, size_ = from.size_, cpu_ = from.cpu_, keep_ = from.keep_;
	from.Forget();
	return *this;
}

bool OwnedBuffer::Create(uint64_t bytes, bool uncached) {
	if (!keep_) Free();
	Forget();
	if (g_ops.create == nullptr || !g_ops.create(bytes, uncached, &handle_, &fd_, &va_, &kfd_)) {
		Forget(); // (it may have filled some of them)
		return false;
	}
	size_         = bytes;
	void* const p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
	if (p == MAP_FAILED) {
		LogJson("{\"event\":\"error\",\"what\":\"mmap staging\",\"errno\":%d}", errno);
		g_ops.free(handle_, fd_, kfd_); // (also when it was to be kept: nobody has seen it)
		Forget();
		return false;
	}
	cpu_ = static_cast<uint8_t*>(p);
	return true;
}

void OwnedBuffer::Free() {
	if (cpu_ == nullptr) return;
	munmap(cpu_, size_);
	g_ops.free(handle_, fd_, kfd_);
	Forget();
}

void OwnedBuffer::Forget() {
	handle_ = 0;
	fd_     = -1;
	va_ = kfd_ = size_ = 0;
	cpu_               = nullptr;
}

int OwnedBuffer::DupFd() const {
	return fcntl(fd_, F_DUPFD_CLOEXEC, 0);
}

uint64_t SyncFlags(bool start, bool read_only) {
	return (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | (read_only ? DMA_BUF_SYNC_READ : DMA_BUF_SYNC_RW);
}

void OwnedBuffer::Sync(bool start, bool read_only) const {
	dma_buf_sync s {};
	s.flags = SyncFlags(start, read_only);
	ioctl(fd_, DMA_BUF_IOCTL_SYNC, &s);
}

std::optional<Texture> TextureFromMetadata(std::span<const uint32_t> metadata, uint64_t va, uint32_t format, uint32_t w, uint32_t h) {
	constexpr uint32_t kThisGpu = 0x13fe; // the BC-250's PCI device: another GPU's T# would not mean the same
	if (metadata.size() < 10 || (metadata[0] != 1 && metadata[0] != 2) || (metadata[1] & 0xffffu) != kThisGpu) {
		LogJson("{\"event\":\"error\",\"what\":\"radv metadata\",\"bytes\":%u}", static_cast<unsigned>(metadata.size_bytes()));
		return std::nullopt;
	}
	Texture t {};
	std::memcpy(t.fields, &metadata[2], sizeof(t.fields));
	if (static_cast<uint32_t>(t.Format()) != format || t.Width5() + 1u != w || t.Height5() + 1u != h ||
	    t.Type() != Libs::Graphics::Prospero::ImageType::kColor2D || t.MetaCompress() || t.LastLevel() != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"radv descriptor mismatch\",\"format\":%u,\"size\":[%u,%u],\"compress\":%d}",
		        static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u, t.MetaCompress() ? 1 : 0);
		return std::nullopt;
	}
	t.fields[0] = static_cast<uint32_t>(va >> 8u);
	t.fields[1] = (t.fields[1] & ~0xffu) | static_cast<uint32_t>((va >> 40u) & 0xffu);
	return t;
}

std::optional<Imported> ImportImage(int fd, uint64_t va, uint64_t bytes, uint32_t format, uint32_t w, uint32_t h) {
	if (bytes > kImportRoom) {
		LogJson("{\"event\":\"error\",\"what\":\"image too large to import\",\"bytes\":%llu,\"size\":[%u,%u]}", static_cast<unsigned long long>(bytes), w, h);
		return std::nullopt;
	}
	const int drm = g_ops.drm_fd != nullptr ? g_ops.drm_fd() : -1;
	const int kfd = KfdFd();
	if (drm < 0 || kfd < 0) return std::nullopt;
	drm_amdgpu_gem_metadata metadata {};
	if (!ReadMetadata(drm, fd, &metadata)) return std::nullopt;
	const size_t words   = std::min<size_t>(metadata.data.data_size_bytes / 4u, std::size(metadata.data.data));
	const auto   texture = TextureFromMetadata({metadata.data.data, words}, va, format, w, h);
	if (!texture) return std::nullopt;

	uint32_t                     gpu = GpuId();
	kfd_ioctl_import_dmabuf_args dmabuf {};
	dmabuf.va_addr   = va;
	dmabuf.gpu_id    = gpu;
	dmabuf.dmabuf_fd = static_cast<uint32_t>(fd);
	if (ioctl(kfd, AMDKFD_IOC_IMPORT_DMABUF, &dmabuf) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"kfd import dmabuf\",\"errno\":%d}", errno);
		return std::nullopt;
	}
	kfd_ioctl_map_memory_to_gpu_args map {};
	map.handle               = dmabuf.handle;
	map.device_ids_array_ptr = reinterpret_cast<uintptr_t>(&gpu);
	map.n_devices            = 1;
	if (ioctl(kfd, AMDKFD_IOC_MAP_MEMORY_TO_GPU, &map) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"kfd map imported\",\"errno\":%d}", errno);
		kfd_ioctl_free_memory_of_gpu_args free {};
		free.handle = dmabuf.handle;
		ioctl(kfd, AMDKFD_IOC_FREE_MEMORY_OF_GPU, &free);
		return std::nullopt;
	}
	const auto& f = texture->fields;
	LogJson("{\"event\":\"hlx_texture\",\"va\":\"0x%llx\",\"bytes\":%llu,\"format\":%u,\"size\":[%u,%u],\"tile\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}",
	        static_cast<unsigned long long>(va), static_cast<unsigned long long>(bytes), format, w, h,
	        static_cast<unsigned>(texture->TileMode()), f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
	return Imported {dmabuf.handle, *texture};
}

void FreeImported(std::span<const uint64_t> handles) {
	uint32_t gpu = GpuId();
	for (const uint64_t handle: handles) {
		kfd_ioctl_unmap_memory_from_gpu_args unmap {};
		unmap.handle               = handle;
		unmap.device_ids_array_ptr = reinterpret_cast<uintptr_t>(&gpu);
		unmap.n_devices            = 1;
		ioctl(KfdFd(), AMDKFD_IOC_UNMAP_MEMORY_FROM_GPU, &unmap);
		kfd_ioctl_free_memory_of_gpu_args free {};
		free.handle = handle;
		ioctl(KfdFd(), AMDKFD_IOC_FREE_MEMORY_OF_GPU, &free);
	}
}

int WriterFence(int dma_buf) {
	dma_buf_export_sync_file ask {};
	ask.flags = DMA_BUF_SYNC_READ;
	ask.fd    = -1;
	return ioctl(dma_buf, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &ask) == 0 ? ask.fd : -1;
}

} // namespace Picture::Gpu
#endif
