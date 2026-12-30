// CPU-only integration regression: exercise the real GemBacking mapping methods
// with DRM ioctls replaced at link time. No render node, GPU submission or
// kernel settings are used.
#include "graphics/native_gpu/gemBacking.h"
#include "graphics/native_gpu/nativeSubmit.h"

#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <cstdarg>
#include <algorithm>
#include <atomic>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace std::chrono_literals;
using Libs::Graphics::NativeGpu::GemBacking;
using Libs::Graphics::NativeGpu::NativeSubmitter;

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
static std::unordered_set<uint32_t> open_handles; // under bo_sizes_mutex
// The CS ioctl: refused with ENOENT for a list with a closed buffer, as the kernel
// does. One that finds block_cs set stays inside until release_cs.
static std::atomic<unsigned> cs_calls{0}, cs_closed_buffer{0}, cs_closed_inside{0};
static std::atomic<bool> block_cs{false};
static std::atomic<int> cs_errno{0}; // what the next CS is refused with, its list being in order
static std::promise<void> cs_entered, release_cs;
static std::mutex cs_last_mutex;
static std::vector<uint32_t> cs_last; // the last CS's list

static std::vector<uint32_t> ListOf(const union drm_amdgpu_cs *cs) {
  std::vector<uint32_t> handles;
  const auto *chunks = reinterpret_cast<const uint64_t *>(cs->in.chunks);
  for (uint32_t i = 0; i < cs->in.num_chunks; i++) {
    const auto *c = reinterpret_cast<const drm_amdgpu_cs_chunk *>(chunks[i]);
    if (c->chunk_id == AMDGPU_CHUNK_ID_BO_HANDLES) {
      const auto *l =
          reinterpret_cast<const drm_amdgpu_bo_list_in *>(c->chunk_data);
      const auto *e =
          reinterpret_cast<const drm_amdgpu_bo_list_entry *>(l->bo_info_ptr);
      for (uint32_t k = 0; k < l->bo_number; k++) {
        handles.push_back(e[k].bo_handle);
      }
    }
  }
  return handles;
}

// The buffers va_watch's GEM_VAs name, and those that were on no list then. One
// thread only.
static const GemBacking *va_watch = nullptr;
static std::vector<uint32_t> va_named, va_unlisted;

