// CPU-only integration regression: exercise the real GemBacking mapping methods
// with DRM ioctls replaced at link time. No render node, GPU submission or
// kernel settings are used.
#include "graphics/native_gpu/gemBacking.h"

#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <cstdarg>
#include <future>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace std::chrono_literals;
using Libs::Graphics::NativeGpu::GemBacking;

static std::promise<void> fence_entered, release_fence;
static auto fence_release = release_fence.get_future();
static std::atomic<bool> block_fence{false};
// A second blocked wait (txjc's #66 cases, in the KYTY_GEM_PENDING_INDEX child).
static std::promise<void> fence_entered2, release_fence2;
static auto fence_release2 = release_fence2.get_future();
static std::atomic<bool> block_fence2{false};
static std::atomic<unsigned> fence_calls{0};
static std::atomic<uint64_t> fence_point{0}; // the point the last wait asked for
static std::atomic<int> vm_flush_errno{0};
static std::atomic<unsigned> vm_flush_calls{0};
static std::mutex bo_sizes_mutex;
static std::unordered_map<uint32_t, uint64_t> bo_sizes;

extern "C" int __wrap_ioctl(int, unsigned long request, ...) {
  va_list args;
  va_start(args, request);
  void *argument = va_arg(args, void *);
  va_end(args);
  if (request == DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT) {
    ++fence_calls;
    fence_point = *reinterpret_cast<const uint64_t *>(
        static_cast<drm_syncobj_timeline_wait *>(argument)->points);
    if (block_fence.exchange(false)) {
      fence_entered.set_value();
      fence_release.wait();
    } else if (block_fence2.exchange(false)) {
      fence_entered2.set_value();
      fence_release2.wait();
    }
  } else if (request == DRM_IOCTL_AMDGPU_GEM_USERPTR) {
    static std::atomic<uint32_t> handle{100};
    static_cast<drm_amdgpu_gem_userptr *>(argument)->handle =
        handle.fetch_add(1, std::memory_order_relaxed);
  } else if (request == DRM_IOCTL_AMDGPU_GEM_CREATE) {
    auto *c = static_cast<union drm_amdgpu_gem_create *>(argument);
    const uint64_t bo_size = c->in.bo_size;
    static std::atomic<uint32_t> gem_handle{1000};
    const uint32_t h = gem_handle.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard<std::mutex> lk(bo_sizes_mutex);
      bo_sizes[h] = bo_size;
    }
    c->out.handle = h;
  } else if (request == DRM_IOCTL_AMDGPU_GEM_MMAP) {
    static_cast<union drm_amdgpu_gem_mmap *>(argument)->out.addr_ptr = 0;
  } else if (request == DRM_IOCTL_AMDGPU_GEM_OP) {
    auto *op = static_cast<struct drm_amdgpu_gem_op *>(argument);
    if (op->op == AMDGPU_GEM_OP_GET_GEM_CREATE_INFO) {
      auto *info = reinterpret_cast<struct drm_amdgpu_gem_create_in *>(
          static_cast<uintptr_t>(op->value));
      info->domains = AMDGPU_GEM_DOMAIN_VRAM;
      info->domain_flags = AMDGPU_GEM_CREATE_EXPLICIT_SYNC;
    }
  } else if (request == DRM_IOCTL_PRIME_HANDLE_TO_FD) {
    auto *p = static_cast<struct drm_prime_handle *>(argument);
    uint64_t bo_size = GemBacking::BlockSize();
    {
      std::lock_guard<std::mutex> lk(bo_sizes_mutex);
      if (const auto it = bo_sizes.find(p->handle); it != bo_sizes.end()) {
        bo_size = it->second;
      }
    }
    const int fd = ::memfd_create("mock-prime-bo", MFD_CLOEXEC);
    if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(bo_size)) != 0) {
      if (fd >= 0) {
        ::close(fd);
      }
      errno = ENOMEM;
      return -1;
    }
    p->fd = fd;
  } else if (request == DRM_IOCTL_GEM_CLOSE) {
    const auto *c = static_cast<struct drm_gem_close *>(argument);
    std::lock_guard<std::mutex> lk(bo_sizes_mutex);
    bo_sizes.erase(c->handle);
  } else if (request == DRM_IOCTL_AMDGPU_VM) {
    auto *vm = static_cast<union drm_amdgpu_vm *>(argument);
    if (vm->in.op == GemBacking::kVmOpBc250Flush) {
      ++vm_flush_calls;
      const int err = vm_flush_errno.load(std::memory_order_relaxed);
      if (err != 0) {
        errno = err;
        return -1;
      }
      vm->out.flags = 0;
    }
  }
  return 0;
}

static void Check(bool ok, const char *message) {
  if (!ok) {
    std::fprintf(stderr, "NativeGpuMappingSyncTests: %s\n", message);
    std::abort();
  }
}

