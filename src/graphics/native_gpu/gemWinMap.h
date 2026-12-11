#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_GEMWINMAP_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_GEMWINMAP_H_

// (bc250) DRM_IOCTL_AMDGPU_BC250_WINMAP, from linux-cachyos-bc250 patch 0044 ("bc250-amdgpu-window-map"): batched CPU and
// GPU mappings of GEM buffer pieces into fixed address ranges ("windows"). One window is one VMA of the render node,
// created once over a guest range; a batch of MAP/UNMAP ops then changes its CPU page tables with one CPU TLB flush and
// its GPU page tables with one GPU TLB flush, instead of one mmap/mremap/munmap and one GEM_VA per piece.
//
// The uapi is copied here (Uapi below), so Kyty builds against stock kernel and libdrm headers; a kernel without the
// ioctl answers QUERY with EINVAL (or ENOTTY) and nothing else here is used. This header is the part with no GemBacking
// state: the uapi, the windows of one DRM file, their op queues, the CPU piece table and the counters. GemBacking
// (KYTY_AMM_WINMAP) decides what goes through a window and when a queue is submitted.

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <iterator>
#include <map>
#include <vector>

#include <sys/ioctl.h>
#include <sys/mman.h>

namespace Libs::Graphics::NativeGpu::WinMap {

namespace Uapi {
// include/uapi/drm/amdgpu_drm.h of linux-cachyos-bc250 (0044), version 1.
constexpr uint32_t kNr = 0x5B; // DRM_AMDGPU_BC250_WINMAP

constexpr uint32_t kOpQuery   = 0;
constexpr uint32_t kOpCreate  = 1;
constexpr uint32_t kOpDestroy = 2;
constexpr uint32_t kOpBatch   = 3;

constexpr uint32_t kMap   = 1; // AMDGPU_BC250_WINMAP_OP_MAP
constexpr uint32_t kUnmap = 2; // AMDGPU_BC250_WINMAP_OP_UNMAP

constexpr uint32_t kCpuRead     = 1u << 0u;
constexpr uint32_t kCpuWrite    = 1u << 1u;
constexpr uint32_t kCpuExec     = 1u << 2u;
constexpr uint32_t kCpuProtMask = 0x7u;
constexpr uint32_t kSkipCpu     = 1u << 8u;
constexpr uint32_t kSkipGpu     = 1u << 9u;

constexpr uint32_t kVersion    = 1;
constexpr uint32_t kMaxWindows = 16;
constexpr uint32_t kMaxOps     = 4096;
constexpr uint64_t kMaxSize    = 64ull << 30u;

// AMDGPU_VM_PAGE_READABLE | WRITEABLE | EXECUTABLE | AMDGPU_VM_MTYPE_MASK | AMDGPU_VM_PAGE_NOALLOC: the gpu_flags a MAP
// takes. AMDGPU_VM_PAGE_PRT is the only gpu_flags an UNMAP takes.
constexpr uint32_t kGpuMapFlags = (1u << 1u) | (1u << 2u) | (1u << 3u) | (0xfu << 5u) | (1u << 9u);
constexpr uint32_t kGpuPrt      = 1u << 4u;

struct Op {
	uint64_t va;
	uint64_t size;
	uint64_t offset;
	uint32_t handle;
	uint32_t op;
	uint32_t flags;
	uint32_t gpu_flags;
};
struct Query {
	uint32_t version;
	uint32_t enabled;
	uint32_t max_windows;
	uint32_t max_ops;
	uint64_t max_size;
	uint64_t max_pinned;
	uint64_t reserved[4];
};
struct Create {
	uint64_t va;
	uint64_t size;
	uint32_t flags;
	uint32_t window;
	uint64_t mmap_offset;
	uint64_t reserved[2];
};
struct Destroy {
	uint32_t window;
	uint32_t pad;
	uint64_t reserved[2];
};
struct Batch {
	uint64_t ops;
	uint32_t num_ops;
	uint32_t window;
	uint32_t flags;
	uint32_t vm_timeline_syncobj_out;
	uint64_t vm_timeline_point;
	uint32_t ops_done;
	uint32_t fail_index;
	uint64_t cpu_pages_mapped;
	uint64_t cpu_pages_unmapped;
	uint64_t reserved[2];
};
struct Args {
	uint32_t op;
	uint32_t pad;
	union {
		Query   query;
		Create  create;
		Destroy destroy;
		Batch   batch;
	} u;
};
static_assert(sizeof(Op) == 40 && sizeof(Query) == 64 && sizeof(Create) == 48 && sizeof(Destroy) == 24 &&
              sizeof(Batch) == 72 && sizeof(Args) == 80);

// DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_BC250_WINMAP, struct drm_amdgpu_bc250_winmap)
inline unsigned long Request() {
	return static_cast<unsigned long>(_IOWR('d', 0x40 + kNr, Args));
}
} // namespace Uapi

// The cpu_prot bits of a host protection (PROT_*): write and execute need read, so an execute-only or write-only page
// maps readable as well (the guest asked for less, never for more than the host gives elsewhere: GuestBackingStore maps
// every view read-write or read-write-execute).
inline uint32_t CpuProt(int prot) {
	if ((prot & (PROT_READ | PROT_WRITE | PROT_EXEC)) == 0) {
		return 0;
	}
	return Uapi::kCpuRead | ((prot & PROT_WRITE) != 0 ? Uapi::kCpuWrite : 0u) | ((prot & PROT_EXEC) != 0 ? Uapi::kCpuExec : 0u);
}
inline int HostProt(uint32_t cpu_prot) {
	return ((cpu_prot & Uapi::kCpuRead) != 0 ? PROT_READ : 0) | ((cpu_prot & Uapi::kCpuWrite) != 0 ? PROT_WRITE : 0) |
	       ((cpu_prot & Uapi::kCpuExec) != 0 ? PROT_EXEC : 0);
}

// What one window maps for the CPU, as Kyty asked for it (the kernel holds the same in its maple tree): enough to put
// every piece back with mmap if the window has to give its CPU side up (Windows::Eject). Entries exist only for mapped
// bytes: an unmap erases them and an eject clears the table, so it is bounded by what the guest has mapped in the window.
struct Piece {
	uint64_t end         = 0;
	uint64_t backing     = 0; // guest backing offset of the piece's first byte
	uint64_t inner       = 0; // offset in the buffer
	uint64_t bo_size     = 0;
	uint64_t mmap_offset = 0; // the buffer's DRM mmap offset (always valid buffers only)
	uint32_t handle      = 0;
	uint32_t prot        = 0; // cpu_prot bits; 0: kept but not mapped (PROT_NONE)
};
class PieceTable {
public:
	void Set(uint64_t va, uint64_t size, const Piece& piece) {
		Erase(va, size);
		Piece p = piece;
		p.end   = va + size;
		m_pieces.emplace(va, p);
	}
	void Erase(uint64_t va, uint64_t size) {
		Cut(va);
		Cut(va + size);
		m_pieces.erase(m_pieces.lower_bound(va), m_pieces.lower_bound(va + size));
	}
	// Sets the protection of the mapped bytes in [va, va + size) and calls cb(start, piece) for each piece there.
	template <typename Cb>
	void Protect(uint64_t va, uint64_t size, uint32_t prot, Cb&& cb) {
		Cut(va);
		Cut(va + size);
		for (auto it = m_pieces.lower_bound(va); it != m_pieces.end() && it->first < va + size; ++it) {
			it->second.prot = prot;
			cb(it->first, it->second);
		}
	}
	// cb(start, piece) for each piece overlapping [va, va + size), unclipped.
	template <typename Cb>
	void ForEach(uint64_t va, uint64_t size, Cb&& cb) const {
		auto it = m_pieces.upper_bound(va);
		if (it != m_pieces.begin() && std::prev(it)->second.end > va) {
			--it;
		}
		for (; it != m_pieces.end() && it->first < va + size; ++it) {
			cb(it->first, it->second);
		}
	}
	template <typename Cb>
	void ForEachAll(Cb&& cb) const {
		for (const auto& [start, piece]: m_pieces) {
			cb(start, piece);
		}
	}
	[[nodiscard]] bool RefersTo(uint64_t backing, uint64_t size) const {
		for (const auto& [start, p]: m_pieces) {
			const uint64_t len = p.end - start;
			if (p.backing < backing + size && backing < p.backing + len) {
				return true;
			}
		}
		return false;
	}
	[[nodiscard]] size_t Size() const { return m_pieces.size(); }
	void                 Clear() { m_pieces.clear(); }

private:
	void Cut(uint64_t at) {
		auto it = m_pieces.upper_bound(at);
		if (it == m_pieces.begin()) {
			return;
		}
		--it;
		if (it->first >= at || it->second.end <= at) {
			return;
		}
		Piece tail = it->second;
		const uint64_t delta = at - it->first;
		tail.backing += delta;
		tail.inner += delta;
		it->second.end = at;
		m_pieces.emplace(at, tail);
	}
	std::map<uint64_t, Piece> m_pieces;
};

// Fallback and pass-through reasons, counted and logged once each.
enum Reason : uint32_t {
	kEjectNonResident = 0, // a view of bytes with no always-valid GTT buffer (memfd: block not resident)
	kEjectCarve,           // a view of a display buffer's carve (VRAM, exported)
	kEjectExec,            // an executable piece in a window the kernel would not map executable
	kEjectCommit,          // a private (anonymous) commit inside a window
	kEjectBacking,         // a block under window views changes buffer (promotion, export, demotion, carve)
	kEjectBatch,           // the kernel refused a CPU batch (ENOSPC: pin or range limit; anything else)
	kPassFlags,            // GEM_VA page flags a window MAP does not take
	kPassHandle,           // GEM_VA of a buffer that is not always valid (carve, exported block, userptr)
	kPassKind,             // GEM_VA MAP/UNMAP (not REPLACE/CLEAR)
	kPassEdge,             // GEM_VA range not wholly inside windows
	kGpuOff,               // the kernel refused a GPU batch: GPU ops go back to GEM_VA
	kReasonCount
};
inline const char* ReasonName(uint32_t r) {
	static constexpr std::array<const char*, kReasonCount> names {
	    "non-resident", "carve", "exec", "private-commit", "backing-change", "cpu-batch",
	    "gpu-flags", "gpu-handle", "gpu-op-kind", "gpu-edge", "gpu-batch"};
	return r < names.size() ? names[r] : "?";
}

struct Stats {
	std::atomic<uint64_t> cpu_batches {0}, gpu_batches {0}, cpu_ops {0}, gpu_ops {0}, ioctl_ns {0}, retries {0};
	std::atomic<uint64_t> cpu_pages_mapped {0}, cpu_pages_unmapped {0};
	std::array<std::atomic<uint64_t>, kReasonCount> reasons {};
};

// The windows of one DRM file over one guest range: up to Uapi::kMaxWindows of at most max_size each, adjacent.
class Windows {
public:
	using IoctlFn = std::function<int(unsigned long request, void* arg)>; // 0 or -errno