// The first handle of a submission's list the kernel would not find (its CS then
// fails with ENOENT), or 0.
static uint32_t ClosedHandleIn(const std::vector<uint32_t> &handles) {
  std::lock_guard<std::mutex> lk(bo_sizes_mutex);
  for (const uint32_t h : handles) {
    if (open_handles.count(h) == 0) {
      return h;
    }
  }
  return 0;
}
static bool IsOpen(uint32_t handle) { return ClosedHandleIn({handle}) == 0; }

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
    static std::atomic<uint32_t> handle{1u << 20};
    const uint32_t h = handle.fetch_add(1, std::memory_order_relaxed);
    static_cast<drm_amdgpu_gem_userptr *>(argument)->handle = h;
    std::lock_guard<std::mutex> lk(bo_sizes_mutex);
    open_handles.insert(h);
  } else if (request == DRM_IOCTL_AMDGPU_GEM_CREATE) {
    auto *c = static_cast<union drm_amdgpu_gem_create *>(argument);
    const uint64_t bo_size = c->in.bo_size;
    static std::atomic<uint32_t> gem_handle{1000};
    const uint32_t h = gem_handle.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard<std::mutex> lk(bo_sizes_mutex);
      bo_sizes[h] = bo_size;
      open_handles.insert(h);
    }
    c->out.handle = h;
  } else if (request == DRM_IOCTL_AMDGPU_GEM_MMAP) {
    static_cast<union drm_amdgpu_gem_mmap *>(argument)->out.addr_ptr = 0;
  } else if (request == DRM_IOCTL_AMDGPU_GEM_VA && va_watch != nullptr) {
    const uint32_t handle =
        static_cast<drm_amdgpu_gem_va *>(argument)->handle;
    const auto listed = va_watch->CreatedHandles();
    va_named.push_back(handle);
    if (std::find(listed.begin(), listed.end(), handle) == listed.end()) {
      va_unlisted.push_back(handle);
    }
  } else if (request == DRM_IOCTL_AMDGPU_CTX) {
    static_cast<union drm_amdgpu_ctx *>(argument)->out.alloc.ctx_id = 1;
  } else if (request == DRM_IOCTL_AMDGPU_WAIT_CS) {
    static_cast<union drm_amdgpu_wait_cs *>(argument)->out.status = 0;
  } else if (request == DRM_IOCTL_AMDGPU_CS) {
    auto *cs = static_cast<union drm_amdgpu_cs *>(argument);
    const auto handles = ListOf(cs);
    const unsigned call = ++cs_calls;
    if (ClosedHandleIn(handles) != 0) {
      ++cs_closed_buffer;
      errno = ENOENT;
      return -1;
    }
    if (const int err = cs_errno.exchange(0); err != 0) {
      errno = err;
      return -1;
    }
    if (block_cs.exchange(false)) {
      cs_entered.set_value();
      release_cs.get_future().wait();
    } else {
      std::this_thread::yield();
    }
    cs_closed_inside += ClosedHandleIn(handles) != 0 ? 1 : 0;
    {
      std::lock_guard<std::mutex> lk(cs_last_mutex);
      cs_last = handles;
    }
    cs->out.handle = call;
  } else if (request == DRM_IOCTL_AMDGPU_GEM_OP) {
    auto *op = static_cast<struct drm_amdgpu_gem_op *>(argument);
    if (!IsOpen(op->handle)) {
      errno = ENOENT;
      return -1;
    }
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
    open_handles.erase(c->handle);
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
// nativePm4.cpp's, which the submitter asks about gfx jobs and jobs longer than a
// slot; the cases here submit neither.
bool CpShadowTailOk(std::span<const uint32_t>) { return true; }
std::vector<std::pair<size_t, size_t>>
SplitIbAtPackets(std::span<const uint32_t>, size_t) {
  return {};
}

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
  // The published list is what a scan of the buffers finds.
  static bool ListedMatches(const GemBacking &g) {
    std::lock_guard<TimedMutex> lock(g.m_lock);
    return g.ListedMatchesUnlocked();
  }
  // A change of the set that does not publish, which is the fault CheckListed is for.
  static void HideBlock(GemBacking &g, bool hidden) {
    std::lock_guard<TimedMutex> lock(g.m_lock);
    g.m_blocks[0].resident = !hidden;
  }
  static uint32_t DummyHandle(const GemBacking &g) { return g.m_dummy.handle; }
  static uint32_t BlockHandle(const GemBacking &g, uint64_t index) {
    std::lock_guard<TimedMutex> lock(g.m_lock);
    return g.m_blocks[index].bo.handle;
  }
  static size_t ListsKept(const GemBacking &g) {
    std::lock_guard<std::mutex> lock(g.m_handles_mutex);
    return g.m_listed.size();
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
    Check(g->CreateBo(g->m_size, &g->m_dummy), "mock dummy buffer");
    g->PublishListedUnlocked();
    return g;
  }
};
struct NativeSubmitterTest {
  // What a KFD submission does before its queue runs.
  static void KfdSync(NativeSubmitter &s) { s.KfdSyncVaLocked(false); }
};
} // namespace Libs::Graphics::NativeGpu