namespace Libs::Graphics::NativeGpu {
struct GemBackingMappingTest {
  static uint64_t VaPoint(const GemBacking &g) { return g.m_va_point; }
  // Holds the backing lock on another thread until the returned promise is set.
  static std::thread HoldLock(GemBacking &g, std::promise<void> &held,
                              std::shared_future<void> release) {
    return std::thread([&g, &held, release] {
      std::lock_guard<TimedMutex> lock(g.m_lock);
      held.set_value();
      release.wait();
    });
  }
  static size_t DmabufKnown(const GemBacking &g) {
    std::lock_guard<std::mutex> lock(g.m_dmabuf_known_mutex);
    return g.m_dmabuf_known.size();
  }
  static bool HasPending(const GemBacking &g) {
    std::lock_guard<TimedMutex> lock(g.m_lock);
    return g.m_has_pending || !g.m_pending_direct.empty() ||
           !g.m_pending_external.empty();
  }
  static bool PromoteBlock(GemBacking &g, uint64_t index,
                           bool exportable = false) {
    std::lock_guard<TimedMutex> lock(g.m_lock);
    return g.PromoteBlockUnlocked(index, exportable);
  }
  static bool DemoteBlock(GemBacking &g, uint64_t index) {
    std::lock_guard<TimedMutex> lock(g.m_lock);
    return g.DemoteBlockUnlocked(index);
  }
  // A mapping call whose VaSync settles when it leaves (a promotion, a carve, an
  // aperture change): one page-table update, no publication after it.
  static uint64_t CallSettlingAtEnd(GemBacking &g) {
    std::lock_guard<TimedMutex> lock(g.m_lock);
    GemBacking::VaSync va_sync(g);
    g.m_va_point = ++g.m_va_next_point; // as VaOp numbers its updates
    return g.m_va_point;
  }
  static std::unique_ptr<GemBacking> Make() {
    std::unique_ptr<GemBacking> g(new GemBacking);
    g->m_size = GemBacking::BlockSize();
    g->m_drm_fd = ::memfd_create("mock-drm-mapping-sync", MFD_CLOEXEC);
    Check(g->m_drm_fd >= 0 && ::ftruncate(g->m_drm_fd, g->m_size) == 0,
          "mock drm backing");
    g->m_mem_fd = ::memfd_create("mapping-sync-test", MFD_CLOEXEC);
    Check(g->m_mem_fd >= 0 && ::ftruncate(g->m_mem_fd, g->m_size) == 0,
          "memfd backing");
    void *alias = ::mmap(nullptr, g->m_size, PROT_READ | PROT_WRITE, MAP_SHARED,
                         g->m_mem_fd, 0);
    Check(alias != MAP_FAILED, "alias backing");
    g->m_alias = static_cast<uint8_t *>(alias);
    g->m_blocks.resize(1);
    g->m_blocks[0].size = g->m_size;
    g->m_block_resident = std::make_unique<std::atomic<uint8_t>[]>(1);
    g->m_block_resident_count = 1;
    g->m_block_resident[0].store(0, std::memory_order_relaxed);
    g->m_va_syncobj = 1; // all DRM calls are intercepted by __wrap_ioctl
    return g;
  }
};
} // namespace Libs::Graphics::NativeGpu