	struct Window {
		uint64_t              va   = 0;
		uint64_t              size = 0;
		uint32_t              id   = 0;
		bool                  exec = false;     // mapped with PROT_EXEC
		std::atomic<bool>     cpu {false};      // the window VMA is there: CPU pieces go through it
		std::atomic<uint32_t> cpu_queued {0};   // ops in cpu_ops (read without the CPU lock by the fault handler)
		std::atomic<uint64_t> ejected {0};      // times the CPU side was given up (0 or 1)
		std::vector<Uapi::Op> cpu_ops;          // under GemBacking's CPU lock
		std::vector<Uapi::Op> gpu_ops;          // under GemBacking's m_lock
		PieceTable            pieces;           // under GemBacking's CPU lock
	};

	explicit Windows(IoctlFn ioctl): m_ioctl(std::move(ioctl)) {}

	// QUERY: 0 and *out filled on a kernel with the ioctl, -errno otherwise (EINVAL/ENOTTY: no such ioctl).
	static int Probe(const IoctlFn& ioctl, Uapi::Query* out) {
		Uapi::Args a {};
		a.op     = Uapi::kOpQuery;
		const int r = ioctl(Uapi::Request(), &a);
		if (r == 0) {
			*out = a.u.query;
		}
		return r;
	}

	// CREATE windows over [base, base + size) and, with `cpu`, mmap each over the placeholder already there (MAP_FIXED
	// replaces it in one step: no gap another mapping could take). False with `why` filled when nothing was set up.
	bool Open(uint64_t base, uint64_t size, bool cpu, int drm_fd, char* why, size_t why_size) {
		Uapi::Query q {};
		const int   pr = Probe(m_ioctl, &q);
		if (pr != 0) {
			std::snprintf(why, why_size, "QUERY failed (%s): kernel without DRM_IOCTL_AMDGPU_BC250_WINMAP", std::strerror(-pr));
			return false;
		}
		if (q.version < Uapi::kVersion || q.enabled == 0) {
			std::snprintf(why, why_size, "QUERY: version %u, enabled %u (amdgpu.bc250_winmap=0?)", q.version, q.enabled);
			return false;
		}
		m_max_ops       = q.max_ops != 0 ? std::min(q.max_ops, Uapi::kMaxOps) : Uapi::kMaxOps;
		const uint64_t chunk = q.max_size != 0 ? std::min(q.max_size, Uapi::kMaxSize) : Uapi::kMaxSize;
		const uint32_t limit = std::min<uint32_t>(q.max_windows != 0 ? q.max_windows : Uapi::kMaxWindows, Uapi::kMaxWindows);
		m_query              = q;
		for (uint64_t at = base; at < base + size; at += chunk) {
			if (m_count == limit) {
				std::snprintf(why, why_size, "range 0x%llx +0x%llx needs more than %u windows of 0x%llx", static_cast<unsigned long long>(base),
				              static_cast<unsigned long long>(size), limit, static_cast<unsigned long long>(chunk));
				Close();
				return false;
			}
			Uapi::Args a {};
			a.op            = Uapi::kOpCreate;
			a.u.create.va   = at;
			a.u.create.size = std::min(chunk, base + size - at);
			const int r     = m_ioctl(Uapi::Request(), &a);
			if (r != 0) {
				std::snprintf(why, why_size, "CREATE 0x%llx +0x%llx failed: %s", static_cast<unsigned long long>(at),
				              static_cast<unsigned long long>(a.u.create.size), std::strerror(-r));
				Close();
				return false;
			}
			Window& w = m_w[m_count++];
			w.va      = at;
			w.size    = a.u.create.size;
			w.id      = a.u.create.window;
			if (cpu && drm_fd >= 0) {
				void* const want = reinterpret_cast<void*>(at);
				void*       p    = ::mmap(want, w.size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_SHARED | MAP_FIXED, drm_fd,
				                          static_cast<off_t>(a.u.create.mmap_offset));
				w.exec = p == want;
				if (p != want) { // /dev mounted noexec: executable pieces then leave the window (kEjectExec)
					p = ::mmap(want, w.size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, drm_fd, static_cast<off_t>(a.u.create.mmap_offset));
				}
				if (p != want) {
					// MAP_FIXED failed before unmapping anything: the placeholder is still there. GPU-only window.
					std::fprintf(stderr, "[amm-winmap] window %u at 0x%llx: mmap failed (%s), GPU side only\n", w.id,
					             static_cast<unsigned long long>(at), std::strerror(errno));
				} else {
					w.cpu.store(true, std::memory_order_release);
				}
			}
		}
		m_base = base;
		m_end  = base + size;
		m_chunk = chunk;
		return m_count != 0;
	}