// (I114) A submission's list while another thread holds the backing lock (a
// mapping call inside its GEM_VA): the buffers given back before it must not be on
// it, and the ones made before it must.
static void ListedHandlesCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  int failed = 0;
  auto expect = [&](bool ok, const char *what, uint32_t handle) {
    std::fprintf(stderr, "listed handles: %s: %s (handle %u)\n", what,
                 ok ? "ok" : "FAILED", handle);
    failed += ok ? 0 : 1;
  };
  auto list_while_locked = [](GemBacking &gem) {
    std::promise<void> held, release;
    std::thread holder = GemBackingMappingTest::HoldLock(
        gem, held, release.get_future().share());
    held.get_future().wait();
    std::vector<uint32_t> handles = gem.CreatedHandles();
    release.set_value();
    holder.join();
    return handles;
  };
  for (const bool kfd : {true, false}) {
    auto gem = GemBackingMappingTest::Make();
    if (kfd) {
      gem->SetKfdQueuesUsed();
    }
    Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true),
          "listed: an exported block");
    const size_t with = gem->CreatedHandles().size(); // a submission
    Check(GemBackingMappingTest::DemoteBlock(*gem, 0), "listed: given back");
    gem->ReleaseRetired(gem->VaChanges()); // the next KFD submission's flush
    const auto handles = list_while_locked(*gem);
    expect(ClosedHandleIn(handles) == 0 && handles.size() == with - 1,
           kfd ? "block given back, KFD queues" : "block given back, no KFD",
           ClosedHandleIn(handles));
  }
  void *const pages = ::mmap(nullptr, 0x6000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(pages != MAP_FAILED, "listed: host pages");
  const auto base = reinterpret_cast<uint64_t>(pages);
  {
    auto gem = GemBackingMappingTest::Make();
    const size_t none = gem->CreatedHandles().size();
    Check(gem->BindExternal(base, 0x2000, true), "listed: BindExternal");
    auto handles = list_while_locked(*gem);
    expect(handles.size() == none + 1, "new external buffer listed", 0);
    (void)gem->CreatedHandles();
    Check(gem->UnbindExternal(base, 0x2000), "listed: UnbindExternal");
    handles = list_while_locked(*gem);
    expect(ClosedHandleIn(handles) == 0, "external buffer unmapped",
           ClosedHandleIn(handles));
  }
  {
    auto gem = GemBackingMappingTest::Make();
    Check(gem->MapView(base, 0x4000, 0, PROT_READ | PROT_WRITE) &&
              GemBackingMappingTest::PromoteBlock(*gem, 0),
          "listed: block under the carves");
    GemBacking::CarveInfo carve{};
    Check(gem->CarveGuestRange(base, 0x1000, &carve), "listed: first carve");
    const uint32_t first = carve.handle;
    (void)gem->CreatedHandles();
    gem->SetCarveRegistered(base, 0x1000, false);
    Check(gem->CarveGuestRange(base, 0x2000, &carve) && carve.handle != first,
          "listed: the carve that replaces it");
    const auto handles = list_while_locked(*gem);
    expect(ClosedHandleIn(handles) == 0, "replaced carve off the list",
           ClosedHandleIn(handles));
    expect(std::find(handles.begin(), handles.end(), carve.handle) !=
               handles.end(),
           "the new carve listed", carve.handle);
  }
  ::munmap(pages, 0x6000);
  Check(failed == 0, "listed: a submission's list was wrong");
}

// What `run` writes to stderr (passed on as well).
static std::string StderrOf(const std::function<void()> &run) {
  std::fflush(stderr);
  const int out = ::dup(2);
  const int text = ::memfd_create("stderr", MFD_CLOEXEC);
  Check(out >= 0 && text >= 0 && ::dup2(text, 2) == 2, "stderr into a file");
  run();
  std::fflush(stderr);
  Check(::dup2(out, 2) == 2, "stderr back");
  std::string s(static_cast<size_t>(::lseek(text, 0, SEEK_END)), '\0');
  Check(::pread(text, s.data(), s.size(), 0) == static_cast<ssize_t>(s.size()),
        "stderr read");
  ::close(text);
  ::close(out);
  std::fputs(s.c_str(), stderr);
  return s;
}

// The object as the emulator makes it (Make() above builds it by hand): the first
// list is there, with the dummy on it when buffers are not always valid.
static void CreatedListCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  char path[] = "/tmp/mock-drm-XXXXXX";
  const int fd = ::mkstemp(path);
  Check(fd >= 0 && ::ftruncate(fd, static_cast<off_t>(GemBacking::BlockSize())) == 0,
        "create: mock device");
  const std::unique_ptr<GemBacking> gem(
      GemBacking::Create(2 * GemBacking::BlockSize(), path));
  ::unlink(path);
  ::close(fd);
  Check(gem != nullptr, "create: GemBacking::Create on the mock");
  Check(!GemBacking::AlwaysValidWanted(), "create: buffers are listed");
  Check(gem->CreatedHandles() ==
            std::vector<uint32_t>{GemBackingMappingTest::DummyHandle(*gem)},
        "create: the dummy is on the first list");
  Check(GemBackingMappingTest::ListedMatches(*gem), "create: list as a scan");
}

// Until another thread's change of the set has published its list, which it does
// before it closes anything.
static void WaitPublished(const GemBacking &gem, uint64_t gen) {
  for (int i = 0; i < 10000 && gem.ListedHandlesGen() <= gen; i++) {
    std::this_thread::sleep_for(1ms);
  }
  Check(gem.ListedHandlesGen() > gen, "the change publishes before it waits");
}