// KYTY_GEM_PENDING_INDEX=1 (txjc's #66, 63a114cdb, ported): run in a child
// process, since the switch is read once per process and the parent's cases
// check the default. Binds whose page-table update is waited for wait without
// the backing lock and publish their ranges only after it; an unbind meanwhile
// clips them; in a DeferVaSync scope they wait once at its end.
static void PendingIndexCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  auto gem = GemBackingMappingTest::Make();
  void *reservation = ::mmap(nullptr, 0x8000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(reservation != MAP_FAILED, "pending: reserve host views");
  const auto base = reinterpret_cast<uint64_t>(reservation);

  // A concurrent unbind while BindView waits for its update: m_lock is free
  // during the wait, and the wait's end does not bring the unbound hole back.
  Check(gem->MapView(base, 0x4000, 0, PROT_READ | PROT_WRITE),
        "pending: MapView");
  block_fence2 = true;
  auto writer = std::async(std::launch::async,
                           [&] { return gem->BindView(base, 0x4000, 0); });
  Check(fence_entered2.get_future().wait_for(2s) == std::future_status::ready,
        "pending: the bind reached its wait");
  Check(!gem->IsGpuMapped(base),
        "pending: the bind is not published before its update landed");
  auto unbinder = std::async(std::launch::async, [&] {
    return gem->UnbindView(base + 0x1000, 0x2000);
  });
  Check(unbinder.wait_for(2s) == std::future_status::ready && unbinder.get(),
        "pending: an unbind does not wait behind the bind's wait");
  release_fence2.set_value();
  Check(writer.get(), "pending: the bind completes");
  Check(gem->IsGpuWritable(base) && !gem->IsGpuMapped(base + 0x1000) &&
            !gem->IsGpuMapped(base + 0x2000) &&
            gem->IsGpuWritable(base + 0x3000),
        "pending: the unbound hole stays unbound after the wait");
  Check(!GemBackingMappingTest::HasPending(*gem),
        "pending: nothing left pending after one wait");
  uint64_t lo = 0, hi = 0;
  Check(gem->GpuWritableRange(base + 0x3000, &lo, &hi) && lo == base + 0x3000 &&
            hi == base + 0x4000,
        "pending: the clipped tail is published as its own range");

  // In a DeferVaSync scope four BindViews wait once, at the scope's end; an
  // unbind and a CPU-only remap inside the scope clip the pending binds.
  Check(gem->UnbindView(base, 0x8000), "pending: reset before the scope");
  unsigned before = fence_calls;
  {
    GemBacking::DeferVaSync defer(gem.get());
    for (uint64_t off = 0; off < 0x8000; off += 0x2000) {
      Check(gem->MapView(base + off, 0x2000, off, PROT_READ | PROT_WRITE),
            "pending: MapView in the scope");
      Check(gem->BindView(base + off, 0x2000, off),
            "pending: BindView in the scope");
    }
    Check(fence_calls == before, "pending: no wait inside the scope");
    Check(!gem->IsGpuWritable(base) && !gem->IsGpuWritable(base + 0x6000),
          "pending: the scope's binds are not published before its end");
    Check(gem->UnbindView(base + 0x1000, 0x1000),
          "pending: unbind inside the scope");
    Check(gem->MapView(base + 0x2000, 0x2000, 0x2000, PROT_READ | PROT_WRITE),
          "pending: CPU-only remap inside the scope");
  }
  Check(fence_calls == before + 1,
        "pending: four binds in a scope make one wait");
  Check(gem->IsGpuWritable(base) && !gem->IsGpuMapped(base + 0x1000),
        "pending: surviving head published, unbound hole clipped");
  Check(gem->IsGpuMapped(base + 0x2000) && !gem->IsGpuWritable(base + 0x2000),
        "pending: the CPU-only remap is not overwritten by the older bind");
  Check(gem->IsGpuWritable(base + 0x4000) && gem->IsGpuWritable(base + 0x6000),
        "pending: the other binds are published at the scope's end");
  Check(!GemBackingMappingTest::HasPending(*gem),
        "pending: nothing left pending after the scope");

  // BindExternal (which never defers to the KFD submissions) the same way.
  before = fence_calls;
  {
    GemBacking::DeferVaSync defer(gem.get());
    Check(gem->BindExternal(base, 0x2000, true), "pending: BindExternal 1");
    Check(gem->BindExternal(base + 0x4000, 0x2000, false),
          "pending: BindExternal 2");
    Check(fence_calls == before, "pending: BindExternal does not wait in a scope");
  }
  Check(fence_calls == before + 1, "pending: two BindExternals make one wait");
  Check(gem->UnbindView(base, 0x8000), "pending: drop the direct views");
  Check(gem->IsGpuWritable(base) && gem->IsGpuMapped(base + 0x4000) &&
            !gem->IsGpuWritable(base + 0x4000),
        "pending: BindExternals published with their protection");
  // Outside a scope a BindExternal waits on its own, after the lock.
  before = fence_calls;
  Check(gem->BindExternal(base + 0x2000, 0x1000, true) &&
            fence_calls == before + 1 && gem->IsGpuWritable(base + 0x2000) &&
            !GemBackingMappingTest::HasPending(*gem),
        "pending: a BindExternal outside a scope waits once and publishes");
  gem.reset();
  ::munmap(reservation, 0x8000);
}