	// Gives the CPU sides back to PROT_NONE placeholders and destroys the windows (GPU mappings stay, as after GEM_VA).
	void Close() {
		for (uint32_t i = 0; i < m_count; i++) {
			Window& w = m_w[i];
			if (w.cpu.exchange(false)) {
				::mmap(reinterpret_cast<void*>(w.va), w.size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
			}
			Uapi::Args a {};
			a.op               = Uapi::kOpDestroy;
			a.u.destroy.window = w.id;
			m_ioctl(Uapi::Request(), &a);
			w.cpu_ops.clear();
			w.gpu_ops.clear();
			w.pieces.Clear();
		}
		m_count = 0;
	}

	[[nodiscard]] uint32_t Count() const { return m_count; }
	[[nodiscard]] uint32_t MaxOps() const { return m_max_ops; }
	[[nodiscard]] const Uapi::Query& Query() const { return m_query; }
	Window&                          At(uint32_t i) { return m_w[i]; }
	[[nodiscard]] const Window&      At(uint32_t i) const { return m_w[i]; }

	// The window holding `va`, -1 if none. Lock-free (the windows do not move once open).
	[[nodiscard]] int Find(uint64_t va) const {
		if (m_count == 0 || va < m_base || va >= m_end) {
			return -1;
		}
		const uint64_t i = (va - m_base) / m_chunk;
		return i < m_count ? static_cast<int>(i) : -1;
	}
	[[nodiscard]] bool Overlaps(uint64_t va, uint64_t size) const {
		return m_count != 0 && size != 0 && va < m_end && va + size > m_base;
	}
	[[nodiscard]] bool Covers(uint64_t va, uint64_t size) const {
		return size != 0 && Find(va) >= 0 && Find(va + size - 1) >= 0;
	}
	// cb(window index or -1, va, len, delta from `va`) for [va, va + size) split at window edges.
	template <typename Cb>
	void Split(uint64_t va, uint64_t size, Cb&& cb) const {
		uint64_t done = 0;
		while (done < size) {
			const uint64_t at = va + done;
			const int      i  = Find(at);
			uint64_t       len;
			if (i >= 0) {
				len = std::min(size - done, m_w[i].va + m_w[i].size - at);
			} else if (at < m_base) {
				len = std::min(size - done, m_base - at);
			} else {
				len = size - done;
			}
			cb(i, at, len, done);
			done += len;
		}
	}
	// True when some part of [va, va + size) lies in a window whose CPU side is on.
	[[nodiscard]] bool CpuTouches(uint64_t va, uint64_t size) const {
		bool any = false;
		Split(va, size, [&](int i, uint64_t, uint64_t, uint64_t) { any = any || (i >= 0 && m_w[i].cpu.load(std::memory_order_acquire)); });
		return any;
	}

	// BATCH of ops[0, n) on window `i`. EINTR, EAGAIN and ENOMEM leave [0, ops_done) applied and the rest in any state;
	// ops are idempotent (MAP replaces, UNMAP removes), so [ops_done, n) is sent again, up to 8 times. With `syncobj`
	// each attempt takes the next point of `*next_point` and *point is the last accepted one. 0 or -errno; *done: ops
	// applied for certain.
	int Submit(uint32_t i, const Uapi::Op* ops, uint32_t n, uint32_t flags, uint32_t syncobj, uint64_t* next_point,
	           uint64_t* point, uint32_t* done, uint32_t* fail_index, bool gpu) {
		*done  = 0;
		*point = 0;
		int r  = 0;
		for (int attempt = 0; attempt < 8 && *done < n; attempt++) {
			Uapi::Args a {};
			a.op                  = Uapi::kOpBatch;
			a.u.batch.ops         = reinterpret_cast<uint64_t>(ops + *done);
			a.u.batch.num_ops     = n - *done;
			a.u.batch.window      = m_w[i].id;
			a.u.batch.flags       = flags;
			a.u.batch.fail_index  = ~0u;
			if (syncobj != 0 && next_point != nullptr) {
				a.u.batch.vm_timeline_syncobj_out = syncobj;
				a.u.batch.vm_timeline_point       = ++*next_point;
			}
			struct timespec t0 {}, t1 {};
			clock_gettime(CLOCK_MONOTONIC, &t0);
			r = m_ioctl(Uapi::Request(), &a);
			clock_gettime(CLOCK_MONOTONIC, &t1);
			const int64_t ns = (t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec);
			stats.ioctl_ns.fetch_add(static_cast<uint64_t>(ns > 0 ? ns : 0), std::memory_order_relaxed);
			(gpu ? stats.gpu_batches : stats.cpu_batches).fetch_add(1, std::memory_order_relaxed);
			stats.cpu_pages_mapped.fetch_add(a.u.batch.cpu_pages_mapped, std::memory_order_relaxed);
			stats.cpu_pages_unmapped.fetch_add(a.u.batch.cpu_pages_unmapped, std::memory_order_relaxed);
			if (r == 0) {
				(gpu ? stats.gpu_ops : stats.cpu_ops).fetch_add(n - *done, std::memory_order_relaxed);
				*done = n;
				*point = a.u.batch.vm_timeline_point;
				return 0;
			}
			const uint32_t applied = std::min(a.u.batch.ops_done, n - *done);
			(gpu ? stats.gpu_ops : stats.cpu_ops).fetch_add(applied, std::memory_order_relaxed);
			*done += applied;
			*fail_index = a.u.batch.fail_index == ~0u ? ~0u : *done - applied + a.u.batch.fail_index;
			if (r != -EINTR && r != -EAGAIN && r != -ENOMEM) {
				return r;
			}
			stats.retries.fetch_add(1, std::memory_order_relaxed);
		}
		return *done == n ? 0 : r;
	}

	Stats stats;

private:
	IoctlFn                                     m_ioctl;
	std::array<Window, Uapi::kMaxWindows>       m_w;
	uint32_t                                    m_count   = 0;
	uint32_t                                    m_max_ops = Uapi::kMaxOps;
	uint64_t                                    m_base    = 0;
	uint64_t                                    m_end     = 0;
	uint64_t                                    m_chunk   = Uapi::kMaxSize;
	Uapi::Query                                 m_query {};
};

} // namespace Libs::Graphics::NativeGpu::WinMap

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_GEMWINMAP_H_