// A buffer that takes over addresses in use (a block that is exported, a carve) is
// listed before the first GEM_VA that maps it there.
static void ListedBeforeMappedCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  void *const pages = ::mmap(nullptr, 0x4000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(pages != MAP_FAILED, "mapped: host pages");
  const auto base = reinterpret_cast<uint64_t>(pages);
  auto gem = GemBackingMappingTest::Make();
  Check(gem->MapView(base, 0x4000, 0, PROT_READ | PROT_WRITE) &&
            GemBackingMappingTest::PromoteBlock(*gem, 0) &&
            gem->BindView(base, 0x4000, 0),
        "mapped: a view on the GPU");
  auto check = [&](uint32_t handle, const char *what) {
    Check(std::find(va_named.begin(), va_named.end(), handle) != va_named.end(),
          "mapped: a GEM_VA names the buffer");
    Check(std::find(va_unlisted.begin(), va_unlisted.end(), handle) ==
              va_unlisted.end(),
          what);
    va_named.clear();
    va_unlisted.clear();
  };
  va_watch = gem.get();
  Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true), "mapped: export");
  check(GemBackingMappingTest::BlockHandle(*gem, 0),
        "mapped: an exported block is listed first");
  GemBacking::CarveInfo carve{};
  Check(gem->CarveGuestRange(base, 0x2000, &carve), "mapped: carve");
  check(carve.handle, "mapped: a carve is listed first");
  va_watch = nullptr;
  gem.reset();
  ::munmap(pages, 0x4000);
}

// A buffer that left the set stays open while a submission holds a list with it:
// with KFD queues the flush's release leaves it for the next submission; without, and for
// external ranges, the call that closes it waits for the submission's ioctl. A
// submission that asks meanwhile gets the new list at once.
static void HeldListCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  void *const pages = ::mmap(nullptr, 0x6000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(pages != MAP_FAILED, "held: host pages");
  const auto base = reinterpret_cast<uint64_t>(pages);
  {
    auto gem = GemBackingMappingTest::Make();
    gem->SetKfdQueuesUsed();
    gem->MarkVaStale(); // an earlier change
    Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true), "held: a block");
    const uint32_t block = GemBackingMappingTest::BlockHandle(*gem, 0);
    {
      const GemBacking::HeldHandles held(*gem);
      Check(GemBackingMappingTest::DemoteBlock(*gem, 0), "held: given back");
      gem->ReleaseRetired(gem->VaChanges() - 1);
      Check(IsOpen(block) && !gem->HasHeldBack(),
            "held: a flush from before the change counts for nothing");
      gem->ReleaseRetired(gem->VaChanges());
      Check(IsOpen(block) && ClosedHandleIn(held.Handles()) == 0,
            "held: a flush closes nothing a held list names");
      Check(gem->HasRetired() && gem->HasHeldBack(), "held: it is held back");
    }
    Check(IsOpen(block), "held: dropping the list closes nothing by itself");
    gem->ReleaseRetired(0, true);
    Check(!IsOpen(block) && !gem->HasRetired() && !gem->HasHeldBack(),
          "held: the next submission closes it, without a flush");
    // A list from after the change does not keep it.
    Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true), "held: again");
    const uint32_t second = GemBackingMappingTest::BlockHandle(*gem, 0);
    Check(GemBackingMappingTest::DemoteBlock(*gem, 0), "held: given back again");
    const GemBacking::HeldHandles newer(*gem);
    gem->ReleaseRetired(gem->VaChanges());
    Check(!IsOpen(second), "held: a newer list keeps nothing");
  }
  // The calls that close at once. `change` runs on a thread of its own while a
  // list naming `handle` is held.
  auto waits = [](GemBacking &gem, uint32_t handle, const char *what,
                  const std::function<bool()> &change) {
    std::optional<GemBacking::HeldHandles> held(gem);
    const uint64_t gen = gem.ListedHandlesGen();
    auto closer = std::async(std::launch::async, change);
    WaitPublished(gem, gen);
    Check(closer.wait_for(50ms) == std::future_status::timeout && IsOpen(handle) &&
              ClosedHandleIn(held->Handles()) == 0,
          what);
    const auto now = gem.CreatedHandles(); // (it would hang here on m_lock)
    Check(std::find(now.begin(), now.end(), handle) == now.end() &&
              ClosedHandleIn(now) == 0,
          "held: a submission meanwhile gets the list without it");
    held.reset();
    Check(closer.get() && !IsOpen(handle), what);
    Check(GemBackingMappingTest::ListedMatches(gem), "held: list as a scan");
  };
  {
    auto gem = GemBackingMappingTest::Make();
    Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true), "held: a block");
    waits(*gem, GemBackingMappingTest::BlockHandle(*gem, 0),
          "held: a block given back without KFD queues", [&] {
            return GemBackingMappingTest::DemoteBlock(*gem, 0);
          });
    Check(gem->BindExternal(base, 0x3000, true), "held: BindExternal");
    waits(*gem, gem->CreatedHandles().back(), "held: an external range unmapped",
          [&] { return gem->UnbindExternal(base, 0x3000); });
    // Its middle page: the two tails come back as buffers of their own.
    Check(gem->BindExternal(base, 0x3000, true), "held: BindExternal again");
    const size_t before = gem->CreatedHandles().size();
    waits(*gem, gem->CreatedHandles().back(), "held: an external range split",
          [&] { return gem->UnbindExternal(base + 0x1000, 0x1000); });
    Check(gem->CreatedHandles().size() == before + 1, "held: both tails listed");
    Check(gem->UnbindExternal(base, 0x3000), "held: the tails unmapped");
    // A wait that goes on is reported, and goes on.
    Check(gem->BindExternal(base, 0x3000, true), "held: BindExternal, long wait");
    const uint32_t external = gem->CreatedHandles().back();
    const std::string said = StderrOf([&] {
      std::optional<GemBacking::HeldHandles> held(*gem);
      auto closer = std::async(std::launch::async,
                               [&] { return gem->UnbindExternal(base, 0x3000); });
      Check(closer.wait_for(300ms) == std::future_status::timeout && IsOpen(external),
            "held: a long wait closes nothing");
      held.reset();
      Check(closer.get() && !IsOpen(external), "held: it ends with the list");
    });
    Check(said.find("UnbindExternal waits over 100 ms") != std::string::npos &&
              said.find("UnbindExternal waited ") != std::string::npos,
          "held: a long wait is reported");
  }
  {
    auto gem = GemBackingMappingTest::Make();
    Check(gem->MapView(base, 0x4000, 0, PROT_READ | PROT_WRITE) &&
              GemBackingMappingTest::PromoteBlock(*gem, 0),
          "held: block under the carves");
    GemBacking::CarveInfo carve{};
    Check(gem->CarveGuestRange(base, 0x1000, &carve), "held: first carve");
    gem->SetCarveRegistered(base, 0x1000, false);
    waits(*gem, carve.handle, "held: a carve replaced", [&] {
      return gem->CarveGuestRange(base, 0x2000, &carve);
    });
  }
  ::munmap(pages, 0x6000);
}