// (superkeka's 6068915c8, AMM waits at events) With KYTY_NATIVE_GPU_VA_DEFER
// (its default) a bind returns without waiting; VaIssuedPoint() gives the
// point its update reaches, and WaitVaLanded() waits for it once, without the
// backing lock: a landed point needs no ioctl. In a child: the parent turns
// VA_DEFER off, and the switch is read once per process.
static void WaitAtEventsCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  auto g = GemBackingMappingTest::Make();
  void *reservation = ::mmap(nullptr, 0x8000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(reservation != MAP_FAILED, "events: reserve host views");
  const auto base = reinterpret_cast<uint64_t>(reservation);
  Check(g->VaIssuedPoint() == 0 && g->VaLanded(0), "events: nothing issued yet");
  fence_calls = 0;
  Check(g->MapView(base, 0x2000, 0, PROT_READ | PROT_WRITE) &&
            g->BindView(base, 0x2000, 0) &&
            g->MapView(base + 0x2000, 0x2000, 0x2000, PROT_READ | PROT_WRITE) &&
            g->BindView(base + 0x2000, 0x2000, 0x2000),
        "events: two binds");
  const uint64_t point = g->VaIssuedPoint();
  Check(point != 0 && point == GemBackingMappingTest::VaPoint(*g) &&
            fence_calls == 0 && !g->VaLanded(point),
        "events: the binds left their updates (VA_DEFER), not landed yet");
  Check(g->IsGpuWritable(base) && g->IsGpuWritable(base + 0x2000),
        "events: published as bound");
  Check(g->WaitVaLanded(point - 1) && fence_calls == 1 && g->VaLanded(point - 1) &&
            !g->VaLanded(point),
        "events: a wait for an earlier point");
  Check(g->WaitVaLanded(point) && fence_calls == 2 && g->VaLanded(point),
        "events: one wait lands them");
  Check(g->WaitVaLanded(point) && g->WaitVaLanded(point - 1) && fence_calls == 2,
        "events: a landed point needs no ioctl");
  g.reset();
  ::munmap(reservation, 0x8000);
}

// KYTY_GEM_DMABUF_CACHE=1 (superkeka's 6068915c8): a display buffer's dma-buf
// pieces asked again come without the backing lock, until a buffer is closed;
// at most 16 answers are kept.
static void DmabufCacheCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  auto g = GemBackingMappingTest::Make();
  void *reservation = ::mmap(nullptr, 0x8000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(reservation != MAP_FAILED, "dmabuf: reserve host views");
  const auto base = reinterpret_cast<uint64_t>(reservation);
  Check(g->MapView(base, 0x8000, 0, PROT_READ | PROT_WRITE), "dmabuf: MapView");
  Check(GemBackingMappingTest::PromoteBlock(*g, 0, true),
        "dmabuf: block on an exportable buffer");
  std::vector<GemBacking::DmabufPiece> first, again;
  Check(g->DmabufPieces(base + 0x1000, 0x2000, first) && first.size() == 1 &&
            first[0].fd >= 0 && first[0].bo_offset == 0x1000 && first[0].len == 0x2000,
        "dmabuf: pieces of a resident range");
  auto ask_while_locked = [&](uint64_t at, uint64_t size,
                              std::vector<GemBacking::DmabufPiece> &out) {
    std::promise<void> held, release;
    std::shared_future<void> released = release.get_future().share();
    std::thread holder = GemBackingMappingTest::HoldLock(*g, held, released);
    held.get_future().wait();
    auto asked = std::async(std::launch::async,
                            [&] { return g->DmabufPieces(at, size, out); });
    const bool without_lock = asked.wait_for(500ms) == std::future_status::ready;
    release.set_value();
    holder.join();
    Check(asked.get(), "dmabuf: the pieces are found");
    return without_lock;
  };
  Check(ask_while_locked(base + 0x1000, 0x2000, again) && again.size() == 1 &&
            again[0].fd == first[0].fd && again[0].bo_offset == first[0].bo_offset &&
            again[0].len == first[0].len,
        "dmabuf: asked again, the same pieces come without the backing lock");
  // Every answer is kept by backing range; no more than 16 of them.
  for (uint64_t at = 0; at < 0x8000; at += 0x1000) {
    for (uint64_t len = 0x1000; at + len <= 0x8000; len += 0x1000) {
      std::vector<GemBacking::DmabufPiece> p;
      Check(g->DmabufPieces(base + at, len, p), "dmabuf: many ranges");
    }
  }
  Check(GemBackingMappingTest::DmabufKnown(*g) == 16, "dmabuf: 16 answers kept");
  // A buffer closed (here: the block demoted) ends every kept answer.
  Check(GemBackingMappingTest::DemoteBlock(*g, 0), "dmabuf: block demoted");
  std::vector<GemBacking::DmabufPiece> after;
  Check(!g->DmabufPieces(base + 0x1000, 0x2000, after),
        "dmabuf: no pieces once the block is not resident");
  Check(GemBackingMappingTest::PromoteBlock(*g, 0, true), "dmabuf: promoted again");
  Check(!ask_while_locked(base + 0x1000, 0x2000, after) && after.size() == 1,
        "dmabuf: after a buffer closed the answer is looked up under the lock again");
  g.reset();
  ::munmap(reservation, 0x8000);
}

