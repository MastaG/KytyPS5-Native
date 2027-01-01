// GPU memory that is not the game's: the buffers Kyty makes for itself, and the images the upscaler's helper process made.
// Both go through KFD, amdgpu's compute interface: memory it maps stays valid without being listed at each submission.
#pragma once
#include <cstdint>
#include <optional>
#include <span>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Gpu {

// What the emulator's memory backend does for this module. `create` takes the backend's lock, and `create` and `free` both make kernel
// calls that can wait for the GPU: never on a thread that translates, marks or presents.
struct KfdOps {
	bool (*create)(uint64_t bytes, bool uncached, uint32_t* handle, int* fd, uint64_t* va, uint64_t* kfd) = nullptr;
	void (*free)(uint32_t handle, int fd, uint64_t kfd) = nullptr; // closes fd too
	int (*drm_fd)()                                     = nullptr; // -1: no backend
	uint32_t (*gpu_id)()                                = nullptr;
};
// Before any other thread uses this module; safe from a static initialiser.
void SetKfdOps(const KfdOps& ops);

// One buffer, mapped for the CPU and the GPU.
class OwnedBuffer {
public:
	OwnedBuffer() = default;
	~OwnedBuffer() {
		if (!keep_) Free(); // (a kept one stays usable: threads that run on during exit() still ask for its address)
	}
	OwnedBuffer(OwnedBuffer&& from) noexcept; // `from` has none afterwards; whether it keeps what it makes stays with both
	OwnedBuffer(const OwnedBuffer&)            = delete;
	OwnedBuffer& operator=(const OwnedBuffer&) = delete;
	OwnedBuffer& operator=(OwnedBuffer&& from) noexcept; // it frees what it had, unless that is to be kept

	// False: refused. `uncached`: GPU caches pass it by, for what the CPU rewrites while the GPU runs. One it had is released first.
	bool Create(uint64_t bytes, bool uncached);
	// From now on no buffer of this object is unmapped or freed. For an owner that cannot tell when the GPU or the presenter has read it
	// for the last time: freeing it too early is a GPU page fault.
	void Keep() { keep_ = true; }
	// Gives it back now, a kept one too: for an owner that does know. Nothing when there is none.
	void Free();

	[[nodiscard]] uint8_t* Cpu() const { return cpu_; }
	[[nodiscard]] uint64_t Va() const { return va_; }
	[[nodiscard]] uint64_t Size() const { return size_; }
	[[nodiscard]] int      DupFd() const; // a DMA-BUF file of it for another driver; the caller closes it; -1: none
	// Around CPU access to a cached buffer (start, then end): the kernel makes both sides see the same bytes.
	void Sync(bool start, bool read_only) const;

private:
	void Forget();

	uint32_t handle_ = 0;
	int      fd_     = -1;
	uint64_t va_ = 0, kfd_ = 0, size_ = 0;
	uint8_t* cpu_  = nullptr;
	bool     keep_ = false;
};

// What OwnedBuffer::Sync asks of the kernel (the flags of DMA_BUF_IOCTL_SYNC).
uint64_t SyncFlags(bool start, bool read_only);

struct Imported {
	uint64_t handle = 0; // for FreeImported
	Texture  texture {};
};
// The address space a caller leaves for each image it imports; a larger one is refused, it would lie over the next.
inline constexpr uint64_t kImportRoom = 256 * kMiB;
// Maps an image of another process (`fd`, a DMA-BUF made by RADV) at `va`, an address of the caller's choice with kImportRoom bytes that
// nothing else uses. Nothing when it is not the image asked for; the log says what it was.
std::optional<Imported> ImportImage(int fd, uint64_t va, uint64_t bytes, uint32_t format, uint32_t w, uint32_t h);
// The caller knows that the GPU is done with them.
void FreeImported(std::span<const uint64_t> handles);
// What a reader of the memory behind a DMA-BUF has to wait for now, its writers' jobs, as a sync_file. -1: the kernel does not say (errno).
int WriterFence(int dma_buf);

// The T# that RADV stores with an image, with `va` as its address. Nothing unless it describes a plain w x h image of `format`: 2D, one
// level, no compression. (`metadata`, as amdgpu gives it back: [0] version, [1] vendor and device, [2..9] the T# without its address.)
std::optional<Texture> TextureFromMetadata(std::span<const uint32_t> metadata, uint64_t va, uint32_t format, uint32_t w, uint32_t h);

} // namespace Picture::Gpu