// KYTY_NATIVE_GPU_HANDLES_CHECK=1 counts a change that did not publish.
static void CheckListedCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  auto gem = GemBackingMappingTest::Make();
  Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true), "check: a block");
  gem->CheckListed();
  Check(gem->ListFaults() == 0, "check: a published change is no fault");
  GemBackingMappingTest::HideBlock(*gem, true);
  gem->CheckListed();
  Check(gem->ListFaults() == 1, "check: one that did not publish is counted");
  GemBackingMappingTest::HideBlock(*gem, false);
  gem->CheckListed();
  Check(gem->ListFaults() == 1, "check: and it is over with the list right again");
}

static std::unique_ptr<NativeSubmitter> MakeSubmitter(GemBacking &gem) {
  // Its IB buffer is mapped from the mock's DRM file.
  Check(::ftruncate(gem.DrmFd(), 2 * NativeSubmitter::kIbSize) == 0,
        "submitter: room in the mock drm file");
  std::unique_ptr<NativeSubmitter> submitter(
      NativeSubmitter::Create(gem.DrmFd(), &gem));
  Check(submitter != nullptr, "submitter on the mock");
  submitter->SetAsync(true);
  return submitter;
}

// The submitter: its list is held until the CS ioctl has returned, not longer,
// and both of its paths (Submit, RunDisplayCopy) take it so.
static void SubmitterCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  void *const pages = ::mmap(nullptr, 0x4000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(pages != MAP_FAILED, "submit: host pages");
  const auto base = reinterpret_cast<uint64_t>(pages);
  const std::vector<uint32_t> ib(8, 0xffff1000u);
  const NativeSubmitter::RingTarget compute{AMDGPU_HW_IP_COMPUTE, 0};
  auto gem = GemBackingMappingTest::Make();
  auto submitter = MakeSubmitter(*gem);
  Check(gem->BindExternal(base, 0x2000, true), "submit: BindExternal");
  const uint32_t external = gem->CreatedHandles().back();
  block_cs = true;
  auto submission = std::async(std::launch::async, [&] {
    return submitter->Submit(ib, 1.0, compute);
  });
  cs_entered.get_future().wait();
  const uint64_t gen = gem->ListedHandlesGen();
  auto unmap = std::async(std::launch::async,
                          [&] { return gem->UnbindExternal(base, 0x2000); });
  WaitPublished(*gem, gen);
  Check(unmap.wait_for(50ms) == std::future_status::timeout && IsOpen(external),
        "submit: no buffer of the list closes inside the ioctl");
  release_cs.set_value();
  Check(submission.get().submitted && unmap.get() && !IsOpen(external),
        "submit: the ioctl's end lets the unmap go on");
  Check(cs_closed_buffer == 0 && cs_closed_inside == 0, "submit: list open");
  Check(submitter->Submit(ib, 1.0, compute).submitted &&
            submitter->RunDisplayCopy(ib, 1.0),
        "submit: the next ones");
  {
    std::lock_guard<std::mutex> lk(cs_last_mutex);
    Check(std::find(cs_last.begin(), cs_last.end(), external) == cs_last.end(),
          "submit: the unmapped buffer is off the list");
  }
  // With KFD queues, a buffer whose flush ran while another submission held a list
  // with it closes at the next KFD submission, which has no change to flush.
  {
    using Libs::Graphics::NativeGpu::NativeSubmitterTest;
    unsigned flushes = 0;
    submitter->SetKfdTlbFlush([&] { return ++flushes != 0; });
    gem->SetKfdQueuesUsed();
    Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true), "submit: a block");
    const uint32_t block = GemBackingMappingTest::BlockHandle(*gem, 0);
    std::optional<GemBacking::HeldHandles> other(*gem);
    Check(GemBackingMappingTest::DemoteBlock(*gem, 0), "submit: given back");
    gem->MarkVaStale(); // (as DemoteGuestRange after it)
    NativeSubmitterTest::KfdSync(*submitter);
    Check(flushes == 1 && IsOpen(block) && gem->HasHeldBack(),
          "submit: held back at the flush");
    NativeSubmitterTest::KfdSync(*submitter);
    Check(IsOpen(block) && gem->HasHeldBack(), "submit: as long as the list is held");
    // One retired after that flush is not freed without a flush of its own.
    Check(GemBackingMappingTest::PromoteBlock(*gem, 0, true), "submit: a block again");
    const uint32_t later = GemBackingMappingTest::BlockHandle(*gem, 0);
    Check(GemBackingMappingTest::DemoteBlock(*gem, 0), "submit: given back again");
    other.reset();
    NativeSubmitterTest::KfdSync(*submitter);
    Check(flushes == 1 && !IsOpen(block) && !gem->HasHeldBack(),
          "submit: closed at the next submission, without a flush");
    Check(IsOpen(later) && gem->HasRetired(), "submit: the later one waits for a flush");
    gem->MarkVaStale();
    NativeSubmitterTest::KfdSync(*submitter);
    Check(flushes == 2 && !IsOpen(later) && !gem->HasRetired(),
          "submit: and closes after it");
  }
  // ENOENT with every buffer open is not blamed on the list.
  cs_errno = ENOENT;
  std::string said = StderrOf([&] {
    Check(submitter->Submit(ib, 1.0, compute).err == -ENOENT, "submit: refused");
  });
  Check(said.find("of its list are open") != std::string::npos &&
            said.find("closed buffer") == std::string::npos,
        "submit: ENOENT that is not the list's says so");
  Check(gem->ListFaults() == 0, "submit: each list as a scan");
  // A closed buffer on the list (made here by closing it behind the backing's
  // back) is reported and refused, not tried again.
  Check(gem->BindExternal(base, 0x2000, true), "submit: BindExternal again");
  drm_gem_close c{};
  c.handle = gem->CreatedHandles().back();
  Check(::ioctl(gem->DrmFd(), DRM_IOCTL_GEM_CLOSE, &c) == 0, "submit: close");
  const unsigned before = cs_calls;
  NativeSubmitter::Result refused;
  said = StderrOf([&] { refused = submitter->Submit(ib, 1.0, compute); });
  Check(said.find("not open: " + std::to_string(c.handle)) != std::string::npos,
        "submit: ENOENT names the closed buffer");
  Check(!refused.submitted && refused.err == -ENOENT && cs_calls == before + 1,
        "submit: ENOENT is final");
  submitter.reset();
  gem.reset();
  ::munmap(pages, 0x4000);
}