// KYTY_GEM_MAPBO_PREFIX=1 (superkeka's 6068915c8): views of an always-valid
// block's buffer map only up to the piece's end; they still reach the right
// bytes of the buffer, at its start and inside it.
static void MapBoPrefixCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  auto g = GemBackingMappingTest::Make();
  void *reservation = ::mmap(nullptr, 0x8000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(reservation != MAP_FAILED, "mapbo: reserve host views");
  const auto base = reinterpret_cast<uint64_t>(reservation);
  Check(g->MapView(base, 0x2000, 0x3000, PROT_READ | PROT_WRITE) &&
            g->MapView(base + 0x2000, 0x2000, 0, PROT_READ | PROT_WRITE),
        "mapbo: two views, one inside the block and one at its start");
  Check(GemBacking::AlwaysValidWanted() && GemBackingMappingTest::PromoteBlock(*g, 0, false),
        "mapbo: block on its always-valid buffer");
  const uint64_t a = 0x5052454649584131ull, b = 0x5052454649584232ull;
  std::memcpy(reinterpret_cast<void *>(base + 0x1ff8), &a, sizeof(a));
  std::memcpy(reinterpret_cast<void *>(base + 0x2000), &b, sizeof(b));
  uint64_t ra = 0, rb = 0;
  Check(::pread(g->DrmFd(), &ra, sizeof(ra), 0x3000 + 0x1ff8) == sizeof(ra) && ra == a,
        "mapbo: a view inside the buffer writes its bytes");
  Check(::pread(g->DrmFd(), &rb, sizeof(rb), 0) == sizeof(rb) && rb == b,
        "mapbo: a view at the buffer's start writes its bytes");
  g.reset();
  ::munmap(reservation, 0x8000);
}

static void RunInChild(void (*cases)(), const char *const *env, const char *name) {
  std::fflush(stdout);
  std::fflush(stderr);
  if (const pid_t child = ::fork(); child == 0) {
    for (const char *const *e = env; *e != nullptr; e += 2) {
      ::setenv(e[0], e[1], 1);
    }
    cases();
    std::printf("NativeGpuMappingSyncTests: %s cases passed\n", name);
    std::fflush(stdout);
    ::_exit(0);
  } else {
    int status = 0;
    const bool ok = child > 0 && ::waitpid(child, &status, 0) == child &&
                    WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (!ok) {
      std::fprintf(stderr, "NativeGpuMappingSyncTests: %s cases (child process) failed\n", name);
      std::abort();
    }
  }
}