// One thread maps, unmaps, exports and gives back; two submit, as the title's
// rings and the display copy do. No CS may see a closed buffer, before or inside
// its ioctl. Meant for a build with -fsanitize=thread as well.
static void ListedStressCases() {
  using Libs::Graphics::NativeGpu::GemBackingMappingTest;
  void *const pages = ::mmap(nullptr, 0x8000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Check(pages != MAP_FAILED, "stress: host pages");
  const auto base = reinterpret_cast<uint64_t>(pages);
  const std::vector<uint32_t> ib(8, 0xffff1000u);
  for (const bool kfd : {true, false}) {
    auto gem = GemBackingMappingTest::Make();
    const auto submitter = MakeSubmitter(*gem);
    if (kfd) {
      gem->SetKfdQueuesUsed();
    }
    std::atomic<bool> stop{false};
    std::atomic<unsigned> refused{0}, submits{0}, copies{0};
    size_t most_lists = 0;
    std::thread rings([&] {
      while (!stop) {
        refused += submitter->Submit(ib, 1.0, {AMDGPU_HW_IP_COMPUTE, 0}).submitted ? 0 : 1;
        gem->ReleaseRetired(gem->VaChanges()); // as after a KFD TLB flush
        ++submits;
      }
    });
    std::thread display([&] {
      while (!stop) {
        refused += submitter->RunDisplayCopy(ib, 1.0) ? 0 : 1;
        ++copies;
      }
    });
    for (unsigned i = 0; i < 100 || submits < 100 || copies < 100; i++) {
      Check(gem->BindExternal(base, 0x4000, true) &&
                GemBackingMappingTest::PromoteBlock(*gem, 0, true) &&
                gem->UnbindExternal(base + 0x1000, 0x1000) &&
                GemBackingMappingTest::ListedMatches(*gem) &&
                GemBackingMappingTest::DemoteBlock(*gem, 0) &&
                gem->UnbindExternal(base, 0x4000) &&
                GemBackingMappingTest::ListedMatches(*gem),
            "stress: the mapping calls, each list as a scan");
      most_lists = std::max(most_lists, GemBackingMappingTest::ListsKept(*gem));
    }
    stop = true;
    rings.join();
    display.join();
    std::fprintf(stderr, "stress (%s): %u submissions, %u display copies, %u refused, %u closed inside an ioctl, at most %zu lists kept\n",
                 kfd ? "KFD queues" : "no KFD queues", submits.load(), copies.load(),
                 refused.load(), cs_closed_inside.load(), most_lists);
    Check(refused == 0 && cs_closed_buffer == 0 && cs_closed_inside == 0,
          "stress: a submission listed a closed buffer");
    // The newest, one a submitter each, and those dropped since the last change.
    Check(most_lists <= 4, "stress: the lists are bounded");
    Check(gem->ListFaults() == 0, "stress: each list as a scan, at the submissions too");
    gem->ReleaseRetired(gem->VaChanges());
    Check(!gem->HasRetired(), "stress: nothing retired is left");
  }
  ::munmap(pages, 0x8000);
}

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
    RunInChild(ListedHandlesCases, env, "a submission's list of buffers");
    RunInChild(HeldListCases, env, "a held list");
    RunInChild(ListedBeforeMappedCases, env, "listed before mapped");
  }
  {
    static const char *const env[] = {"KYTY_NATIVE_GPU_ALWAYS_VALID", "0", nullptr};
    RunInChild(CreatedListCases, env, "the first list");
  }
  {
    static const char *const env[] = {"KYTY_NATIVE_GPU_GDS", "0", "KYTY_NATIVE_GPU_HANDLES_CHECK", "1", nullptr};
    RunInChild(CheckListedCases, env, "KYTY_NATIVE_GPU_HANDLES_CHECK=1");
    RunInChild(SubmitterCases, env, "the submitter's list");
    RunInChild(ListedStressCases, env, "lists under load");
  }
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