int main() {
  // Cases that need other switches first, each in a child (no threads exist yet).
  {
    static const char *const env[] = {nullptr};
    RunInChild(WaitAtEventsCases, env, "AMM waits at events (VA_DEFER on)");
  }
  {
    static const char *const env[] = {"KYTY_GEM_DMABUF_CACHE", "1", nullptr};
    RunInChild(DmabufCacheCases, env, "KYTY_GEM_DMABUF_CACHE=1");
  }
  {
    static const char *const env[] = {"KYTY_GEM_MAPBO_PREFIX", "1", nullptr};
    RunInChild(MapBoPrefixCases, env, "KYTY_GEM_MAPBO_PREFIX=1");
  }
  {
    static const char *const env[] = {"KYTY_NATIVE_GPU_VA_DEFER", "0", "KYTY_AMM_VA_BATCH", "1",
                                      "KYTY_GEM_PENDING_INDEX", "1", nullptr};
    RunInChild(PendingIndexCases, env, "KYTY_GEM_PENDING_INDEX=1");
  }
  // The fence waits these cases count are the mapping calls' own (deferred to the KFD submissions by default).
  ::setenv("KYTY_NATIVE_GPU_VA_DEFER", "0", 1);
  // The DeferVaSync case below needs the batching on; it is off by default on this line (KYTY_AMM_VA_BATCH=1 opts in).
  ::setenv("KYTY_AMM_VA_BATCH", "1", 1);
  auto gem = Libs::Graphics::NativeGpu::GemBackingMappingTest::Make();
  void *reservation = ::mmap(nullptr, 0x8000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(reservation != MAP_FAILED, "reserve host views");
  const auto base = reinterpret_cast<uint64_t>(reservation);
  Check(gem->MapView(base, 0x2000, 0, PROT_READ | PROT_WRITE), "MapView");
  Check(gem->IsBacked(base) && gem->IsGpuMapped(base) &&
            !gem->IsGpuWritable(base),
        "CPU view publication");
  Check(gem->BindView(base, 0x2000, 0), "first BindView");
  Check(gem->IsGpuWritable(base) && fence_calls == 1,
        "binding retains its fence wait");
  Check(gem->MapView(base + 0x4000, 0x2000, 0x4000, PROT_READ | PROT_WRITE),
        "second MapView");
  block_fence = true;
  auto writer = std::async(std::launch::async, [&] {
    return gem->BindView(base + 0x4000, 0x2000, 0x4000);
  });
  Check(fence_entered.get_future().wait_for(2s) == std::future_status::ready,
        "writer reached fence");
  auto reader = std::async(std::launch::async, [&] {
    uint64_t lo = 0, hi = 0;
    Check(gem->IsGpuMapped(base) && gem->IsBacked(base),
          "mapping queries while backing lock is held");
    Check(gem->GpuWritableRange(base + 4, &lo, &hi) && lo == base &&
              hi == base + 0x2000,
          "writable range while backing lock is held");
    Check(!gem->IsGpuMapped(base + 0x4000), "pending bind not published early");
  });
  Check(reader.wait_for(2s) == std::future_status::ready,
        "queries must finish before GPU fence is released");
  reader.get();
  release_fence.set_value();
  Check(writer.get() && fence_calls == 2,
        "one fence wait per bind, including explicit Finish");
  Check(gem->IsGpuWritable(base + 0x4000), "binding published after wait");
  const auto generation = gem->ViewsGeneration();
  Check(gem->UnbindView(base + 0x1000, 0x4000), "partial unbind");
  Check(gem->ViewsGeneration() > generation, "unbind invalidates query cache");
  Check(gem->IsGpuWritable(base) && !gem->IsGpuMapped(base + 0x1000) &&
            !gem->IsGpuMapped(base + 0x4000) &&
            gem->IsGpuWritable(base + 0x5000),
        "unbound hole and surviving tails");

  // External registration and a partial removal recreate both surviving
  // buffers. The index must publish those tails and their protection, with no
  // stale coverage of the removed hole.
  Check(gem->BindExternal(base + 0x2000, 0x3000, true), "external bind");
  Check(gem->IsGpuWritable(base + 0x3000) && !gem->IsBacked(base + 0x3000),
        "external query");
  Check(gem->UnbindExternal(base + 0x3000, 0x1000), "external partial unbind");
  Check(gem->IsGpuWritable(base + 0x2000) && !gem->IsGpuMapped(base + 0x3000) &&
            gem->IsGpuWritable(base + 0x4000),
        "external surviving tails");
  Check(gem->BindExternal(base + 0x2000, 0x1000, false),
        "external protection replacement");
  Check(gem->IsGpuMapped(base + 0x2000) && !gem->IsGpuWritable(base + 0x2000),
        "external read-only protection");

  // (#61's KYTY_AMM_VA_BATCH) Mapping calls inside a DeferVaSync scope leave
  // the wait they make when they leave to the scope's end: one wait, for the
  // last update, once the calls have released the backing lock; a call after
  // the scope waits on its own again. On this line a call that finishes its
  // VaSync before publishing the range to the mapping index (BindExternal,
  // BindView, BindOwnBuffer) still waits at once inside a scope, so the index
  // never shows a range as ready before its update landed.
  {
    using Libs::Graphics::NativeGpu::GemBackingMappingTest;
    unsigned before = fence_calls;
    GemBackingMappingTest::CallSettlingAtEnd(*gem);
    Check(fence_calls == before + 1, "a mapping call waits on its own");
    before = fence_calls;
    uint64_t last = 0;
    {
      GemBacking::DeferVaSync batch(gem.get());
      GemBackingMappingTest::CallSettlingAtEnd(*gem);
      last = GemBackingMappingTest::CallSettlingAtEnd(*gem);
      Check(fence_calls == before, "no wait inside the scope");
      {
        GemBacking::DeferVaSync nested(gem.get());
        last = GemBackingMappingTest::CallSettlingAtEnd(*gem);
      }
      Check(fence_calls == before, "a nested scope does not settle");
      Check(gem->BindExternal(base + 0x7000, 0x1000, true), "bind inside the scope");
      Check(fence_calls == before + 1 && fence_point == GemBackingMappingTest::VaPoint(*gem),
            "a bind publishing its range waits inside a scope too");
      before = fence_calls;
      last = GemBackingMappingTest::CallSettlingAtEnd(*gem);
      Check(fence_calls == before, "no wait inside the scope after the bind");
    }
    Check(fence_calls == before + 1 && fence_point == last,
          "one wait at the scope's end, for its last update");
    before = fence_calls;
    GemBackingMappingTest::CallSettlingAtEnd(*gem);
    Check(fence_calls == before + 1, "the scope's state is reset after it");
  }
  gem.reset();
  ::munmap(reservation, 0x8000);

  // ListedHandlesGen() tracks mutations to the BO set returned by CreatedHandles()
  // lock-free: external DRM userptrs, non-always_valid blocks, and carves bump it
  // (including across count-preserving partial unbinds / replacements), while
  // always_valid block promotions and demotions do not.
  {
    using Libs::Graphics::NativeGpu::GemBackingMappingTest;
    auto gem_handles = GemBackingMappingTest::Make();
    void *ext_res = ::mmap(nullptr, 0x6000, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    Check(ext_res != MAP_FAILED, "reserve external test range");
    const auto ext_base = reinterpret_cast<uint64_t>(ext_res);

    uint64_t listed_gen = gem_handles->ListedHandlesGen();
    const size_t base_count = gem_handles->CreatedHandles().size();
    Check(gem_handles->BindExternal(ext_base, 0x4000, true),
          "BindExternal DRM userptr");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "BindExternal increments ListedHandlesGen");
    Check(gem_handles->CreatedHandles().size() == base_count + 1,
          "BindExternal adds one listed handle");

    // Partial tail unbind closes the old handle and re-registers a single tail
    // handle, keeping CreatedHandles().size() equal (ABA) while changing the handle.
    listed_gen = gem_handles->ListedHandlesGen();
    const size_t count_before_aba = gem_handles->CreatedHandles().size();
    Check(gem_handles->UnbindExternal(ext_base, 0x1000),
          "partial UnbindExternal leaving one tail");
    Check(gem_handles->CreatedHandles().size() == count_before_aba,
          "partial UnbindExternal keeps handle count unchanged (ABA)");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "partial UnbindExternal increments ListedHandlesGen despite equal count");

    // Full replacement of the surviving range also preserves handle count (ABA).
    listed_gen = gem_handles->ListedHandlesGen();
    Check(gem_handles->BindExternal(ext_base + 0x1000, 0x3000, false),
          "replacement BindExternal over surviving range");
    Check(gem_handles->CreatedHandles().size() == count_before_aba,
          "replacement BindExternal keeps handle count unchanged (ABA)");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "replacement BindExternal increments ListedHandlesGen despite equal count");

    // Middle partial unbind splits into two tails.
    listed_gen = gem_handles->ListedHandlesGen();
    Check(gem_handles->UnbindExternal(ext_base + 0x2000, 0x1000),
          "middle partial UnbindExternal");
    Check(gem_handles->CreatedHandles().size() == count_before_aba + 1,
          "middle UnbindExternal splits into two listed handles");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "middle UnbindExternal increments ListedHandlesGen");

    listed_gen = gem_handles->ListedHandlesGen();
    Check(gem_handles->UnbindExternal(ext_base, 0x6000),
          "cleanup UnbindExternal");
    Check(gem_handles->CreatedHandles().size() == base_count,
          "cleanup UnbindExternal restores handle count");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "cleanup UnbindExternal increments ListedHandlesGen");

    // Always-valid block toggle (promotion + DemoteBlockIfUnused + DemoteBlockUnlocked)
    // must NOT bump ListedHandlesGen(); non-always-valid block and carve MUST.
    Check(GemBacking::AlwaysValidWanted(), "AlwaysValidWanted must be enabled");
    listed_gen = gem_handles->ListedHandlesGen();
    Check(GemBackingMappingTest::PromoteBlock(*gem_handles, 0, false),
          "promote always_valid block");
    Check(gem_handles->IsBlockResident(0), "block 0 resident after promotion");
    Check(gem_handles->ListedHandlesGen() == listed_gen,
          "always_valid promotion must not bump ListedHandlesGen");
    Check(gem_handles->DemoteBlockIfUnused(0),
          "DemoteBlockIfUnused on always_valid block");
    Check(!gem_handles->IsBlockResident(0), "block 0 demoted");
    Check(gem_handles->ListedHandlesGen() == listed_gen,
          "DemoteBlockIfUnused must not bump ListedHandlesGen");

    Check(GemBackingMappingTest::PromoteBlock(*gem_handles, 0, false),
          "re-promote always_valid block");
    Check(gem_handles->ListedHandlesGen() == listed_gen,
          "re-promotion of always_valid block leaves ListedHandlesGen unchanged");
    Check(GemBackingMappingTest::DemoteBlock(*gem_handles, 0),
          "DemoteBlockUnlocked on always_valid block");
    Check(gem_handles->ListedHandlesGen() == listed_gen,
          "DemoteBlockUnlocked of always_valid block leaves ListedHandlesGen unchanged");

    // Fresh non-always_valid promotion and demotion bump ListedHandlesGen.
    listed_gen = gem_handles->ListedHandlesGen();
    Check(GemBackingMappingTest::PromoteBlock(*gem_handles, 0, true),
          "promote non-always_valid block");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "non-always_valid promotion bumps ListedHandlesGen");
    listed_gen = gem_handles->ListedHandlesGen();
    Check(GemBackingMappingTest::DemoteBlock(*gem_handles, 0),
          "demote non-always_valid block");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "non-always_valid demotion bumps ListedHandlesGen");

    // Exportable move of a resident always_valid block bumps ListedHandlesGen.
    listed_gen = gem_handles->ListedHandlesGen();
    Check(GemBackingMappingTest::PromoteBlock(*gem_handles, 0, false),
          "promote always_valid block before export move");
    Check(gem_handles->ListedHandlesGen() == listed_gen,
          "always_valid promotion leaves ListedHandlesGen unchanged");
    Check(GemBackingMappingTest::PromoteBlock(*gem_handles, 0, true),
          "move always_valid block to exportable");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "exportable move of always_valid block bumps ListedHandlesGen");
    listed_gen = gem_handles->ListedHandlesGen();
    Check(GemBackingMappingTest::DemoteBlock(*gem_handles, 0),
          "demote exported block before carve");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "demote exported block bumps ListedHandlesGen");

    // CarveGuestRange bumps ListedHandlesGen.
    Check(gem_handles->MapView(ext_base, 0x2000, 0, PROT_READ | PROT_WRITE),
          "MapView for CarveGuestRange");
    Check(GemBackingMappingTest::PromoteBlock(*gem_handles, 0, false),
          "promote block before carve");
    listed_gen = gem_handles->ListedHandlesGen();
    GemBacking::CarveInfo carve{};
    Check(gem_handles->CarveGuestRange(ext_base, 0x2000, &carve),
          "CarveGuestRange");
    Check(gem_handles->ListedHandlesGen() > listed_gen,
          "CarveGuestRange bumps ListedHandlesGen");

    gem_handles.reset();
    ::munmap(ext_res, 0x6000);
  }

  // LiveVmFlush() permanently latches off on -EOPNOTSUPP while leaving
  // transient -ETIMEDOUT retries unlatched.
  {
    using Libs::Graphics::NativeGpu::GemBackingMappingTest;

    auto gem_eopnot = GemBackingMappingTest::Make();
    vm_flush_calls = 0;
    vm_flush_errno = EOPNOTSUPP;
    Check(gem_eopnot->LiveVmFlush(8) == -EOPNOTSUPP,
          "LiveVmFlush returns -EOPNOTSUPP");
    Check(vm_flush_calls == 1, "first EOPNOTSUPP invokes ioctl once");
    Check(gem_eopnot->LiveVmFlushState() == -1,
          "EOPNOTSUPP sets LiveVmFlushState to -1");
    Check(gem_eopnot->LiveVmFlush(8) == -EOPNOTSUPP,
          "second LiveVmFlush returns latched -EOPNOTSUPP");
    Check(vm_flush_calls == 1,
          "latched LiveVmFlush does not invoke ioctl again");

    auto gem_timeout = GemBackingMappingTest::Make();
    vm_flush_calls = 0;
    vm_flush_errno = ETIMEDOUT;
    Check(gem_timeout->LiveVmFlush(8) == -ETIMEDOUT,
          "LiveVmFlush returns -ETIMEDOUT");
    Check(vm_flush_calls == 1, "first ETIMEDOUT invokes ioctl");
    Check(gem_timeout->LiveVmFlushState() == 0,
          "ETIMEDOUT keeps LiveVmFlushState at 0");
    Check(gem_timeout->LiveVmFlush(8) == -ETIMEDOUT,
          "second LiveVmFlush returns -ETIMEDOUT");
    Check(vm_flush_calls == 2,
          "second LiveVmFlush after ETIMEDOUT still invokes ioctl");
    Check(gem_timeout->LiveVmFlushState() == 0,
          "second ETIMEDOUT keeps LiveVmFlushState at 0");

    // After a successful probe (state == 1), transient -EINVAL stays unlatched
    // while -EOPNOTSUPP permanently latches off.
    vm_flush_errno = 0;
    Check(gem_timeout->LiveVmFlush(8) == 0, "LiveVmFlush succeeds");
    Check(gem_timeout->LiveVmFlushState() == 1,
          "successful LiveVmFlush sets state to 1");
    Check(vm_flush_calls == 3, "successful LiveVmFlush incremented calls");
    vm_flush_errno = EINVAL;
    Check(gem_timeout->LiveVmFlush(8) == -EINVAL,
          "EINVAL after state==1 returns -EINVAL");
    Check(gem_timeout->LiveVmFlushState() == 1,
          "EINVAL after state==1 keeps state at 1");
    Check(vm_flush_calls == 4, "EINVAL after state==1 invoked ioctl");
    vm_flush_errno = EOPNOTSUPP;
    Check(gem_timeout->LiveVmFlush(8) == -EOPNOTSUPP,
          "EOPNOTSUPP after state==1 returns -EOPNOTSUPP");
    Check(gem_timeout->LiveVmFlushState() == -1,
          "EOPNOTSUPP after state==1 latches state to -1");
    Check(vm_flush_calls == 5, "EOPNOTSUPP after state==1 invoked ioctl once");
    Check(gem_timeout->LiveVmFlush(8) == -EOPNOTSUPP,
          "latched LiveVmFlush after state==1 returns -EOPNOTSUPP");
    Check(vm_flush_calls == 5,
          "latched LiveVmFlush after state==1 skips ioctl");
    vm_flush_errno = 0;
  }

  std::puts("NativeGpuMappingSyncTests: passed (mock DRM; no GPU used)");
}
