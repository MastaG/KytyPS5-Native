/*
 * ammbench: microbenchmark of host mapping strategies for KytyPS5-Native's AMM direct-memory streaming.
 *
 * It replays a trace of direct maps ("va size dmem_offset" per line, hex) against a pool that is either one memfd
 * or a set of amdgpu GEM buffers, issues the syscalls Kyty issues for each map and unmap (see README.md for the
 * source lines they were taken from), and measures what each strategy costs the mapping thread and the other
 * threads of the process.
 *
 * One file, C11 with GNU extensions, Linux x86-64. Build: ./build.sh   (cc -O2 -std=gnu11 -pthread ammbench.c)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------------------------------------------------
 * Constants the C library may not have yet
 * ---------------------------------------------------------------------------------------------------------- */
#ifndef SYS_memfd_create
#define SYS_memfd_create 319
#endif
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_process_madvise
#define SYS_process_madvise 440
#endif
#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif
#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 1U
#endif
#define AMM_PIDFD_SELF_THREAD (-10000) /* linux/fcntl.h PIDFD_SELF_THREAD (Linux 6.14) */

/* ------------------------------------------------------------------------------------------------------------
 * DRM / amdgpu uapi, copied in so the file builds without libdrm (include/uapi/drm/drm.h, amdgpu_drm.h).
 * build.sh compiles once more with -DAMMBENCH_CHECK_UAPI where the headers exist and compares the numbers.
 * ---------------------------------------------------------------------------------------------------------- */
struct amm_drm_version {
	int    version_major, version_minor, version_patchlevel;
	size_t name_len;
	char*  name;
	size_t date_len;
	char*  date;
	size_t desc_len;
	char*  desc;
};
struct amm_drm_gem_close {
	uint32_t handle, pad;
};
struct amm_drm_syncobj_create {
	uint32_t handle, flags;
};
struct amm_drm_syncobj_destroy {
	uint32_t handle, pad;
};
struct amm_drm_syncobj_timeline_wait {
	uint64_t handles, points;
	int64_t  timeout_nsec;
	uint32_t count_handles, flags, first_signaled, pad;
	uint64_t deadline_nsec;
};
union amm_gem_create {
	struct {
		uint64_t bo_size, alignment, domains, domain_flags;
	} in;
	struct {
		uint32_t handle, _pad;
	} out;
};
union amm_gem_mmap {
	struct {
		uint32_t handle, _pad;
	} in;
	struct {
		uint64_t addr_ptr;
	} out;
};
/* drm_amdgpu_gem_va with the timeline fields of Linux 6.16; an older kernel reads the first 40 bytes only. */
struct amm_gem_va {
	uint32_t handle, _pad, operation, flags;
	uint64_t va_address, offset_in_bo, map_size;
	uint64_t vm_timeline_point;
	uint32_t vm_timeline_syncobj_out, num_syncobj_handles;
	uint64_t input_fence_syncobj_handles;
};
#define AMM_IOCTL_VERSION               _IOWR('d', 0x00, struct amm_drm_version)
#define AMM_IOCTL_GEM_CLOSE             _IOW('d', 0x09, struct amm_drm_gem_close)
#define AMM_IOCTL_SYNCOBJ_CREATE        _IOWR('d', 0xBF, struct amm_drm_syncobj_create)
#define AMM_IOCTL_SYNCOBJ_DESTROY       _IOWR('d', 0xC0, struct amm_drm_syncobj_destroy)
#define AMM_IOCTL_SYNCOBJ_TIMELINE_WAIT _IOWR('d', 0xCA, struct amm_drm_syncobj_timeline_wait)
#define AMM_IOCTL_GEM_CREATE            _IOWR('d', 0x40 + 0x00, union amm_gem_create)
#define AMM_IOCTL_GEM_MMAP              _IOWR('d', 0x40 + 0x01, union amm_gem_mmap)
#define AMM_IOCTL_GEM_VA                _IOW('d', 0x40 + 0x08, struct amm_gem_va)
#define AMM_GEM_DOMAIN_GTT              0x2
#define AMM_GEM_CREATE_VM_ALWAYS_VALID  (1u << 6)
#define AMM_VA_OP_CLEAR                 3
#define AMM_VA_OP_REPLACE               4
#define AMM_VM_PAGE_READABLE            (1u << 1)
#define AMM_VM_PAGE_WRITEABLE           (1u << 2)
#define AMM_VM_PAGE_EXECUTABLE          (1u << 3)
#define AMM_VM_PAGE_PRT                 (1u << 4)
#define AMM_VM_EXPLICIT_SYNC            (1u << 10) /* linux-cachyos-bc250 patch 0031; probed, dropped when refused */
#define AMM_SYNCOBJ_WAIT_ALL            (1u << 0)
#define AMM_SYNCOBJ_WAIT_FOR_SUBMIT     (1u << 1)
#define AMM_VA_PROBE_ADDRESS            0x6f0000000000ull /* as Kyty: a CLEAR of a range nothing maps */

#ifdef AMMBENCH_CHECK_UAPI
#include <drm/amdgpu_drm.h>
#include <drm/drm.h>
_Static_assert(AMM_IOCTL_VERSION == DRM_IOCTL_VERSION, "DRM_IOCTL_VERSION");
_Static_assert(AMM_IOCTL_GEM_CLOSE == DRM_IOCTL_GEM_CLOSE, "DRM_IOCTL_GEM_CLOSE");
_Static_assert(AMM_IOCTL_SYNCOBJ_CREATE == DRM_IOCTL_SYNCOBJ_CREATE, "DRM_IOCTL_SYNCOBJ_CREATE");
_Static_assert(AMM_IOCTL_SYNCOBJ_DESTROY == DRM_IOCTL_SYNCOBJ_DESTROY, "DRM_IOCTL_SYNCOBJ_DESTROY");
_Static_assert(_IOC_NR(AMM_IOCTL_SYNCOBJ_TIMELINE_WAIT) == _IOC_NR(DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT), "TIMELINE_WAIT nr");
_Static_assert(AMM_IOCTL_GEM_CREATE == DRM_IOCTL_AMDGPU_GEM_CREATE, "GEM_CREATE");
_Static_assert(AMM_IOCTL_GEM_MMAP == DRM_IOCTL_AMDGPU_GEM_MMAP, "GEM_MMAP");
_Static_assert(_IOC_NR(AMM_IOCTL_GEM_VA) == _IOC_NR(DRM_IOCTL_AMDGPU_GEM_VA), "GEM_VA nr");
_Static_assert(AMM_GEM_DOMAIN_GTT == AMDGPU_GEM_DOMAIN_GTT, "GTT");
_Static_assert(AMM_GEM_CREATE_VM_ALWAYS_VALID == AMDGPU_GEM_CREATE_VM_ALWAYS_VALID, "ALWAYS_VALID");
_Static_assert(AMM_VA_OP_CLEAR == AMDGPU_VA_OP_CLEAR && AMM_VA_OP_REPLACE == AMDGPU_VA_OP_REPLACE, "VA ops");
_Static_assert(AMM_VM_PAGE_READABLE == AMDGPU_VM_PAGE_READABLE && AMM_VM_PAGE_WRITEABLE == AMDGPU_VM_PAGE_WRITEABLE &&
                   AMM_VM_PAGE_EXECUTABLE == AMDGPU_VM_PAGE_EXECUTABLE && AMM_VM_PAGE_PRT == AMDGPU_VM_PAGE_PRT,
               "VM page flags");
_Static_assert(AMM_SYNCOBJ_WAIT_ALL == DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL &&
                   AMM_SYNCOBJ_WAIT_FOR_SUBMIT == DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT,
               "syncobj wait flags");
_Static_assert(sizeof(struct amm_gem_va) >= sizeof(struct drm_amdgpu_gem_va), "gem_va size");
_Static_assert(sizeof(union amm_gem_create) == sizeof(union drm_amdgpu_gem_create), "gem_create size");
_Static_assert(sizeof(union amm_gem_mmap) == sizeof(union drm_amdgpu_gem_mmap), "gem_mmap size");
#endif

/* ------------------------------------------------------------------------------------------------------------
 * /dev/ammwin uapi, version 1 (tools/bc250-ammwin/ammwin.h), copied in. build.sh compiles once more with
 * -DAMMBENCH_CHECK_AMMWIN where that header exists and compares sizes and numbers.
 * ---------------------------------------------------------------------------------------------------------- */
struct amm_aw_pool_create {
	uint64_t size, flags;
};
struct amm_aw_op {
	uint64_t va, len, pool_offset;
	uint32_t op, prot;
};
struct amm_aw_batch {
	uint64_t ops;
	uint32_t nr_ops, flags;
	uint32_t ops_done, fail_index, flushes, flush_cpus;
	uint64_t pages_installed, pages_cleared, pages_replaced;
};
struct amm_aw_info {
	uint32_t version, caps, max_ops, flush_ceiling;
	uint64_t block_size, max_pool, max_window, pool_size, window_start, window_len, reserved[2];
};
#define AMM_AW_VERSION         1u
#define AMM_AW_IOC_INFO        _IOR(0xA7, 0, struct amm_aw_info)
#define AMM_AW_IOC_POOL_CREATE _IOW(0xA7, 1, struct amm_aw_pool_create)
#define AMM_AW_IOC_BATCH       _IOWR(0xA7, 2, struct amm_aw_batch)
#define AMM_AW_OP_MAP          1u
#define AMM_AW_OP_UNMAP        2u
#define AMM_AW_PROT_RO         1u
#define AMM_AW_PROT_RW         3u
#define AMM_AW_FLUSH_ZAP       0
#define AMM_AW_FLUSH_IPI_OP    1
#define AMM_AW_FLUSH_IPI_BATCH 2
#define AMM_AW_FLUSH_NONE      3
#define AMM_AW_CAP_IPI_FLUSH   (1u << 0)
#define AMM_AW_CAP_NOFLUSH     (1u << 1)
_Static_assert(sizeof(struct amm_aw_op) == 32 && sizeof(struct amm_aw_batch) == 56 && sizeof(struct amm_aw_info) == 80, "ammwin uapi sizes");

#ifdef AMMBENCH_CHECK_AMMWIN
#include "ammwin.h"
_Static_assert(AMM_AW_VERSION == AMMWIN_UAPI_VERSION, "ammwin uapi version");
_Static_assert(AMM_AW_IOC_INFO == AMMWIN_IOC_INFO && AMM_AW_IOC_POOL_CREATE == AMMWIN_IOC_POOL_CREATE && AMM_AW_IOC_BATCH == AMMWIN_IOC_BATCH,
               "ammwin ioctl numbers");
_Static_assert(sizeof(struct amm_aw_op) == sizeof(struct ammwin_op) && sizeof(struct amm_aw_batch) == sizeof(struct ammwin_batch) &&
                   sizeof(struct amm_aw_info) == sizeof(struct ammwin_info) && sizeof(struct amm_aw_pool_create) == sizeof(struct ammwin_pool_create),
               "ammwin struct sizes");
_Static_assert(offsetof(struct amm_aw_op, pool_offset) == offsetof(struct ammwin_op, pool_offset) &&
                   offsetof(struct amm_aw_op, prot) == offsetof(struct ammwin_op, prot) &&
                   offsetof(struct amm_aw_batch, flags) == offsetof(struct ammwin_batch, flags) &&
                   offsetof(struct amm_aw_batch, fail_index) == offsetof(struct ammwin_batch, fail_index) &&
                   offsetof(struct amm_aw_batch, flush_cpus) == offsetof(struct ammwin_batch, flush_cpus) &&
                   offsetof(struct amm_aw_batch, pages_replaced) == offsetof(struct ammwin_batch, pages_replaced) &&
                   offsetof(struct amm_aw_info, max_window) == offsetof(struct ammwin_info, max_window),
               "ammwin field offsets");
_Static_assert(AMM_AW_OP_MAP == AMMWIN_OP_MAP && AMM_AW_OP_UNMAP == AMMWIN_OP_UNMAP && AMM_AW_PROT_RO == AMMWIN_PROT_RO &&
                   AMM_AW_PROT_RW == AMMWIN_PROT_RW,
               "ammwin op and prot values");
_Static_assert(AMM_AW_FLUSH_ZAP == AMMWIN_FLUSH_ZAP && AMM_AW_FLUSH_IPI_OP == AMMWIN_FLUSH_IPI_OP && AMM_AW_FLUSH_IPI_BATCH == AMMWIN_FLUSH_IPI_BATCH &&
                   AMM_AW_FLUSH_NONE == AMMWIN_FLUSH_NONE && AMM_AW_CAP_IPI_FLUSH == AMMWIN_CAP_IPI_FLUSH && AMM_AW_CAP_NOFLUSH == AMMWIN_CAP_NOFLUSH,
               "ammwin flush modes and caps");
#endif

/* ------------------------------------------------------------------------------------------------------------
 * DRM_IOCTL_AMDGPU_BC250_WINMAP, version 1: linux-cachyos-bc250 patch 0044 (BC-250 only, not upstream), copied in
 * from its include/uapi/drm/amdgpu_drm.h. A window is one mapping of the render node over a fixed address range,
 * the same for the CPU and the GPU; a BATCH maps and unmaps pieces of GEM buffers in it on both sides at once.
 * build.sh compares these with the kernel's header where that header has the ioctl (UAPI_INC=<headers_install>/include).
 * ---------------------------------------------------------------------------------------------------------- */
struct amm_wm_op {
	uint64_t va, size, offset;
	uint32_t handle, op, flags, gpu_flags;
};
struct amm_wm_query {
	uint32_t version, enabled, max_windows, max_ops;
	uint64_t max_size, max_pinned, reserved[4];
};
struct amm_wm_create {
	uint64_t va, size;
	uint32_t flags, window;
	uint64_t mmap_offset, reserved[2];
};
struct amm_wm_destroy {
	uint32_t window, pad;
	uint64_t reserved[2];
};
struct amm_wm_batch {
	uint64_t ops;
	uint32_t num_ops, window, flags, vm_timeline_syncobj_out;
	uint64_t vm_timeline_point;
	uint32_t ops_done, fail_index;
	uint64_t cpu_pages_mapped, cpu_pages_unmapped, reserved[2];
};
struct amm_wm {
	uint32_t op, pad;
	union {
		struct amm_wm_query   query;
		struct amm_wm_create  create;
		struct amm_wm_destroy destroy;
		struct amm_wm_batch   batch;
	} u;
};
#define AMM_IOCTL_WINMAP     _IOWR('d', 0x40 + 0x5B, struct amm_wm)
#define AMM_WM_VERSION       1u
#define AMM_WM_QUERY         0u
#define AMM_WM_CREATE        1u
#define AMM_WM_DESTROY       2u
#define AMM_WM_BATCH         3u
#define AMM_WM_OP_MAP        1u
#define AMM_WM_OP_UNMAP      2u
#define AMM_WM_CPU_READ      (1u << 0)
#define AMM_WM_CPU_WRITE     (1u << 1)
#define AMM_WM_SKIP_CPU      (1u << 8)
#define AMM_WM_SKIP_GPU      (1u << 9)
_Static_assert(sizeof(struct amm_wm_op) == 40 && sizeof(struct amm_wm_query) == 64 && sizeof(struct amm_wm_create) == 48 &&
                   sizeof(struct amm_wm_batch) == 72 && sizeof(struct amm_wm) == 80,
               "winmap uapi sizes");

#if defined(AMMBENCH_CHECK_UAPI) && defined(DRM_IOCTL_AMDGPU_BC250_WINMAP)
_Static_assert(AMM_IOCTL_WINMAP == DRM_IOCTL_AMDGPU_BC250_WINMAP && AMM_WM_VERSION == AMDGPU_BC250_WINMAP_VERSION, "winmap ioctl");
_Static_assert(sizeof(struct amm_wm) == sizeof(struct drm_amdgpu_bc250_winmap) && sizeof(struct amm_wm_op) == sizeof(struct drm_amdgpu_bc250_winmap_op),
               "winmap struct sizes");
_Static_assert(offsetof(struct amm_wm, u.batch.fail_index) == offsetof(struct drm_amdgpu_bc250_winmap, u.batch.fail_index) &&
                   offsetof(struct amm_wm, u.batch.cpu_pages_unmapped) == offsetof(struct drm_amdgpu_bc250_winmap, u.batch.cpu_pages_unmapped) &&
                   offsetof(struct amm_wm, u.create.mmap_offset) == offsetof(struct drm_amdgpu_bc250_winmap, u.create.mmap_offset) &&
                   offsetof(struct amm_wm, u.query.max_pinned) == offsetof(struct drm_amdgpu_bc250_winmap, u.query.max_pinned) &&
                   offsetof(struct amm_wm_op, gpu_flags) == offsetof(struct drm_amdgpu_bc250_winmap_op, gpu_flags),
               "winmap field offsets");
_Static_assert(AMM_WM_QUERY == AMDGPU_BC250_WINMAP_QUERY && AMM_WM_CREATE == AMDGPU_BC250_WINMAP_CREATE &&
                   AMM_WM_DESTROY == AMDGPU_BC250_WINMAP_DESTROY && AMM_WM_BATCH == AMDGPU_BC250_WINMAP_BATCH &&
                   AMM_WM_OP_MAP == AMDGPU_BC250_WINMAP_OP_MAP && AMM_WM_OP_UNMAP == AMDGPU_BC250_WINMAP_OP_UNMAP &&
                   AMM_WM_CPU_READ == AMDGPU_BC250_WINMAP_CPU_READ && AMM_WM_CPU_WRITE == AMDGPU_BC250_WINMAP_CPU_WRITE &&
                   AMM_WM_SKIP_CPU == AMDGPU_BC250_WINMAP_SKIP_CPU && AMM_WM_SKIP_GPU == AMDGPU_BC250_WINMAP_SKIP_GPU &&
                   AMM_VM_EXPLICIT_SYNC == AMDGPU_VM_EXPLICIT_SYNC,
               "winmap ops and flags");
#endif

/* ------------------------------------------------------------------------------------------------------------
 * Configuration
 * ---------------------------------------------------------------------------------------------------------- */
#define PS     12
#define PAGE   ((uint64_t)4096)
#define KIB    ((uint64_t)1024)
#define MIB    ((uint64_t)1024 * 1024)
#define NPROBE 256
#define JOBCAP 4096

enum { S_BASELINE, S_LAZY, S_BATCH_ZAP, S_BATCH_MUNMAP, S_NOPH, S_POPULATE, S_VIEW_MOVE, S_REVIVE, S_AMMWIN, S_COUNT };
#define S_CLASSIC S_AMMWIN /* the strategies over views of a memfd or of GEM buffers; ammwin brings its own backing */
static const char* const strat_name[S_COUNT] = {"baseline", "lazy", "batch-zap", "batch-munmap-coalesce", "no-placeholder",
                                                "populate", "view-move", "revive", "ammwin"};
/* Whether a read of an unmapped guest address can return pool data ("stale read"). */
static const char* const strat_stale[S_COUNT] = {"no", "until-remap-or-evict", "always", "until-flush", "no", "no", "no",
                                                 "own-old-data-until-evicted", "no"};

enum { B_MEMFD, B_GEM, B_AMMWIN };
enum { VM_AUTO, VM_DIRECT, VM_KYTY, VM_PREFIX };
static const char* const viewmap_name[] = {"auto", "direct", "kyty", "prefix"};
enum { T_NONE, T_FIRST, T_ALL };
static const char* const touch_name[] = {"none", "first", "all"};
enum { ZC_AUTO, ZC_PMADVISE, ZC_MADVISE };

static struct {
	const char* trace;
	uint64_t    pool_base, pool_size, block, va_base;
	int         backing;
	const char* device;
	int         prealloc, gpu_va, gpu_va_wait;
	int         viewmap;
	int         threads, pin;
	int         touch, toucher_spinner, touch_read;
	double      rate;
	int         pace_trace;
	double      speed;
	int         pool_given;
	long        limit;
	int         repeat;
	int         evict_ahead;
	uint64_t    evict_free;
	int         cmdbuf, flush_every, zap_on_map_flush, zap_call;
	uint64_t    span_gap;
	int         stale_max;
	uint64_t    revive_max;
	int         park_guard, no_merge;
	int         calib_ms;
	int         verify;
	long        vma_sample;
	int         strat;
	int         max_window_gib;
	int         runs, quiet;
	int         aw_flush, aw_batch, aw_mock;
	int         aw_winmap, wm_skip_gpu; /* --backing winmap: the ammwin strategy over DRM_IOCTL_AMDGPU_BC250_WINMAP */
} cfg = {
    .trace       = "/dev/shm/gta-drive-maps.txt",
    .pool_base   = 0x182800000ull,
    .pool_size   = 0x185c00000ull,
    .block       = 16 * MIB,
    .device      = "/dev/dri/renderD128",
    .threads     = 15,
    .pin         = 1,
    .touch       = T_ALL,
    .toucher_spinner = 1,
    .repeat      = 1,
    .evict_free  = 256 * MIB,
    .cmdbuf      = 8,
    .flush_every = 64,
    .stale_max   = 4096,
    .speed       = 1.0,
    .revive_max  = 1536 * MIB,
    .calib_ms    = 1000,
    .verify      = 1,
    .max_window_gib = 64,
    .runs        = 1,
    .aw_flush    = -1, /* ammwin: ipi-batch where the module offers it, else zap (aw_open) */
    .aw_batch    = 1,
};

/* ------------------------------------------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------------------------------------- */
static void gem_destroy(void);
static void gem_va_init(void);

static void die(const char* fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "ammbench: ");
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	fflush(stdout);
	gem_destroy();
	exit(2);
}

static inline uint64_t now_ns(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static inline void cpu_relax(void) {
#if defined(__x86_64__) || defined(__i386__)
	__builtin_ia32_pause();
#endif
}

static void* xcalloc(size_t n, size_t size) {
	void* p = calloc(n ? n : 1, size);
	if (p == NULL) {
		die("out of memory (%zu x %zu bytes)", n, size);
	}
	return p;
}

static const char* errname(int e) {
	switch (e) {
		case 0: return "ok";
		case EINVAL: return "EINVAL";
		case EFAULT: return "EFAULT";
		case EACCES: return "EACCES";
		case EPERM: return "EPERM";
		case ENOMEM: return "ENOMEM";
		case EBADF: return "EBADF";
		case ENOSYS: return "ENOSYS";
		case ENODEV: return "ENODEV";
		case ENOTTY: return "ENOTTY";
		case EOPNOTSUPP: return "EOPNOTSUPP";
		case ESRCH: return "ESRCH";
		case EBUSY: return "EBUSY";
		case ENOSPC: return "ENOSPC";
		case ETIME: return "ETIME";
		default: return strerror(e);
	}
}

/* Latency samples of one kind of operation, in ns. */
typedef struct {
	uint32_t* v;
	size_t    n, cap;
	uint64_t  sum;
} lat_t;
static void lat_add(lat_t* l, uint64_t ns) {
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 4096;
		l->v   = realloc(l->v, l->cap * sizeof(uint32_t));
		if (l->v == NULL) {
			die("out of memory (latency samples)");
		}
	}
	l->v[l->n++] = ns > UINT32_MAX ? UINT32_MAX : (uint32_t)ns;
	l->sum += ns;
}
static int cmp_u32(const void* a, const void* b) {
	const uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
	return x < y ? -1 : x > y;
}
/* mean, median and 99th percentile in microseconds; zeros when there are no samples */
static void lat_stats(lat_t* l, double* mean, double* med, double* p99) {
	*mean = *med = *p99 = 0;
	if (l->n == 0) {
		return;
	}
	qsort(l->v, l->n, sizeof(uint32_t), cmp_u32);
	*mean = (double)l->sum / (double)l->n / 1e3;
	*med  = l->v[l->n / 2] / 1e3;
	*p99  = l->v[(size_t)((double)(l->n - 1) * 0.99)] / 1e3;
}

/* ------------------------------------------------------------------------------------------------------------
 * Syscall wrappers: every mapping syscall of the model goes through one of these, which times it (g_acc) and
 * counts it by kind. Bookkeeping between the calls is never inside a timed section.
 * ---------------------------------------------------------------------------------------------------------- */
enum { SC_MMAP_VIEW, SC_MMAP_WHOLE, SC_MMAP_PH, SC_MUNMAP, SC_MREMAP, SC_MPROTECT, SC_MADVISE, SC_PMADVISE, SC_GEM_VA, SC_SYNC_WAIT, SC_AMMWIN, SC_N };
static const char* const sc_name[SC_N] = {"mmap_view", "mmap_whole", "mmap_placeholder", "munmap",  "mremap",
                                          "mprotect",  "madvise",    "process_madvise",  "gem_va",  "syncobj_wait", "ammwin_batch"};
static uint64_t g_sc[SC_N];
static uint64_t g_acc; /* ns inside the wrapped syscalls so far (mapper thread only) */

static void* sc_mmap(int kind, void* addr, size_t len, int prot, int flags, int fd, uint64_t off) {
	const uint64_t t0 = now_ns();
	void*          p  = mmap(addr, len, prot, flags, fd, (off_t)off);
	g_acc += now_ns() - t0;
	g_sc[kind]++;
	return p;
}
static int sc_munmap(void* addr, size_t len) {
	const uint64_t t0 = now_ns();
	const int      r  = munmap(addr, len);
	g_acc += now_ns() - t0;
	g_sc[SC_MUNMAP]++;
	return r;
}
static void* sc_mremap(void* old, size_t len, int flags, void* dst) {
	const uint64_t t0 = now_ns();
	void*          p  = mremap(old, len, len, flags, dst);
	g_acc += now_ns() - t0;
	g_sc[SC_MREMAP]++;
	return p;
}
static int sc_mprotect(void* addr, size_t len, int prot) {
	const uint64_t t0 = now_ns();
	const int      r  = mprotect(addr, len, prot);
	g_acc += now_ns() - t0;
	g_sc[SC_MPROTECT]++;
	return r;
}
static int sc_madvise(void* addr, size_t len, int advice) {
	const uint64_t t0 = now_ns();
	const int      r  = madvise(addr, len, advice);
	g_acc += now_ns() - t0;
	g_sc[SC_MADVISE]++;
	return r;
}
/* Kyty's UnmapViewPreservePlaceholder (memoryAddressSpace.inc): same flags. */
static void placeholder(uint64_t va, uint64_t len) {
	if (sc_mmap(SC_MMAP_PH, (void*)va, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) {
		die("placeholder mmap at 0x%" PRIx64 " +0x%" PRIx64 " failed: %s", va, len, strerror(errno));
	}
}

/* ------------------------------------------------------------------------------------------------------------
 * Engine state
 * ---------------------------------------------------------------------------------------------------------- */
enum { ST_PH = 0, ST_LIVE = 1, ST_STALE = 2, ST_ZAPPED = 3, ST_PROTNONE = 4, ST_CACHED = 5 };

typedef struct {
	uint64_t      va, size, off; /* off: bytes from the start of the backing */
	uint64_t      toff;          /* the trace's offset for these bytes (revive places them itself: off differs) */
	uint32_t      mark;
	int32_t       probe_slot;
	uint8_t       live, moved, touch_queued, aw_pending; /* aw_pending: ammwin, touch once its MAP went out */
	atomic_uchar  touch_done;
} map_t;

typedef struct {
	uint64_t va, size, off;
	uint32_t remaining; /* pages of [va, va+size) that still belong to this entry */
	uint8_t  queued;
} stale_t;

typedef struct {
	uint64_t va, len;
} run_t;

static uint64_t  g_va_lo, g_va_pages; /* the reserved guest window */
static uint64_t  g_bk_size, g_bk_pages; /* the backing: whole blocks covering the pool */
static uint32_t  g_nblocks;
static uint32_t* va_owner;   /* mapping id + 1 of the live mapping at this guest page, 0 none */
static uint8_t*  va_state;   /* ST_* */
static uint32_t* va_sid;     /* stale entry id + 1 that owns this guest page, 0 none */
static uint32_t* pool_owner; /* mapping id + 1 holding this backing page */
static uint8_t*  pool_home;  /* view-move: the page's view is parked at its home address */
static uint8_t*  pool_cut;   /* view-move: a view was cut at the start of this page (a VMA boundary may be there) */

static map_t*   g_maps;
static uint32_t g_nmaps, g_maps_cap, g_oldest, g_mark;
static stale_t* g_stale;
static uint32_t g_nstale, g_stale_cap, g_stale_head;
static uint64_t g_stale_active;
static uint32_t* g_q;
static size_t   g_qn, g_qcap;
static run_t*   g_runs;
static size_t   g_nruns, g_runs_cap;

static uint64_t g_live_bytes, g_peak_bytes, g_nlive;
static uint64_t g_maps_done, g_unmaps_done, g_pieces, g_flushes, g_flush_ranges, g_flush_calls, g_evicted, g_revives;
static uint64_t g_move_fallback, g_move_split, g_pop_fail, g_zap_refused, g_zap_partial, g_evict_batches, g_victims;
static uint64_t g_victims_va, g_victims_pool, g_evict_unmaps;
static uint64_t g_bind_ns, g_map_bytes;
/* a trace with its own unmaps (U lines) */
static int      g_explicit;
/* a trace with timestamps (the last column), command-buffer ends (B lines) and pool lines ("# pool base size") */
static int      g_has_batch, g_pool_lines;
static uint64_t g_ts_missing, g_ts_first = UINT64_MAX, g_ts_last, g_trace_batches, g_pace_late, g_pace_lag_max_ns;
static uint64_t g_trace_unmaps, g_unmap_nothing, g_splits, g_implicit_unmaps, g_trace_aliases, g_trace_u_outside;
/* revive: the model's own pool allocator and the soft-free cache */
typedef struct {
	uint64_t off, len;
} ext_t;
enum { EV_BOUND, EV_POOL, EV_OVERLAP, EV_FINAL, EV_N };
static ext_t*   g_free;
static size_t   g_nfree, g_free_cap;
static uint64_t g_free_bytes, g_pool_lo, g_pool_hi;
static uint64_t g_cache_bytes, g_cache_peak, g_ev[EV_N], g_ev_bytes;
static uint64_t g_revive_hits, g_revive_hit_bytes, g_revive_frag, g_revive_forced;
static int      g_pop_errno, g_zap_errno, g_direct_refused;
static int      g_zap_dead, g_no_merge, g_viewmap;
static const char* g_zap_how = "n/a";
static int      g_pidfd = AMM_PIDFD_SELF_THREAD;
static lat_t    L_map, L_view, L_bind, L_unmap, L_unbind, L_flush, L_touch;
static uint64_t g_touch_wait_ns, g_bo_create_ns, g_bo_created;

/* backing */
static int      g_memfd = -1, g_drm_fd = -1;
typedef struct {
	uint32_t handle;
	uint64_t mmap_off;
} bo_t;
static bo_t*    g_bo;
static uint8_t* g_park; /* view-move: home address of backing byte 0 */
static uint32_t g_syncobj;
static uint64_t g_va_next, g_va_point;
static int      g_va_explicit, g_prt_net, g_va_timeouts;

/* threads */
typedef struct {
	_Alignas(64) _Atomic uint64_t iters;
	_Atomic uint64_t touch_ns, touch_n, segv;
	int              idx, cpu;
	pthread_t        th;
} spin_t;
typedef struct {
	uint64_t va, size;
	uint32_t id;
} job_t;
static spin_t*             g_spin;
static int                 g_nspin;
static _Atomic int         g_stop;
static _Atomic uintptr_t   g_probe[NPROBE];
static job_t               g_jobs[JOBCAP];
static _Atomic uint64_t    g_job_head, g_job_claim, g_job_done;
static int                 g_touch_async;

static __thread sigjmp_buf            t_jmp;
static __thread volatile sig_atomic_t t_guard;

/* ammwin backend (see "ammwin backend" below) */
#define AW_SCRATCH (32 * MIB) /* window space past the guest addresses: checks of pool contents (self-test, verify) */
#define AW_BLKPAGE (2 * MIB)  /* after it: one page per pool block, mapped at the block's first use and left mapped */
#define AW_TAG     0x616d6d77696e0000ull
static int                 g_aw_fd = -1;
static struct amm_aw_info  g_aw_info;
static struct amm_aw_op*   g_aw_q; /* ops queued for the next AMMWIN_IOC_BATCH */
static uint32_t            g_aw_qn, g_aw_qcap;
static uint64_t            g_aw_scratch, g_aw_blkpages;
static uint8_t*            g_aw_blk; /* pool blocks (of the module's block size) that have their pages */
static struct amm_aw_batch g_aw_last; /* the module's answer to the last queue flush */
static uint32_t            g_aw_last_n;
static uint64_t            g_aw_ops, g_aw_flushes, g_aw_flush_cpus, g_aw_installed, g_aw_cleared, g_aw_replaced, g_aw_forced;
static uint64_t            g_aw_probes, g_aw_stale, g_aw_verify_ns;
static int                 g_aw_book_only, g_aw_implicit, g_aw_flush_auto;
static uint64_t            g_aw_hull_lo, g_aw_hull_hi;
static void                aw_open(uint64_t va_lo, uint64_t va_hi, uint64_t bk_size);
static void                aw_flush(void);
static uint64_t            aw_verify(void);
static void                touch_after_map(uint32_t id);
static uint64_t            vmas_in(uint64_t lo, uint64_t hi);

static inline int      bk_fd(void) { return cfg.backing == B_GEM ? g_drm_fd : g_memfd; }
static inline uint64_t bk_off(uint32_t blk) { return cfg.backing == B_GEM ? g_bo[blk].mmap_off : (uint64_t)blk * cfg.block; }
static inline const char* backing_name(void) {
	if (cfg.aw_winmap) {
		return cfg.wm_skip_gpu ? "winmap-skip-gpu" : "winmap";
	}
	return cfg.backing == B_GEM ? "gem" : cfg.backing == B_AMMWIN ? (cfg.aw_mock ? "ammwin-mock" : "ammwin") : "memfd";
}
/* winmap with its GPU side: each op also maps or unmaps the range in the fd's GPU VM, as gem --gpu-va does */
static inline int wm_gpu(void) { return cfg.aw_winmap && !cfg.wm_skip_gpu; }
static inline const char* view_name(void) { return cfg.backing == B_AMMWIN ? "n/a" : viewmap_name[g_viewmap]; }

/* ------------------------------------------------------------------------------------------------------------
 * GEM backend (amdgpu render node). Untested on the build host: every ioctl is checked, a failure ends the run.
 * ---------------------------------------------------------------------------------------------------------- */
static int gem_ioctl(unsigned long req, void* arg) {
	int r;
	do {
		r = ioctl(g_drm_fd, req, arg);
	} while (r == -1 && (errno == EINTR || errno == EAGAIN));
	return r == -1 ? -errno : 0;
}

static void gem_destroy(void) {
	if (g_drm_fd < 0) {
		return;
	}
	if (g_bo != NULL) {
		for (uint32_t i = 0; i < g_nblocks; i++) {
			if (g_bo[i].handle != 0) {
				struct amm_drm_gem_close c = {g_bo[i].handle, 0};
				gem_ioctl(AMM_IOCTL_GEM_CLOSE, &c);
				g_bo[i].handle = 0;
			}
		}
	}
	if (g_syncobj != 0) {
		struct amm_drm_syncobj_destroy d = {g_syncobj, 0};
		gem_ioctl(AMM_IOCTL_SYNCOBJ_DESTROY, &d);
		g_syncobj = 0;
	}
	close(g_drm_fd); /* the kernel drops the fd's GPU VM, its mappings and every remaining handle here */
	g_drm_fd = -1;
}

/* Kyty's VaOp (gemBacking.h): REPLACE/CLEAR with the page flags, AMDGPU_VM_EXPLICIT_SYNC where the kernel takes it,
 * the update's fence on a timeline syncobj where the kernel has the 6.16 fields. Timed and counted. */
static int gem_va_op(uint32_t op, uint32_t handle, uint64_t va, uint64_t off, uint64_t size, uint32_t flags) {
	struct amm_gem_va v;
	memset(&v, 0, sizeof(v));
	v.handle       = handle;
	v.operation    = op;
	v.flags        = flags | (g_va_explicit ? AMM_VM_EXPLICIT_SYNC : 0u);
	v.va_address   = va;
	v.offset_in_bo = off;
	v.map_size     = size;
	if (g_syncobj != 0) {
		v.vm_timeline_syncobj_out = g_syncobj;
		v.vm_timeline_point       = ++g_va_next;
	}
	const uint64_t t0 = now_ns();
	const int      r  = gem_ioctl(AMM_IOCTL_GEM_VA, &v);
	g_acc += now_ns() - t0;
	g_sc[SC_GEM_VA]++;
	if (r == 0 && g_syncobj != 0) {
		g_va_point = v.vm_timeline_point;
	}
	return r;
}

/* Waits until timeline point `point` signaled (the page-table update is done), at most timeout_ms. */
static int gem_va_wait(uint64_t point, int timeout_ms) {
	if (g_syncobj == 0 || point == 0) {
		return 0;
	}
	uint32_t                             handle = g_syncobj;
	struct amm_drm_syncobj_timeline_wait w;
	memset(&w, 0, sizeof(w));
	w.handles       = (uintptr_t)&handle;
	w.points        = (uintptr_t)&point;
	w.timeout_nsec  = (int64_t)now_ns() + (int64_t)timeout_ms * 1000000;
	w.count_handles = 1;
	w.flags         = AMM_SYNCOBJ_WAIT_ALL | AMM_SYNCOBJ_WAIT_FOR_SUBMIT;
	const uint64_t t0 = now_ns();
	const int      r  = gem_ioctl(AMM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &w);
	g_acc += now_ns() - t0;
	g_sc[SC_SYNC_WAIT]++;
	return r;
}

static void gem_open(void) {
	g_drm_fd = open(cfg.device, O_RDWR | O_CLOEXEC);
	if (g_drm_fd < 0) {
		die("open %s failed: %s", cfg.device, strerror(errno));
	}
	char                   name[32] = {0};
	struct amm_drm_version v;
	memset(&v, 0, sizeof(v));
	v.name     = name;
	v.name_len = sizeof(name) - 1;
	int r      = gem_ioctl(AMM_IOCTL_VERSION, &v);
	if (r != 0) {
		die("DRM_IOCTL_VERSION on %s failed: %s", cfg.device, strerror(-r));
	}
	if (strcmp(name, "amdgpu") != 0) {
		die("%s is driven by '%s', not amdgpu: --backing %s needs an amdgpu render node (use --backing memfd here)",
		    cfg.device, name, cfg.aw_winmap ? "winmap" : "gem");
	}
	g_bo = xcalloc(g_nblocks, sizeof(bo_t));
	if (cfg.gpu_va) {
		gem_va_init();
	}
}

/* The fd's GPU VM set up as Kyty does it (gem --gpu-va, and winmap with its GPU side): timeline syncobj, explicit
 * sync, the PRT net over the guest window. */
static void gem_va_init(void) {
	int r;
	/* Timeline syncobj for the updates' fences, as Kyty's InitVaTimeline: probed with a CLEAR nothing maps. */
	struct amm_drm_syncobj_create c = {0, 0};
	if (gem_ioctl(AMM_IOCTL_SYNCOBJ_CREATE, &c) == 0) {
		g_syncobj = c.handle;
		if (gem_va_op(AMM_VA_OP_CLEAR, 0, AMM_VA_PROBE_ADDRESS, 0, 0x1000, 0) != 0 || gem_va_wait(g_va_point, 200) != 0) {
			struct amm_drm_syncobj_destroy d = {g_syncobj, 0};
			gem_ioctl(AMM_IOCTL_SYNCOBJ_DESTROY, &d);
			g_syncobj = 0;
			g_va_next = g_va_point = 0;
		}
	}
	/* AMDGPU_VM_EXPLICIT_SYNC, as Kyty's InitVaExplicit: probed with a CLEAR. */
	g_va_explicit = 1;
	if (gem_va_op(AMM_VA_OP_CLEAR, 0, AMM_VA_PROBE_ADDRESS, 0, 0x1000, 0) != 0) {
		g_va_explicit = 0;
	}
	/* The PRT net over the guest window (Kyty's InstallPrtNet; it needs explicit sync there too). */
	if (g_va_explicit) {
		const uint64_t gib   = 1024 * MIB;
		const uint64_t start = g_va_lo & ~(gib - 1);
		const uint64_t end   = (g_va_lo + (g_va_pages << PS) + gib - 1) & ~(gib - 1);
		r                    = gem_va_op(AMM_VA_OP_REPLACE, 0, start, 0, end - start, AMM_VM_PAGE_PRT);
		g_prt_net            = r == 0;
		if (r != 0) {
			fprintf(stderr, "ammbench: no PRT net: GEM_VA REPLACE PRT over [0x%" PRIx64 ", 0x%" PRIx64 ") failed: %s\n", start, end,
			        strerror(-r));
		}
	}
	fprintf(stderr, "ammbench: %s: GPU VA on (own VM of this fd): timeline syncobj %s, explicit sync %s, PRT net %s; unmaps %s\n",
	        backing_name(), g_syncobj ? "yes" : "no", g_va_explicit ? "yes" : "no", g_prt_net ? "yes" : "no",
	        g_va_explicit ? "REPLACE to PRT" : "CLEAR");
}

/* Creates block `blk`'s buffer on first use, as Kyty's CreateBlockBo: 16 MiB, GTT, 2 MiB alignment, always valid,
 * then GEM_MMAP for the DRM mmap offset. One byte is written through a mapping so that TTM allocates the pages
 * here and not inside a timed operation (Kyty's promotion copies into the buffer, which does the same). */
static void block_ready(uint32_t blk) {
	if ((cfg.backing != B_GEM && !cfg.aw_winmap) || g_bo[blk].handle != 0) {
		return;
	}
	const uint64_t       t0 = now_ns();
	union amm_gem_create c;
	memset(&c, 0, sizeof(c));
	c.in.bo_size      = cfg.block;
	c.in.alignment    = 2 * MIB;
	c.in.domains      = AMM_GEM_DOMAIN_GTT;
	c.in.domain_flags = AMM_GEM_CREATE_VM_ALWAYS_VALID;
	int r             = gem_ioctl(AMM_IOCTL_GEM_CREATE, &c);
	if (r != 0) {
		die("GEM_CREATE of block %u (%" PRIu64 " MiB, GTT, always valid) failed after %" PRIu64 " blocks: %s", blk, cfg.block / MIB,
		    g_bo_created, strerror(-r));
	}
	g_bo[blk].handle = c.out.handle;
	union amm_gem_mmap m;
	memset(&m, 0, sizeof(m));
	m.in.handle = c.out.handle;
	r           = gem_ioctl(AMM_IOCTL_GEM_MMAP, &m);
	if (r != 0) {
		die("GEM_MMAP of block %u failed: %s", blk, strerror(-r));
	}
	g_bo[blk].mmap_off = m.out.addr_ptr;
	uint8_t* p;
	if (g_park != NULL) {
		p = mmap(g_park + (uint64_t)blk * cfg.block, cfg.block, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_drm_fd,
		         (off_t)g_bo[blk].mmap_off);
	} else {
		p = mmap(NULL, cfg.block, PROT_READ | PROT_WRITE, MAP_SHARED, g_drm_fd, (off_t)g_bo[blk].mmap_off);
	}
	if (p == MAP_FAILED) {
		die("mmap of block %u through the DRM offset failed: %s", blk, strerror(errno));
	}
	*(volatile uint8_t*)p = 0;
	if (g_park != NULL) {
		memset(pool_home + ((uint64_t)blk * cfg.block >> PS), 1, cfg.block >> PS);
	} else {
		munmap(p, cfg.block);
	}
	g_bo_created++;
	g_bo_create_ns += now_ns() - t0;
}

/* ------------------------------------------------------------------------------------------------------------
 * Fault guard: spinners read guest pages the mapper may unmap under them, the self-test reads unmapped pages on
 * purpose. A guarded thread jumps back; anything else is a bug and ends the process.
 * ---------------------------------------------------------------------------------------------------------- */
static void on_fault(int sig, siginfo_t* si, void* uc) {
	(void)uc;
	if (t_guard) {
		siglongjmp(t_jmp, 1);
	}
	char      msg[160];
	const int n = snprintf(msg, sizeof(msg), "ammbench: unexpected %s at address %p outside a guarded access\n",
	                       sig == SIGBUS ? "SIGBUS" : "SIGSEGV", si->si_addr);
	if (write(2, msg, (size_t)n) < 0) {
	}
	signal(sig, SIG_DFL);
	raise(sig);
}
static void install_fault_handler(void) {
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_fault;
	sa.sa_flags     = SA_SIGINFO | SA_NODEFER;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
}
/* 0: the byte at `va` is readable (returned in *out); -1: the read faults */
static int probe_read(uint64_t va, uint8_t* out) {
	volatile int r = 0;
	t_guard        = 1;
	if (sigsetjmp(t_jmp, 0) == 0) {
		const uint8_t b = *(volatile uint8_t*)va;
		if (out != NULL) {
			*out = b;
		}
	} else {
		r = -1;
	}
	t_guard = 0;
	return r;
}

/* ------------------------------------------------------------------------------------------------------------
 * Engine setup
 * ---------------------------------------------------------------------------------------------------------- */
static void engine_init(uint64_t va_lo, uint64_t va_hi, uint64_t bk_size, uint32_t max_maps) {
	if (sysconf(_SC_PAGESIZE) != (long)PAGE) {
		die("this tool assumes 4 KiB pages");
	}
	g_va_lo    = va_lo;
	g_va_pages = (va_hi - va_lo) >> PS;
	g_bk_size  = bk_size;
	g_bk_pages = bk_size >> PS;
	g_nblocks  = (uint32_t)(bk_size / cfg.block);
	g_viewmap  = cfg.viewmap != VM_AUTO ? cfg.viewmap : cfg.backing == B_GEM ? VM_KYTY : VM_DIRECT;
	g_no_merge = cfg.no_merge;

	/* The guest window: one PROT_NONE reservation at the guest addresses themselves (ammwin: the device's VMA, aw_open). */
	void* w = cfg.backing == B_AMMWIN ? (void*)va_lo : mmap((void*)va_lo, va_hi - va_lo, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
	if (w != (void*)va_lo) {
		if (w != MAP_FAILED) {
			munmap(w, va_hi - va_lo);
		}
		die("cannot reserve the guest window [0x%" PRIx64 ", 0x%" PRIx64 "): %s", va_lo, va_hi,
		    w == MAP_FAILED ? strerror(errno) : "the kernel placed it elsewhere (no MAP_FIXED_NOREPLACE before Linux 4.17)");
	}
	va_owner   = xcalloc(g_va_pages, sizeof(uint32_t));
	va_state   = xcalloc(g_va_pages, 1);
	va_sid     = xcalloc(g_va_pages, sizeof(uint32_t));
	pool_owner = xcalloc(g_bk_pages, sizeof(uint32_t));
	pool_home  = xcalloc(g_bk_pages + 1, 1);
	pool_cut   = xcalloc(g_bk_pages + 1, 1);
	g_maps_cap = max_maps;
	if (g_pool_hi == 0) { /* no pool range given (self-test, probe): the whole backing */
		g_pool_lo = 0;
		g_pool_hi = bk_size;
	}
	g_maps     = xcalloc(max_maps, sizeof(map_t));
	g_stale_cap = max_maps + 16;
	g_stale    = xcalloc(g_stale_cap, sizeof(stale_t));

	if (cfg.strat == S_VIEW_MOVE) {
		/* The parking arena has a hole wherever a view is out at a guest address. Among the kernel's own mmap area
		 * such a hole is the next address an unhinted mmap of any thread gets (malloc did, in the first version of
		 * this tool), and the mremap that parks the view again would silently replace that mapping. So the arena
		 * sits at a fixed address just below the guest window, far below the addresses the kernel hands out, as
		 * Kyty's guest reservations do. That makes the collision improbable, not impossible: --park-guard keeps
		 * every hole covered by a PROT_NONE mapping instead, at one more mmap per map. */
		const uint64_t gib  = 1024 * MIB;
		const uint64_t want = ((va_lo - bk_size) & ~(gib - 1)) - gib;
		g_park = mmap((void*)want, bk_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
		if (g_park != (void*)want) {
			if (g_park != MAP_FAILED) {
				munmap(g_park, bk_size);
			}
			g_park = mmap(NULL, bk_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
			if (g_park == MAP_FAILED) {
				die("cannot reserve the %" PRIu64 " MiB parking arena: %s", bk_size / MIB, strerror(errno));
			}
			if (!cfg.park_guard) {
				cfg.park_guard = 1;
				fprintf(stderr, "ammbench: view-move: no room for the parking arena below the guest window; it is in the kernel's mmap "
				                "area, so --park-guard is on\n");
			}
		}
	}
	if (cfg.backing == B_MEMFD) {
		g_memfd = (int)syscall(SYS_memfd_create, "ammbench-pool", MFD_CLOEXEC);
		if (g_memfd < 0 || ftruncate(g_memfd, (off_t)bk_size) != 0) {
			die("memfd of %" PRIu64 " MiB failed: %s", bk_size / MIB, strerror(errno));
		}
		if (g_park != NULL) {
			if (mmap(g_park, bk_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_memfd, 0) == MAP_FAILED) {
				die("parking view of the memfd failed: %s", strerror(errno));
			}
			memset(pool_home, 1, g_bk_pages);
		}
	} else if (cfg.backing == B_AMMWIN) {
		aw_open(va_lo, va_hi, bk_size);
	} else {
		gem_open();
		if (g_viewmap == VM_DIRECT) {
			fprintf(stderr, "ammbench: gem with --view-map direct: an always-valid buffer's DRM offset maps from its start only; "
			                "pieces at inner != 0 are expected to fail and fall back to kyty\n");
		}
		g_no_merge = g_no_merge || cfg.strat == S_VIEW_MOVE; /* VM_PFNMAP|VM_IO VMAs never merge */
		if (cfg.prealloc) {
			for (uint32_t b = 0; b < g_nblocks; b++) {
				block_ready(b);
			}
		}
	}
	install_fault_handler();
}

/* ------------------------------------------------------------------------------------------------------------
 * Views
 * ---------------------------------------------------------------------------------------------------------- */
/* A fresh CPU view of block `blk` bytes [inner, inner+len) at guest address `dst`, replacing what is there.
 *   direct: one mmap(MAP_SHARED|MAP_FIXED) at the piece's file offset. Kyty's memfd path and dma-buf path.
 *   kyty:   GemBacking::MapBoPiece for an always-valid buffer: mmap the whole block at an address of the kernel's
 *           choice, mremap(MREMAP_MAYMOVE|MREMAP_FIXED) the piece to dst, munmap the head and the tail.
 *   prefix: as kyty but only [0, inner+len) is mapped (no tail to unmap), and a piece at inner == 0 is one mmap. */
static void map_fresh(uint64_t dst, uint64_t len, uint32_t blk, uint64_t inner) {
	const int   pop  = cfg.strat == S_POPULATE;
	void* const d    = (void*)dst;
	const int   prot = PROT_READ | PROT_WRITE;
	if (g_viewmap == VM_DIRECT || (g_viewmap == VM_PREFIX && inner == 0)) {
		void* p = sc_mmap(SC_MMAP_VIEW, d, len, prot, MAP_SHARED | MAP_FIXED | (pop ? MAP_POPULATE : 0), bk_fd(), bk_off(blk) + inner);
		if (p == d) {
			return;
		}
		if (!(g_viewmap == VM_DIRECT && cfg.backing == B_GEM)) {
			die("view mmap at 0x%" PRIx64 " +0x%" PRIx64 " (block %u +0x%" PRIx64 ") failed: %s", dst, len, blk, inner, strerror(errno));
		}
		g_direct_refused = errno;
		g_viewmap        = VM_KYTY;
		fprintf(stderr, "ammbench: gem: mmap at DRM offset + 0x%" PRIx64 " refused (%s): view-map falls back to kyty for the rest\n", inner,
		        errname(g_direct_refused));
	}
	const uint64_t span  = g_viewmap == VM_PREFIX ? inner + len : cfg.block;
	uint8_t*       whole = sc_mmap(SC_MMAP_WHOLE, NULL, span, prot, MAP_SHARED, bk_fd(), bk_off(blk));
	if (whole == MAP_FAILED) {
		die("mmap of block %u (0x%" PRIx64 " bytes from its start) failed: %s", blk, span, strerror(errno));
	}
	void* const moved = sc_mremap(whole + inner, len, MREMAP_MAYMOVE | MREMAP_FIXED, d);
	const int   e     = errno;
	if (inner != 0) {
		sc_munmap(whole, inner);
	}
	if (inner + len < span) {
		sc_munmap(whole + inner + len, span - inner - len);
	}
	if (moved != d) {
		die("mremap of the piece to 0x%" PRIx64 " failed: %s", dst, strerror(e));
	}
	if (pop && sc_madvise(d, len, MADV_POPULATE_WRITE) != 0) {
		g_pop_errno = errno;
		g_pop_fail++;
	}
}

/* view-move: moves the view of backing bytes [p, p+len) from `src` to `dst` (one of them the parking arena).
 * One mremap when the range is one VMA (or the kernel moves several VMAs at once, Linux 6.17); otherwise one per
 * piece between the recorded cuts. */
static void move_view(uint64_t src, uint64_t dst, uint64_t p, uint64_t len) {
	const uint64_t pg = p >> PS, n = len >> PS;
	if (!g_no_merge) {
		if (sc_mremap((void*)src, len, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)dst) == (void*)dst) {
			goto done;
		}
		g_no_merge = 1; /* this kernel or backing does not move the range in one call: by cuts from now on */
		fprintf(stderr, "ammbench: view-move: mremap of a range of several VMAs failed (%s): moving piece by piece from now on\n",
		        errname(errno));
	}
	uint64_t s = 0;
	for (uint64_t i = 1; i <= n; i++) {
		if (i == n || pool_cut[pg + i]) {
			if (sc_mremap((void*)(src + (s << PS)), (i - s) << PS, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)(dst + (s << PS))) !=
			    (void*)(dst + (s << PS))) {
				die("view-move: mremap 0x%" PRIx64 " -> 0x%" PRIx64 " +0x%" PRIx64 " failed: %s", src + (s << PS), dst + (s << PS),
				    (i - s) << PS, strerror(errno));
			}
			if (i != n) {
				g_move_split++;
			}
			s = i;
		}
	}
done:
	pool_cut[pg]     = 1;
	pool_cut[pg + n] = 1;
}

static void gpu_fail(const char* what, uint64_t va, uint64_t len, int r) {
	die("GEM_VA %s at 0x%" PRIx64 " +0x%" PRIx64 " failed: %s", what, va, len, strerror(-r));
}

/* ------------------------------------------------------------------------------------------------------------
 * Stale views (lazy, batch-zap, batch-munmap-coalesce, no-placeholder)
 * ---------------------------------------------------------------------------------------------------------- */
static void runs_reset(void) { g_nruns = 0; }
static void runs_add(uint64_t va, uint64_t len) {
	if (g_nruns == g_runs_cap) {
		g_runs_cap = g_runs_cap ? g_runs_cap * 2 : 256;
		g_runs     = realloc(g_runs, g_runs_cap * sizeof(run_t));
		if (g_runs == NULL) {
			die("out of memory (runs)");
		}
	}
	g_runs[g_nruns++] = (run_t) {va, len};
}
/* Appends the runs of entry `sid`'s pages that still belong to it and are in state `st` (-1: any). */
static void runs_of_entry(uint32_t sid, int st) {
	const stale_t* e  = &g_stale[sid];
	const uint64_t vp = (e->va - g_va_lo) >> PS, np = e->size >> PS;
	uint64_t       s  = UINT64_MAX;
	for (uint64_t i = 0; i <= np; i++) {
		const bool in = i < np && va_sid[vp + i] == sid + 1 && (st < 0 || va_state[vp + i] == st);
		if (in && s == UINT64_MAX) {
			s = i;
		} else if (!in && s != UINT64_MAX) {
			runs_add(e->va + (s << PS), (i - s) << PS);
			s = UINT64_MAX;
		}
	}
}
static inline void sid_consume(uint64_t page) {
	const uint32_t s = va_sid[page];
	if (s != 0) {
		stale_t* e = &g_stale[s - 1];
		if (--e->remaining == 0) {
			g_stale_active--;
		}
		va_sid[page] = 0;
	}
}
static uint32_t stale_add(const map_t* m, int state, int queued) {
	if (g_nstale == g_stale_cap) {
		die("stale table full");
	}
	const uint32_t sid = g_nstale++;
	const uint64_t vp = (m->va - g_va_lo) >> PS, np = m->size >> PS;
	g_stale[sid]      = (stale_t) {m->va, m->size, m->off, (uint32_t)np, (uint8_t)queued};
	for (uint64_t i = 0; i < np; i++) {
		va_state[vp + i] = (uint8_t)state;
		va_sid[vp + i]   = sid + 1;
	}
	g_stale_active++;
	return sid;
}
/* What is left of a stale entry gets its placeholder. */
static void stale_to_placeholder(uint32_t sid) {
	runs_reset();
	runs_of_entry(sid, -1);
	for (size_t i = 0; i < g_nruns; i++) {
		placeholder(g_runs[i].va, g_runs[i].len);
		const uint64_t vp = (g_runs[i].va - g_va_lo) >> PS, np = g_runs[i].len >> PS;
		for (uint64_t k = 0; k < np; k++) {
			va_state[vp + k] = ST_PH;
			sid_consume(vp + k);
		}
	}
}
/* The table's bound, as KYTY_AMM_LAZY_CPU_UNMAP_MAX: past it the oldest view gets its placeholder. */
static void stale_enforce_bound(void) {
	while (g_stale_active > (uint64_t)cfg.stale_max) {
		while (g_stale_head < g_nstale && g_stale[g_stale_head].remaining == 0) {
			g_stale_head++;
		}
		if (g_stale_head >= g_nstale) {
			break;
		}
		stale_to_placeholder(g_stale_head);
		g_evicted++;
	}
}

/* MADV_DONTNEED over g_runs: one process_madvise per 1024 ranges, or one madvise per range. */
static void zap_runs(void) {
	if (g_nruns == 0 || g_zap_dead) {
		return;
	}
	size_t i = 0;
	while (cfg.zap_call != ZC_MADVISE && g_zap_how[0] != 'm' && i < g_nruns) {
		static struct iovec iov[1024];
		const size_t        cnt   = g_nruns - i < 1024 ? g_nruns - i : 1024;
		uint64_t            bytes = 0;
		for (size_t k = 0; k < cnt; k++) {
			iov[k].iov_base = (void*)g_runs[i + k].va;
			iov[k].iov_len  = g_runs[i + k].len;
			bytes += g_runs[i + k].len;
		}
		const uint64_t t0 = now_ns();
		const long     r  = syscall(SYS_process_madvise, g_pidfd, iov, cnt, MADV_DONTNEED, 0u);
		g_acc += now_ns() - t0;
		g_sc[SC_PMADVISE]++;
		if (r < 0) {
			const int e = errno;
			if (g_pidfd == AMM_PIDFD_SELF_THREAD && (e == EBADF || e == EINVAL)) {
				const int fd = (int)syscall(SYS_pidfd_open, getpid(), 0);
				if (fd >= 0) {
					g_pidfd   = fd; /* a kernel before 6.14 has no PIDFD_SELF: a real pidfd of this process */
					g_zap_how = "process_madvise(pidfd_open)";
					continue;
				}
			}
			g_zap_errno = e;
			g_zap_how   = "madvise"; /* per-range fallback below */
			fprintf(stderr, "ammbench: process_madvise(MADV_DONTNEED) on this process failed (%s): one madvise per range instead\n",
			        errname(e));
			break;
		}
		if ((uint64_t)r != bytes) {
			g_zap_partial++; /* stopped at a range it refuses: the per-range path reports which */
			break;
		}
		if (g_zap_how[0] == 'n') {
			g_zap_how = "process_madvise(PIDFD_SELF)";
		}
		g_flush_calls++;
		i += cnt;
	}
	for (; i < g_nruns; i++) {
		if (sc_madvise((void*)g_runs[i].va, g_runs[i].len, MADV_DONTNEED) != 0) {
			g_zap_errno = errno;
			g_zap_refused++;
			if (g_zap_refused == 1) {
				fprintf(stderr, "ammbench: MADV_DONTNEED on a %s view refused (%s)%s\n", cfg.backing == B_GEM ? "GEM" : "memfd",
				        errname(g_zap_errno),
				        cfg.backing == B_GEM ? ": expected, TTM mappings are VM_PFNMAP|VM_IO; batch-zap then behaves as lazy" : "");
			}
			if (g_zap_refused >= 8) {
				g_zap_dead = 1; /* no point in asking again for every range */
				break;
			}
		} else {
			g_flush_calls++;
			if (g_zap_how[0] == 'n') {
				g_zap_how = "madvise";
			}
		}
	}
}

static int cmp_run(const void* a, const void* b) {
	const run_t* x = a;
	const run_t* y = b;
	return x->va < y->va ? -1 : x->va > y->va;
}
static void q_push(uint32_t sid) {
	if (g_qn == g_qcap) {
		g_qcap = g_qcap ? g_qcap * 2 : 256;
		g_q    = realloc(g_q, g_qcap * sizeof(uint32_t));
		if (g_q == NULL) {
			die("out of memory (queue)");
		}
	}
	g_q[g_qn++] = sid;
}

/* The end of a batch (every --flush-every unmaps, a synthetic command-buffer end, an eviction batch):
 *   batch-zap: one MADV_DONTNEED call over every queued range (the views stay);
 *   batch-munmap-coalesce: the queued ranges sorted, adjacent ones merged, one placeholder mmap per merged run. */
static void flush_queue(void) {
	if (cfg.strat == S_AMMWIN) { /* the end of a batch: the queued ops go out as one call */
		aw_flush();
		return;
	}
	if (g_qn == 0) {
		return;
	}
	const uint64_t a0 = g_acc;
	runs_reset();
	if (cfg.strat == S_BATCH_ZAP) {
		for (size_t k = 0; k < g_qn; k++) {
			g_stale[g_q[k]].queued = 0;
			if (g_stale[g_q[k]].remaining != 0) {
				runs_of_entry(g_q[k], ST_STALE);
			}
		}
		for (size_t i = 0; i < g_nruns; i++) {
			memset(va_state + ((g_runs[i].va - g_va_lo) >> PS), ST_ZAPPED, g_runs[i].len >> PS);
		}
		g_flush_ranges += g_nruns;
		zap_runs();
	} else {
		for (size_t k = 0; k < g_qn; k++) {
			g_stale[g_q[k]].queued = 0;
			if (g_stale[g_q[k]].remaining != 0) {
				runs_of_entry(g_q[k], -1);
			}
		}
		qsort(g_runs, g_nruns, sizeof(run_t), cmp_run);
		g_flush_ranges += g_nruns;
		size_t i = 0;
		while (i < g_nruns) {
			uint64_t start = g_runs[i].va, end = start + g_runs[i].len;
			size_t   j = i + 1;
			for (; j < g_nruns; j++) {
				const uint64_t gap = g_runs[j].va - end;
				if (gap != 0) {
					if (gap > cfg.span_gap) {
						break;
					}
					bool           clear = true; /* nothing live in the gap: a placeholder may cover it */
					const uint64_t gp    = (end - g_va_lo) >> PS;
					for (uint64_t k = 0; k < gap >> PS; k++) {
						if (va_state[gp + k] == ST_LIVE) {
							clear = false;
							break;
						}
					}
					if (!clear) {
						break;
					}
				}
				end = g_runs[j].va + g_runs[j].len;
			}
			placeholder(start, end - start);
			g_flush_calls++;
			const uint64_t vp = (start - g_va_lo) >> PS;
			for (uint64_t k = 0; k < (end - start) >> PS; k++) {
				va_state[vp + k] = ST_PH;
				sid_consume(vp + k);
			}
			i = j;
		}
	}
	g_qn = 0;
	g_flushes++;
	lat_add(&L_flush, g_acc - a0);
}

/* ------------------------------------------------------------------------------------------------------------
 * Map and unmap
 * ---------------------------------------------------------------------------------------------------------- */
static void touch_range(uint64_t va, uint64_t size, int mode) {
	volatile uint8_t* p   = (volatile uint8_t*)va;
	const uint64_t    end = mode == T_FIRST ? PAGE : size;
	if (cfg.touch_read) {
		uint8_t sum = 0;
		for (uint64_t o = 0; o < end; o += PAGE) {
			sum += p[o];
		}
		(void)sum;
		return;
	}
	for (uint64_t o = 0; o < end; o += PAGE) {
		p[o] = p[o]; /* a write fault that keeps the data */
	}
}

static void gpu_unbind(uint64_t va, uint64_t size) {
	/* Kyty's UnbindView: with explicit sync the range goes back to PRT, otherwise it is cleared. */
	const int r = g_va_explicit ? gem_va_op(AMM_VA_OP_REPLACE, 0, va, 0, size, AMM_VM_PAGE_PRT) : gem_va_op(AMM_VA_OP_CLEAR, 0, va, 0, size, 0);
	if (r != 0) {
		gpu_fail("unbind", va, size, r);
	}
}
static bool cache_evict_oldest(int cause);

static uint32_t map_record(uint64_t va, uint64_t size, uint64_t off, uint64_t toff) {
	if (g_nmaps == g_maps_cap) {
		die("mapping table full");
	}
	const uint32_t id = g_nmaps++;
	map_t*         m  = &g_maps[id];
	m->va             = va;
	m->size           = size;
	m->off            = off;
	m->toff           = toff;
	m->probe_slot     = -1;
	return id;
}
/* The bookkeeping of a mapping that is in place: its pages are live and owned. */
static void map_commit(uint32_t id) {
	map_t*         m  = &g_maps[id];
	const uint64_t vp = (m->va - g_va_lo) >> PS, np = m->size >> PS, tp = m->toff >> PS;
	for (uint64_t i = 0; i < np; i++) {
		sid_consume(vp + i);
		va_state[vp + i]   = ST_LIVE;
		va_owner[vp + i]   = id + 1;
		pool_owner[tp + i] = id + 1;
	}
	m->live = 1;
	g_nlive++;
	g_live_bytes += m->size;
	if (g_live_bytes > g_peak_bytes) {
		g_peak_bytes = g_live_bytes;
	}
}

/* ------------------------------------------------------------------------------------------------------------
 * ammwin backend (strategy "ammwin"; the module and its uapi are in tools/bc250-ammwin). The guest window is one
 * VMA of /dev/ammwin, the pool is the device's page pool, and the trace's maps and unmaps are the ops of
 * AMMWIN_IOC_BATCH calls: one call per command buffer of the trace (B lines), without B lines one per --batch
 * ops. Queuing an op changes the model's tables only; the address space changes when the queue goes out.
 * No GPU side: an ammwin piece has no buffer object a GPU VM could bind (the amdgpu stage of this work).
 * ---------------------------------------------------------------------------------------------------------- */
static const char* const aw_flush_name[4] = {"zap", "ipi-op", "ipi-batch", "none"};
#define AW_MODE_CFG (-1) /* aw_dev_batch: the flush mode of the run (--ammwin-flush) */
static void aw_block_ready(uint64_t blk);

/* ------------------------------------------------------------------------------------------------------------
 * winmap device (--backing winmap): the ammwin strategy, its queue and its checks, with the kernel's
 * DRM_IOCTL_AMDGPU_BC250_WINMAP as the device (linux-cachyos-bc250 patch 0044). The pool is real GEM buffers made
 * as Kyty makes them (block_ready: 16 MiB, GTT, VM_ALWAYS_VALID), the guest window is one window of the render node,
 * and each queue flush is one BATCH. With the GPU side (default) every op also maps the range in the fd's GPU VM
 * (MAP readable, writable and executable as Kyty's BindView; UNMAP back to PRT where explicit sync is taken, else
 * cleared, as its UnbindView), so a run compares with --backing gem --gpu-va; --winmap-skip-gpu leaves the GPU
 * side out (SKIP_GPU) and compares with --backing gem. The tool's own ops past the guest window (first use of a
 * block, the checks' scratch views) are CPU only in both modes.
 * ---------------------------------------------------------------------------------------------------------- */
static struct amm_wm_query g_wm_query;
static uint32_t            g_wm_window;
static struct amm_wm_op*   g_wm_ops;   /* one BATCH's ops: an ammwin op cut at the buffers' boundaries */
static uint32_t*           g_wm_src;   /* the ammwin op each of them comes from */
static uint32_t            g_wm_cap;
static uint64_t            g_wm_eintr; /* BATCH calls repeated after EINTR (each op sets its whole range, so a repeat ends in the same state) */

/* The ammwin ops as winmap ops, sent as one BATCH (more than max_ops only for the tool's own calls: the queue is cut
 * at the buffers' boundaries when an op goes in, aw_push). 0 or -errno; b gets ops_done and fail_index in ammwin
 * ops, and the CPU pages mapped and unmapped as pages_installed and pages_cleared (a replaced page counts in both). */
static int wm_dev_batch(const struct amm_aw_op* ops, uint32_t n, struct amm_aw_batch* b) {
	memset(b, 0, sizeof(*b));
	b->ops        = (uintptr_t)ops;
	b->nr_ops     = n;
	b->fail_index = ~0u;
	uint32_t k    = 0;
	for (uint32_t i = 0; i < n; i++) {
		const struct amm_aw_op* op   = &ops[i];
		const int               gpu  = wm_gpu() && op->va < g_aw_scratch; /* the guest window only */
		const uint32_t          skip = gpu ? 0u : AMM_WM_SKIP_GPU;
		uint64_t done = 0;
		do {
			if (k == g_wm_cap) {
				g_wm_cap = g_wm_cap ? 2 * g_wm_cap : 256;
				g_wm_ops = realloc(g_wm_ops, g_wm_cap * sizeof(*g_wm_ops));
				g_wm_src = realloc(g_wm_src, g_wm_cap * sizeof(*g_wm_src));
				if (g_wm_ops == NULL || g_wm_src == NULL) {
					die("out of memory (winmap ops)");
				}
			}
			struct amm_wm_op* w = &g_wm_ops[k];
			memset(w, 0, sizeof(*w));
			g_wm_src[k++] = i;
			if (op->op == AMM_AW_OP_MAP && op->prot != 0) {
				const uint64_t at = op->pool_offset + done, blk = at / cfg.block, inner = at - blk * cfg.block;
				const uint64_t part = op->len - done < cfg.block - inner ? op->len - done : cfg.block - inner;
				w->va        = op->va + done;
				w->size      = part;
				w->offset    = inner;
				w->handle    = g_bo[blk].handle;
				w->op        = AMM_WM_OP_MAP;
				w->flags     = AMM_WM_CPU_READ | (op->prot == AMM_AW_PROT_RW ? AMM_WM_CPU_WRITE : 0u) | skip;
				w->gpu_flags = gpu ? AMM_VM_PAGE_READABLE | AMM_VM_PAGE_WRITEABLE | AMM_VM_PAGE_EXECUTABLE : 0u;
				done += part;
			} else {
				w->va        = op->va;
				w->size      = op->len;
				w->op        = AMM_WM_OP_UNMAP;
				w->flags     = skip;
				w->gpu_flags = gpu && g_va_explicit ? AMM_VM_PAGE_PRT : 0u;
				done         = op->len;
			}
		} while (done < op->len);
	}
	const uint32_t max = g_wm_query.max_ops ? g_wm_query.max_ops : 1;
	for (uint32_t s = 0; s < k;) {
		const uint32_t cnt = k - s < max ? k - s : max;
		int            any_gpu = 0;
		for (uint32_t j = s; j < s + cnt; j++) {
			any_gpu |= !(g_wm_ops[j].flags & AMM_WM_SKIP_GPU);
		}
		struct amm_wm a;
		int           r;
		for (;;) {
			memset(&a, 0, sizeof(a));
			a.op                = AMM_WM_BATCH;
			a.u.batch.ops       = (uintptr_t)&g_wm_ops[s];
			a.u.batch.num_ops   = cnt;
			a.u.batch.window    = g_wm_window;
			a.u.batch.flags     = any_gpu && g_va_explicit ? AMM_VM_EXPLICIT_SYNC : 0u;
			if (any_gpu && g_syncobj != 0) {
				a.u.batch.vm_timeline_syncobj_out = g_syncobj;
				a.u.batch.vm_timeline_point       = ++g_va_next;
			}
			r = ioctl(g_drm_fd, AMM_IOCTL_WINMAP, &a) == 0 ? 0 : -errno;
			if (r != -EINTR) {
				break;
			}
			g_wm_eintr++;
		}
		b->pages_installed += a.u.batch.cpu_pages_mapped;
		b->pages_cleared += a.u.batch.cpu_pages_unmapped;
		if (r != 0) {
			const uint32_t d = a.u.batch.ops_done < cnt ? a.u.batch.ops_done : cnt;
			b->ops_done      = s + d < k ? g_wm_src[s + d] : n;
			b->fail_index    = a.u.batch.fail_index < cnt ? g_wm_src[s + a.u.batch.fail_index] : ~0u;
			return r;
		}
		if (a.u.batch.vm_timeline_point != 0) {
			g_va_point = a.u.batch.vm_timeline_point;
		}
		s += cnt;
	}
	b->ops_done = n;
	return 0;
}

/* Probes the render node for the ioctl. NULL: usable; else why not (*fatal: a wrong answer, not an absent one). */
static const char* wm_probe(int fd, struct amm_wm_query* q, int* fatal) {
	static char why[160];
	struct amm_wm a;
	memset(&a, 0, sizeof(a));
	a.op    = AMM_WM_QUERY;
	*fatal  = 0;
	if (ioctl(fd, AMM_IOCTL_WINMAP, &a) != 0) {
		const int e = errno;
		*fatal      = !(e == EINVAL || e == ENOTTY);
		snprintf(why, sizeof(why), "DRM_IOCTL_AMDGPU_BC250_WINMAP QUERY: %s%s", strerror(e),
		         *fatal ? "" : " (a kernel without linux-cachyos-bc250 patch 0044)");
		return why;
	}
	*q = a.u.query;
	if (q->version != AMM_WM_VERSION) {
		*fatal = 1;
		snprintf(why, sizeof(why), "the kernel's window map is version %u, this tool speaks %u", q->version, AMM_WM_VERSION);
		return why;
	}
	if (!q->enabled) {
		snprintf(why, sizeof(why), "the window map is switched off (amdgpu.bc250_winmap=0)");
		return why;
	}
	if (q->max_ops == 0) {
		*fatal = 1;
		snprintf(why, sizeof(why), "the kernel reports max_ops 0");
		return why;
	}
	return NULL;
}

static void wm_open(uint64_t va_lo, uint64_t va_hi, uint64_t bk_size) {
	const uint64_t win = va_hi - va_lo + AW_SCRATCH + AW_BLKPAGE;
	g_aw_scratch       = va_hi;
	g_aw_blkpages      = va_hi + AW_SCRATCH;
	gem_open(); /* the render node, amdgpu checked, the buffer table (cfg.gpu_va is off for winmap: no GEM_VA here) */
	int               fatal;
	const char* const why = wm_probe(g_drm_fd, &g_wm_query, &fatal);
	if (why != NULL) {
		die("winmap on %s: %s", cfg.device, why);
	}
	if (win > g_wm_query.max_size) {
		die("winmap: the guest window plus %" PRIu64 " MiB for the tool is %" PRIu64 " MiB, a window takes at most %" PRIu64 " MiB",
		    (AW_SCRATCH + AW_BLKPAGE) / MIB, win / MIB, (uint64_t)g_wm_query.max_size / MIB);
	}
	if (bk_size > g_wm_query.max_pinned || bk_size / cfg.block > AW_BLKPAGE / PAGE) {
		die("winmap: the pool is %" PRIu64 " MiB and every block of it stays pinned; a window may pin %" PRIu64
		    " MiB (amdgpu.bc250_winmap_pin_mib) and this tool tracks at most %" PRIu64 " blocks",
		    bk_size / MIB, (uint64_t)g_wm_query.max_pinned / MIB, AW_BLKPAGE / PAGE);
	}
	if (wm_gpu()) {
		gem_va_init(); /* timeline syncobj, explicit sync, PRT net: as gem --gpu-va, before the window exists */
	}
	struct amm_wm a;
	memset(&a, 0, sizeof(a));
	a.op            = AMM_WM_CREATE;
	a.u.create.va   = va_lo;
	a.u.create.size = win;
	if (ioctl(g_drm_fd, AMM_IOCTL_WINMAP, &a) != 0) {
		die("winmap CREATE over [0x%" PRIx64 ", 0x%" PRIx64 ") failed: %s", va_lo, va_lo + win, strerror(errno));
	}
	g_wm_window = a.u.create.window;
	void* w = mmap((void*)va_lo, win, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, g_drm_fd, (off_t)a.u.create.mmap_offset);
	if (w != (void*)va_lo) {
		if (w != MAP_FAILED) {
			munmap(w, win);
		}
		die("cannot map the winmap window [0x%" PRIx64 ", 0x%" PRIx64 "): %s", va_lo, va_lo + win,
		    w == MAP_FAILED ? strerror(errno) : "the kernel placed it elsewhere");
	}
	/* the ammwin side of the tool sees the window as a device with buffer-sized blocks and the kernel's own flush */
	memset(&g_aw_info, 0, sizeof(g_aw_info));
	g_aw_info.version    = AMM_AW_VERSION;
	g_aw_info.max_ops    = g_wm_query.max_ops;
	g_aw_info.block_size = cfg.block;
	g_aw_info.max_pool   = g_wm_query.max_pinned;
	g_aw_info.max_window = g_wm_query.max_size;
	cfg.aw_flush         = AMM_AW_FLUSH_ZAP;
	g_aw_qcap            = g_wm_query.max_ops < 4096 ? g_wm_query.max_ops : 4096;
	g_aw_q               = xcalloc(g_aw_qcap, sizeof(struct amm_aw_op));
	g_aw_blk             = xcalloc(bk_size / cfg.block + 1, 1);
	fprintf(stderr, "ammbench: winmap: window %u over [0x%" PRIx64 ", 0x%" PRIx64 "), GPU side %s; kernel limits: %u ops per batch, %" PRIu64
	                " MiB pinned per window\n",
	        g_wm_window, va_lo, va_lo + win, wm_gpu() ? "on" : "off (SKIP_GPU)", g_wm_query.max_ops, (uint64_t)g_wm_query.max_pinned / MIB);
	if (cfg.prealloc) {
		for (uint64_t blk = 0; blk < bk_size / cfg.block; blk++) {
			aw_block_ready(blk);
		}
	}
}

/* One AMMWIN_IOC_BATCH in flush mode `mode` (AW_MODE_CFG: the run's). The tool's own calls outside the measured
 * ops (first use of a block, the checks) use ZAP: the kernel's own flush, correct on any CPU and in every mode.
 * With --ammwin-mock the call is emulated by mmap calls, which exists to test this tool where the module is not
 * loaded (MAP: a populated shared view of a memfd, UNMAP: a placeholder). 0 or -errno. */
static int aw_dev_batch(struct amm_aw_op* ops, uint32_t n, struct amm_aw_batch* b, int mode) {
	if (cfg.aw_winmap) {
		return wm_dev_batch(ops, n, b); /* one flush per call, the kernel's: no modes */
	}
	memset(b, 0, sizeof(*b));
	b->ops        = (uintptr_t)ops;
	b->nr_ops     = n;
	b->flags      = (uint32_t)(mode == AW_MODE_CFG ? cfg.aw_flush : mode);
	b->fail_index = ~0u;
	if (!cfg.aw_mock) {
		int r;
		do {
			r = ioctl(g_aw_fd, AMM_AW_IOC_BATCH, b);
		} while (r == -1 && errno == EINTR && b->ops_done == 0);
		return r == 0 ? 0 : -errno;
	}
	for (uint32_t i = 0; i < n; i++) {
		const struct amm_aw_op* op = &ops[i];
		void*                   p;
		if (op->op == AMM_AW_OP_MAP && op->prot != 0) {
			p = mmap((void*)op->va, op->len, op->prot == AMM_AW_PROT_RW ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED | MAP_FIXED | MAP_POPULATE,
			         g_memfd, (off_t)op->pool_offset);
			b->pages_installed += op->len >> PS;
		} else {
			p = mmap((void*)op->va, op->len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
			b->pages_cleared += op->len >> PS;
		}
		if (p == MAP_FAILED) {
			b->fail_index = i;
			return -errno;
		}
		b->ops_done++;
	}
	return 0;
}

static void aw_open(uint64_t va_lo, uint64_t va_hi, uint64_t bk_size) {
	if (cfg.aw_winmap) {
		wm_open(va_lo, va_hi, bk_size);
		return;
	}
	const uint64_t win = va_hi - va_lo + AW_SCRATCH + AW_BLKPAGE;
	g_aw_scratch       = va_hi;
	g_aw_blkpages      = va_hi + AW_SCRATCH;
	if (cfg.aw_mock) {
		g_aw_info = (struct amm_aw_info) {.version = AMM_AW_VERSION, .caps = AMM_AW_CAP_IPI_FLUSH | AMM_AW_CAP_NOFLUSH, .max_ops = 4096,
		                                  .flush_ceiling = 33, .block_size = 16 * MIB, .max_pool = 8192 * MIB, .max_window = 32768 * MIB};
	} else {
		g_aw_fd = open("/dev/ammwin", O_RDWR | O_CLOEXEC);
		if (g_aw_fd < 0) {
			die("cannot open /dev/ammwin: %s (load the module and open the node: sudo insmod ammwin.ko && sudo chmod 666 /dev/ammwin)",
			    strerror(errno));
		}
		if (ioctl(g_aw_fd, AMM_AW_IOC_INFO, &g_aw_info) != 0) {
			die("AMMWIN_IOC_INFO failed: %s", strerror(errno));
		}
		if (g_aw_info.version != AMM_AW_VERSION) {
			die("/dev/ammwin speaks uapi version %u, this tool version %u", g_aw_info.version, AMM_AW_VERSION);
		}
	}
	if (cfg.aw_flush < 0) { /* default: one IPI round per call where the module offers it, else the kernel's zap */
		cfg.aw_flush    = (g_aw_info.caps & AMM_AW_CAP_IPI_FLUSH) ? AMM_AW_FLUSH_IPI_BATCH : AMM_AW_FLUSH_ZAP;
		g_aw_flush_auto = 1;
		fprintf(stderr, "ammbench: ammwin: flush mode %s (default; %s)\n", aw_flush_name[cfg.aw_flush],
		        cfg.aw_flush == AMM_AW_FLUSH_ZAP ? "the module refuses its IPI modes on this CPU (PCID or Xen PV)" : "the module offers its IPI flush");
	}
	if ((cfg.aw_flush == AMM_AW_FLUSH_IPI_OP || cfg.aw_flush == AMM_AW_FLUSH_IPI_BATCH) && !(g_aw_info.caps & AMM_AW_CAP_IPI_FLUSH)) {
		die("--ammwin-flush %s: the module does not offer its IPI flush on this CPU (PCID or Xen PV); only zap is valid here",
		    aw_flush_name[cfg.aw_flush]);
	}
	if (cfg.aw_flush == AMM_AW_FLUSH_NONE && !(g_aw_info.caps & AMM_AW_CAP_NOFLUSH)) {
		die("--ammwin-flush none: the module was not loaded with unsafe_noflush=1");
	}
	if (g_aw_info.block_size == 0 || g_aw_info.max_ops == 0) {
		die("/dev/ammwin: unusable limits (block size %" PRIu64 ", max ops %u)", (uint64_t)g_aw_info.block_size, g_aw_info.max_ops);
	}
	if (bk_size > g_aw_info.max_pool || bk_size / g_aw_info.block_size > AW_BLKPAGE / PAGE) {
		die("ammwin: the pool is %" PRIu64 " MiB, the module takes at most %" PRIu64 " MiB", bk_size / MIB, (uint64_t)g_aw_info.max_pool / MIB);
	}
	if (win > g_aw_info.max_window) {
		die("ammwin: the guest window plus %" PRIu64 " MiB for the tool is %" PRIu64 " MiB, the module takes at most %" PRIu64 " MiB",
		    (AW_SCRATCH + AW_BLKPAGE) / MIB, win / MIB, (uint64_t)g_aw_info.max_window / MIB);
	}
	void* w;
	if (cfg.aw_mock) {
		g_memfd = (int)syscall(SYS_memfd_create, "ammbench-ammwin-mock", MFD_CLOEXEC);
		if (g_memfd < 0 || ftruncate(g_memfd, (off_t)bk_size) != 0) {
			die("memfd of %" PRIu64 " MiB failed: %s", bk_size / MIB, strerror(errno));
		}
		w = mmap((void*)va_lo, win, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
	} else {
		struct amm_aw_pool_create pc = {.size = bk_size, .flags = 0};
		if (ioctl(g_aw_fd, AMM_AW_IOC_POOL_CREATE, &pc) != 0) {
			die("AMMWIN_IOC_POOL_CREATE of %" PRIu64 " MiB failed: %s", bk_size / MIB, strerror(errno));
		}
		/* The window: one VMA of the device over the guest addresses themselves (and the tool's area after them). */
		w = mmap((void*)va_lo, win, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, g_aw_fd, 0);
	}
	if (w != (void*)va_lo) {
		if (w != MAP_FAILED) {
			munmap(w, win);
		}
		die("cannot map the ammwin window [0x%" PRIx64 ", 0x%" PRIx64 "): %s", va_lo, va_lo + win,
		    w == MAP_FAILED ? strerror(errno) : "the kernel placed it elsewhere");
	}
	g_aw_qcap = g_aw_info.max_ops < 4096 ? g_aw_info.max_ops : 4096;
	g_aw_q    = xcalloc(g_aw_qcap, sizeof(struct amm_aw_op));
	g_aw_blk  = xcalloc(bk_size / g_aw_info.block_size + 1, 1);
}

/* The module gives a pool block its pages (16 MiB, zeroed) at its first use. As with a GEM block (block_ready)
 * that happens here, outside the timed calls: one page of the block is mapped in the tool's area past the guest
 * window and stays mapped (a PTE written into an empty slot needs no TLB flush; an unmap would). */
static void aw_block_ready(uint64_t blk) {
	if (g_aw_blk[blk]) {
		return;
	}
	if (cfg.aw_winmap) {
		/* winmap: the block's buffer as Kyty creates it, its pages allocated through a DRM mmap (block_ready, which
		 * counts it), then one page of it mapped in the tool's area for good: a window pins a buffer while a CPU
		 * piece maps it and unpins it after its last one, and this keeps pin and unpin out of the timed calls. */
		block_ready((uint32_t)blk);
		struct amm_aw_op    op = {g_aw_blkpages + blk * PAGE, PAGE, blk * cfg.block, AMM_AW_OP_MAP, AMM_AW_PROT_RO};
		struct amm_aw_batch b;
		const uint64_t      t0 = now_ns();
		const int           r  = aw_dev_batch(&op, 1, &b, AMM_AW_FLUSH_ZAP);
		if (r != 0) {
			die("winmap: first map of block %" PRIu64 " (buffer %u) failed after %" PRIu64 " blocks: %s%s", blk, g_bo[blk].handle, g_bo_created,
			    strerror(-r), r == -ENOSPC ? " (the window's pin limit, amdgpu.bc250_winmap_pin_mib)" : "");
		}
		g_aw_blk[blk] = 1;
		g_bo_create_ns += now_ns() - t0;
		return;
	}
	struct amm_aw_op    op = {g_aw_blkpages + blk * PAGE, PAGE, blk * g_aw_info.block_size, AMM_AW_OP_MAP, AMM_AW_PROT_RO};
	struct amm_aw_batch b;
	const uint64_t      t0 = now_ns();
	const int           r  = aw_dev_batch(&op, 1, &b, AMM_AW_FLUSH_ZAP);
	if (r != 0) {
		die("ammwin: first use of pool block %" PRIu64 " failed after %" PRIu64 " blocks: %s%s", blk, g_bo_created, strerror(-r),
		    r == -ENOMEM ? " (the module refuses a block that would take MemAvailable below its min_avail_mib or its total above max_total_mib)" : "");
	}
	g_aw_blk[blk] = 1;
	g_bo_created++;
	g_bo_create_ns += now_ns() - t0;
}

/* Sends the queued ops as one AMMWIN_IOC_BATCH. Its time is the "flush" of this strategy; each op in it gets an
 * equal share as its map or unmap time (with one op per call that is the op's own time). Then the mappings the
 * call made are touched (--touch), those that a later op of the same call did not take away again. */
static uint32_t g_aw_pend_lo = UINT32_MAX; /* lowest mapping id with aw_pending set */
static void     aw_flush(void) {
	const uint32_t n = g_aw_qn;
	if (n == 0) {
		return;
	}
	struct amm_aw_batch b;
	const uint64_t      acc0 = g_acc, t0 = now_ns();
	const int           r    = aw_dev_batch(g_aw_q, n, &b, AW_MODE_CFG);
	if (r == 0 && wm_gpu() && cfg.gpu_va_wait && gem_va_wait(g_va_point, 50) != 0) {
		g_va_timeouts++; /* winmap --gpu-va-wait: the call's page-table update is part of its time, as for gem */
	}
	const uint64_t dt = now_ns() - t0;
	g_acc             = acc0 + dt; /* gem_va_wait counted itself into g_acc as well */
	g_sc[SC_AMMWIN]++;
	if (r != 0 || b.ops_done != n) {
		const uint32_t          fi = b.fail_index < n ? b.fail_index : 0;
		const struct amm_aw_op* op = &g_aw_q[fi];
		die("%s of %u ops (flush %s) failed: %s; ops_done %u, fail_index %d; op %u: %s va 0x%" PRIx64 " len 0x%" PRIx64
		    " pool 0x%" PRIx64,
		    cfg.aw_winmap ? "winmap BATCH" : "AMMWIN_IOC_BATCH", n, aw_flush_name[cfg.aw_flush], r != 0 ? strerror(-r) : "short count", b.ops_done, (int)b.fail_index, fi,
		    op->op == AMM_AW_OP_MAP ? "MAP" : "UNMAP", (uint64_t)op->va, (uint64_t)op->len, (uint64_t)op->pool_offset);
	}
	g_aw_last   = b;
	g_aw_last_n = n;
	g_aw_ops += n;
	g_aw_flushes += b.flushes;
	g_aw_flush_cpus += b.flush_cpus;
	g_aw_installed += b.pages_installed;
	g_aw_cleared += b.pages_cleared;
	g_aw_replaced += b.pages_replaced;
	for (uint32_t i = 0; i < n; i++) {
		if (g_aw_q[i].op == AMM_AW_OP_MAP) {
			lat_add(&L_map, dt / n);
			lat_add(&L_view, dt / n);
		} else {
			lat_add(&L_unmap, dt / n);
		}
	}
	g_flushes++;
	g_flush_calls++;
	g_flush_ranges += n;
	lat_add(&L_flush, dt);
	g_aw_qn = 0;
	/* ids from g_aw_pend_lo on: the queue's MAPs and the parts split off them (split_mapping copies the flag) */
	const uint32_t lo = g_aw_pend_lo;
	g_aw_pend_lo      = UINT32_MAX;
	for (uint32_t id = lo; id < g_nmaps; id++) {
		if (g_maps[id].aw_pending) {
			g_maps[id].aw_pending = 0;
			if (g_maps[id].live) {
				touch_after_map(id);
			}
		}
	}
}
static void aw_push(uint64_t va, uint64_t len, uint64_t off, int map) {
	/* winmap: an op maps one buffer, so a MAP is cut where the pool's blocks end (one queued op, one kernel op) */
	const uint64_t part = map && cfg.aw_winmap && len > cfg.block - off % cfg.block ? cfg.block - off % cfg.block : len;
	if (g_aw_qn == g_aw_qcap) {
		g_aw_forced++; /* more ops than one call takes: the batch is cut here */
		aw_flush();
	}
	g_aw_q[g_aw_qn++] = (struct amm_aw_op) {va, part, off, map ? AMM_AW_OP_MAP : AMM_AW_OP_UNMAP, map ? AMM_AW_PROT_RW : 0};
	if (part < len) {
		aw_push(va + part, len - part, off + part, map);
	}
}
/* Without command-buffer ends in the trace the queue goes out every --batch ops. */
static void aw_maybe_flush(void) {
	if (!g_has_batch && g_aw_qn >= (uint32_t)cfg.aw_batch) {
		aw_flush();
	}
}
/* A map of pool bytes [off, off+size) at va: one MAP op, whatever it crosses or covers (the module replaces PTEs
 * that are there and does not care about block boundaries). The caller has taken the covered mappings out of the
 * model (unmap_range with g_aw_implicit, or op_unmap). */
static uint32_t aw_map(uint64_t va, uint64_t size, uint64_t off) {
	for (uint64_t b = off / g_aw_info.block_size; b <= (off + size - 1) / g_aw_info.block_size; b++) {
		aw_block_ready(b);
	}
	const uint32_t id = map_record(va, size, off, off);
	map_commit(id);
	g_pieces++;
	aw_push(va, size, off, 1); /* may send the full queue first: this mapping is not pending until after it */
	g_maps[id].aw_pending = 1;
	if (id < g_aw_pend_lo) {
		g_aw_pend_lo = id;
	}
	aw_maybe_flush();
	return id;
}

/* Maps backing bytes [off, off+size) at guest address va with the syscalls of the strategy. */
static uint32_t map_at(uint64_t va, uint64_t size, uint64_t off, uint64_t toff) {
	const uint32_t id = map_record(va, size, off, toff);
	map_t*         m  = &g_maps[id];
	const uint64_t vp = (va - g_va_lo) >> PS, np = size >> PS, pp = off >> PS;
	for (uint64_t b = off / cfg.block; b <= (off + size - 1) / cfg.block; b++) {
		block_ready((uint32_t)b);
	}

	const uint64_t a0 = g_acc;
	if (cfg.strat == S_BATCH_ZAP && cfg.zap_on_map_flush && !g_zap_dead) {
		/* variant: zap the queued part of the range first, so the view mmap finds no PTEs */
		uint64_t s = UINT64_MAX;
		for (uint64_t i = 0; i <= np; i++) {
			const bool in = i < np && va_state[vp + i] == ST_STALE;
			if (in && s == UINT64_MAX) {
				s = i;
			} else if (!in && s != UINT64_MAX) {
				if (sc_madvise((void*)(va + (s << PS)), (i - s) << PS, MADV_DONTNEED) != 0) {
					g_zap_errno = errno;
					if (++g_zap_refused >= 8) {
						g_zap_dead = 1; /* refused on this backing (GEM views): stop asking */
					}
				}
				s = UINT64_MAX;
			}
		}
	}
	bool revive = false, moved = false;
	if (cfg.strat == S_NOPH && va_sid[vp] != 0 && va_state[vp] == ST_PROTNONE) {
		/* the same backing at the same address again: the kept view only needs its protection back */
		const stale_t* e = &g_stale[va_sid[vp] - 1];
		if (e->va == va && e->size == size && e->off == off && e->remaining == np) {
			if (sc_mprotect((void*)va, size, PROT_READ | PROT_WRITE) != 0) {
				die("mprotect(RW) of the kept view at 0x%" PRIx64 " failed: %s", va, strerror(errno));
			}
			revive = true;
			g_revives++;
		}
	}
	if (cfg.strat == S_VIEW_MOVE) {
		moved = true;
		for (uint64_t i = 0; i < np; i++) {
			if (!pool_home[pp + i]) {
				moved = false; /* some of these pages are mapped elsewhere already (an alias): a fresh view */
				g_move_fallback++;
				break;
			}
		}
	}
	if (!revive) {
		for (uint64_t done = 0; done < size;) {
			const uint64_t at = off + done, blk = at / cfg.block, inner = at - blk * cfg.block;
			const uint64_t part = size - done < cfg.block - inner ? size - done : cfg.block - inner;
			if (moved) {
				move_view((uint64_t)g_park + at, va + done, at, part);
				if (cfg.park_guard &&
				    mmap(g_park + at, part, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
					die("parking guard mmap failed: %s", strerror(errno));
				}
			} else {
				map_fresh(va + done, part, (uint32_t)blk, inner);
			}
			g_pieces++;
			done += part;
		}
	}
	const uint64_t a1 = g_acc;
	if (cfg.gpu_va) {
		/* Kyty's BindView: one REPLACE per backing piece, readable, writable and executable. */
		for (uint64_t done = 0; done < size;) {
			const uint64_t at = off + done, blk = at / cfg.block, inner = at - blk * cfg.block;
			const uint64_t part = size - done < cfg.block - inner ? size - done : cfg.block - inner;
			const int      r    = gem_va_op(AMM_VA_OP_REPLACE, g_bo[blk].handle, va + done, inner, part,
			                                AMM_VM_PAGE_READABLE | AMM_VM_PAGE_WRITEABLE | AMM_VM_PAGE_EXECUTABLE);
			if (r != 0) {
				gpu_fail("REPLACE (bind)", va + done, part, r);
			}
			done += part;
		}
		if (cfg.gpu_va_wait && gem_va_wait(g_va_point, 50) != 0) {
			g_va_timeouts++;
		}
	}
	g_bind_ns += g_acc - a1;
	(void)a0;
	if (moved) {
		memset(pool_home + pp, 0, np);
	}
	m->moved = moved;
	map_commit(id);
	return id;
}

static void op_unmap(uint32_t id) {
	map_t* m = &g_maps[id];
	if (!m->live) {
		return;
	}
	if (m->touch_queued && !atomic_load_explicit(&m->touch_done, memory_order_acquire)) {
		const uint64_t t0 = now_ns(); /* the guest does not unmap a page it is still writing */
		while (!atomic_load_explicit(&m->touch_done, memory_order_acquire)) {
			cpu_relax();
		}
		g_touch_wait_ns += now_ns() - t0;
	}
	if (m->probe_slot >= 0) {
		uintptr_t expect = m->va;
		atomic_compare_exchange_strong(&g_probe[m->probe_slot], &expect, 0);
	}
	const uint64_t vp = (m->va - g_va_lo) >> PS, np = m->size >> PS, pp = m->off >> PS, tp = m->toff >> PS;
	for (uint64_t i = 0; i < np; i++) {
		va_owner[vp + i] = 0;
		if (pool_owner[tp + i] == id + 1) {
			pool_owner[tp + i] = 0;
		}
	}
	m->live = 0;
	g_nlive--;
	g_live_bytes -= m->size;

	const uint64_t a0  = g_acc;
	uint32_t       sid = 0;
	switch (cfg.strat) {
		case S_VIEW_MOVE:
			if (m->moved) {
				for (uint64_t done = 0; done < m->size;) {
					const uint64_t at = m->off + done, blk = at / cfg.block, inner = at - blk * cfg.block;
					const uint64_t part = m->size - done < cfg.block - inner ? m->size - done : cfg.block - inner;
					move_view(m->va + done, (uint64_t)g_park + at, at, part);
					done += part;
				}
				memset(pool_home + pp, 1, np);
			}
			/* the guest range is a hole now (or still a fresh view): it gets the placeholder */
			__attribute__((fallthrough));
		case S_BASELINE:
		case S_POPULATE:
			placeholder(m->va, m->size);
			memset(va_state + vp, ST_PH, np);
			break;
		case S_NOPH:
			if (sc_mprotect((void*)m->va, m->size, PROT_NONE) != 0) {
				die("mprotect(PROT_NONE) at 0x%" PRIx64 " failed: %s", m->va, strerror(errno));
			}
			stale_add(m, ST_PROTNONE, 0);
			break;
		case S_LAZY: stale_add(m, ST_STALE, 0); break;
		case S_BATCH_ZAP:
		case S_BATCH_MUNMAP:
			sid = stale_add(m, ST_STALE, 1);
			q_push(sid);
			break;
		case S_REVIVE:
			/* soft free: the CPU view, the GPU binding and the pool pages all stay with the range */
			stale_add(m, ST_CACHED, 0);
			g_cache_bytes += m->size;
			break;
		case S_AMMWIN:
			memset(va_state + vp, ST_PH, np);
			if (g_aw_book_only) { /* part of a range that goes as one UNMAP, or that a MAP replaces: see unmap_range */
				g_aw_hull_lo = m->va < g_aw_hull_lo ? m->va : g_aw_hull_lo;
				g_aw_hull_hi = m->va + m->size > g_aw_hull_hi ? m->va + m->size : g_aw_hull_hi;
			} else {
				aw_push(m->va, m->size, 0, 0);
				aw_maybe_flush();
			}
			break;
		default: break;
	}
	const uint64_t a1 = g_acc;
	if (cfg.gpu_va && cfg.strat != S_REVIVE) {
		gpu_unbind(m->va, m->size);
	}
	const uint64_t a2 = g_acc;
	if (cfg.strat == S_LAZY || cfg.strat == S_BATCH_ZAP || cfg.strat == S_NOPH) {
		stale_enforce_bound();
	}
	while (cfg.strat == S_REVIVE && g_cache_bytes > cfg.revive_max && cache_evict_oldest(EV_BOUND)) {
	}
	if (g_cache_bytes > g_cache_peak) {
		g_cache_peak = g_cache_bytes; /* after the bound: what the cache holds between operations */
	}
	g_unmaps_done++;
	if (cfg.strat != S_AMMWIN) { /* ammwin: the op's share of its call, in aw_flush */
		lat_add(&L_unmap, g_acc - a0);
	}
	if (cfg.gpu_va) {
		lat_add(&L_unbind, a2 - a1);
	}
	if ((cfg.strat == S_BATCH_ZAP || cfg.strat == S_BATCH_MUNMAP) && g_qn >= (size_t)cfg.flush_every) {
		flush_queue();
	}
}

/* ------------------------------------------------------------------------------------------------------------
 * revive: the emulator chooses which pool pages back a guest range, so an unmapped range can keep its pages, its
 * CPU view and its GPU binding in a bounded cache and come back without a syscall.
 * ---------------------------------------------------------------------------------------------------------- */
static void pool_release(uint64_t off, uint64_t len) {
	size_t lo = 0, hi = g_nfree;
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;
		if (g_free[mid].off < off) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	const size_t i  = lo;
	const bool   mp = i > 0 && g_free[i - 1].off + g_free[i - 1].len == off;
	const bool   mn = i < g_nfree && off + len == g_free[i].off;
	if (mp && mn) {
		g_free[i - 1].len += len + g_free[i].len;
		memmove(&g_free[i], &g_free[i + 1], (g_nfree - i - 1) * sizeof(ext_t));
		g_nfree--;
	} else if (mp) {
		g_free[i - 1].len += len;
	} else if (mn) {
		g_free[i].off = off;
		g_free[i].len += len;
	} else {
		if (g_nfree == g_free_cap) {
			g_free_cap = g_free_cap ? g_free_cap * 2 : 1024;
			g_free     = realloc(g_free, g_free_cap * sizeof(ext_t));
			if (g_free == NULL) {
				die("out of memory (free list)");
			}
		}
		memmove(&g_free[i + 1], &g_free[i], (g_nfree - i) * sizeof(ext_t));
		g_free[i] = (ext_t) {off, len};
		g_nfree++;
	}
	g_free_bytes += len;
}
/* Lowest fit: the start of the lowest free extent that holds `size` bytes (fit), or as much of the lowest free
 * extent as is wanted (!fit). UINT64_MAX when there is none. */
static uint64_t pool_take(uint64_t size, bool fit, uint64_t* got) {
	for (size_t i = 0; i < g_nfree; i++) {
		if (!fit || g_free[i].len >= size) {
			const uint64_t take = size < g_free[i].len ? size : g_free[i].len, off = g_free[i].off;
			g_free[i].off += take;
			g_free[i].len -= take;
			if (g_free[i].len == 0) {
				memmove(&g_free[i], &g_free[i + 1], (g_nfree - i - 1) * sizeof(ext_t));
				g_nfree--;
			}
			g_free_bytes -= take;
			*got = take;
			return off;
		}
	}
	return UINT64_MAX;
}
/* The real unmap of a cached range: placeholder, GPU unbind, pages back to the free list. The part inside
 * [lo, hi) is about to be mapped over and needs neither the placeholder nor the unbind. */
static void cache_evict(uint32_t sid, uint64_t lo, uint64_t hi, int cause) {
	stale_t* e = &g_stale[sid];
	if (e->remaining == 0) {
		return;
	}
	const uint64_t end       = e->va + e->size;
	uint64_t       seg[2][2] = {{e->va, end}, {end, end}};
	if (lo < hi) {
		seg[0][1] = lo < end ? (lo > e->va ? lo : e->va) : end;
		seg[1][0] = hi > e->va ? (hi < end ? hi : end) : e->va;
	}
	for (int k = 0; k < 2; k++) {
		if (seg[k][0] < seg[k][1]) {
			placeholder(seg[k][0], seg[k][1] - seg[k][0]);
			if (cfg.gpu_va) {
				gpu_unbind(seg[k][0], seg[k][1] - seg[k][0]);
			}
		}
	}
	const uint64_t vp = (e->va - g_va_lo) >> PS, np = e->size >> PS;
	memset(va_state + vp, ST_PH, np);
	memset(va_sid + vp, 0, np * sizeof(uint32_t));
	e->remaining = 0;
	g_stale_active--;
	g_cache_bytes -= e->size;
	pool_release(e->off, e->size);
	g_ev[cause]++;
	g_ev_bytes += e->size;
}
static bool cache_evict_oldest(int cause) {
	while (g_stale_head < g_nstale && g_stale[g_stale_head].remaining == 0) {
		g_stale_head++;
	}
	if (g_stale_head >= g_nstale) {
		return false;
	}
	cache_evict(g_stale_head, 0, 0, cause);
	return true;
}

/* A map request under revive. Returns the number of mappings it consists of (ids[], at most max kept). */
static int revive_map(uint64_t va, uint64_t size, uint64_t toff, uint32_t* ids, int max) {
	const uint64_t vp = (va - g_va_lo) >> PS, np = size >> PS;
	int            n   = 0;
	bool           hit = true; /* the request is exactly covered by cached ranges */
	for (uint64_t i = 0; i < np;) {
		if (va_state[vp + i] != ST_CACHED) {
			hit = false;
			break;
		}
		const stale_t* e = &g_stale[va_sid[vp + i] - 1];
		if (e->va < va || e->va + e->size > va + size) {
			hit = false;
			break;
		}
		i = (e->va + e->size - va) >> PS;
	}
	if (hit) {
		for (uint64_t i = 0; i < np;) {
			const stale_t  e  = g_stale[va_sid[vp + i] - 1];
			const uint32_t id = map_record(e.va, e.size, e.off, toff + (e.va - va));
			map_commit(id); /* takes the pages out of the cache entry; no syscall */
			g_cache_bytes -= e.size;
			if (n < max) {
				ids[n] = id;
			}
			n++;
			i = (e.va + e.size - va) >> PS;
		}
		g_revive_hits++;
		g_revive_hit_bytes += size;
		return n < max ? n : max;
	}
	for (uint64_t i = 0; i < np; i++) { /* a partly overlapping cached range goes first */
		if (va_owner[vp + i] != 0) {
			die("revive: map of 0x%" PRIx64 "+0x%" PRIx64 " over a live mapping (the caller unmaps first)", va, size);
		}
		if (va_state[vp + i] == ST_CACHED) {
			cache_evict(va_sid[vp + i] - 1, va, va + size, EV_OVERLAP);
		}
	}
	const uint32_t first = g_nmaps;
	for (uint64_t done = 0; done < size;) {
		uint64_t got = 0, off = pool_take(size - done, true, &got);
		if (off == UINT64_MAX) {
			if (cache_evict_oldest(EV_POOL)) {
				continue; /* the free list could not satisfy the map: the oldest cached range goes */
			}
			off = pool_take(size - done, false, &got); /* nothing cached is left: take what is free, in pieces */
			if (off == UINT64_MAX) {
				while (g_oldest < g_nmaps && !g_maps[g_oldest].live) {
					g_oldest++;
				}
				if (g_oldest >= first) {
					die("revive: the pool (%" PRIu64 " MiB) is exhausted by live mappings", (g_pool_hi - g_pool_lo) / MIB);
				}
				op_unmap(g_oldest); /* more live than the pool holds: the trace's own unmaps are missing */
				g_revive_forced++;
				continue;
			}
			g_revive_frag++;
		}
		const uint32_t id = map_at(va + done, got, off, toff + done);
		if (n < max) {
			ids[n] = id;
		}
		n++;
		done += got;
	}
	return n < max ? n : max;
}

/* One map request of the trace: timed as one operation. */
static int do_map(uint64_t va, uint64_t size, uint64_t toff, uint32_t* ids, int max) {
	if (cfg.strat == S_AMMWIN) { /* its time is taken when the queue goes out (aw_flush) */
		ids[0] = aw_map(va, size, toff);
		g_maps_done++;
		g_map_bytes += size;
		return 1;
	}
	const uint64_t a0 = g_acc;
	g_bind_ns         = 0;
	int n             = 1;
	if (cfg.strat == S_REVIVE) {
		n = revive_map(va, size, toff, ids, max);
	} else {
		ids[0] = map_at(va, size, toff, toff);
	}
	g_maps_done++;
	g_map_bytes += size;
	lat_add(&L_map, g_acc - a0);
	lat_add(&L_view, g_acc - a0 - g_bind_ns);
	if (cfg.gpu_va) {
		lat_add(&L_bind, g_bind_ns);
	}
	return n;
}
static uint32_t op_map(uint64_t va, uint64_t size, uint64_t off) {
	uint32_t ids[8];
	do_map(va, size, off, ids, 8);
	return ids[0];
}

/* Cuts live mapping `id` at guest address `cut` (bookkeeping only); returns the id of the part from `cut` on. */
static uint32_t split_mapping(uint32_t id, uint64_t cut) {
	map_t* m = &g_maps[id];
	if (m->touch_queued && !atomic_load_explicit(&m->touch_done, memory_order_acquire)) {
		const uint64_t t0 = now_ns();
		while (!atomic_load_explicit(&m->touch_done, memory_order_acquire)) {
			cpu_relax();
		}
		g_touch_wait_ns += now_ns() - t0;
	}
	const uint64_t head = cut - m->va;
	const uint32_t id2  = map_record(cut, m->size - head, m->off + head, m->toff + head);
	map_t*         t    = &g_maps[id2];
	t->moved            = m->moved;
	t->aw_pending       = m->aw_pending;
	t->live             = 1;
	m->size             = head;
	const uint64_t vp = (t->va - g_va_lo) >> PS, np = t->size >> PS, tp = t->toff >> PS;
	for (uint64_t i = 0; i < np; i++) {
		va_owner[vp + i] = id2 + 1;
		if (pool_owner[tp + i] == id + 1) {
			pool_owner[tp + i] = id2 + 1;
		}
	}
	g_nlive++;
	g_splits++;
	return id2;
}
/* An unmap of a guest range as the trace gives it: every live mapping in it goes, a mapping that sticks out is
 * cut first and keeps the rest. Returns the number of mappings (or parts) unmapped. */
static uint64_t unmap_range(uint64_t va, uint64_t size) {
	const uint64_t win_hi = g_va_lo + (g_va_pages << PS);
	const uint64_t lo = va < g_va_lo ? g_va_lo : va, hi = va + size > win_hi ? win_hi : va + size;
	uint64_t       count = 0;
	const bool     aw = cfg.strat == S_AMMWIN;
	if (aw) {
		/* The model's mappings go one by one (tables only). The module gets one UNMAP for the part of the range
		 * that held any of them, and none when a MAP follows that replaces the range (g_aw_implicit). */
		g_aw_book_only = 1;
		g_aw_hull_lo   = UINT64_MAX;
		g_aw_hull_hi   = 0;
	}
	for (uint64_t a = lo; a < hi;) {
		const uint32_t o = va_owner[(a - g_va_lo) >> PS];
		if (o == 0) {
			a += PAGE;
			continue;
		}
		uint32_t id = o - 1;
		if (g_maps[id].va < lo) {
			id = split_mapping(id, lo);
		}
		if (g_maps[id].va + g_maps[id].size > hi) {
			split_mapping(id, hi);
		}
		a = g_maps[id].va + g_maps[id].size;
		op_unmap(id);
		count++;
	}
	if (aw) {
		g_aw_book_only = 0;
		if (count != 0 && !g_aw_implicit) {
			aw_push(g_aw_hull_lo, g_aw_hull_hi - g_aw_hull_lo, 0, 0);
			aw_maybe_flush();
		}
	}
	return count;
}

/* After the replay: every strategy ends in the same guest-visible state, each unmapped range inaccessible. */
static void finalize(void) {
	flush_queue();
	if (cfg.strat == S_LAZY || cfg.strat == S_BATCH_ZAP) {
		for (uint32_t s = g_stale_head; s < g_nstale; s++) {
			if (g_stale[s].remaining != 0) {
				stale_to_placeholder(s);
			}
		}
	}
	while (cfg.strat == S_REVIVE && cache_evict_oldest(EV_FINAL)) {
	}
}

/* ammwin: the window is one VMA, so /proc/self/maps says nothing about the pieces, and /proc/self/pagemap does
 * not look inside a VM_PFNMAP VMA (the page walk reports it as a hole). Checked instead, after the replay:
 *   - the window is one VMA (not with --ammwin-mock);
 *   - every guest page the model has no live mapping at faults when read (with --ammwin-flush none a readable one
 *     is counted as aw_verify_stale, not as an error: this thread may still hold a TLB entry for it);
 *   - every page of every live mapping is the pool page the model says: a tag written through the guest address
 *     is read back through a read-only view of that pool range in the scratch area (ZAP mode calls).
 * The tags overwrite the pool, which no longer matters after the replay. Returns the number of mismatches. */
static uint64_t aw_verify(void) {
	const uint64_t      lo = g_va_lo, t0 = now_ns();
	uint64_t            errors = 0;
	struct amm_aw_batch b;
	if (!cfg.aw_mock) {
		const uint64_t v = vmas_in(lo, g_aw_blkpages + AW_BLKPAGE);
		if (v != 1) {
			fprintf(stderr, "verify: the ammwin window is %" PRIu64 " VMAs, not one\n", v);
			errors++;
		}
	}
	for (uint64_t i = 0; i < g_va_pages; i++) {
		if (va_owner[i] != 0) {
			continue;
		}
		g_aw_probes++;
		if (probe_read(lo + (i << PS), NULL) == 0) {
			if (cfg.aw_flush == AMM_AW_FLUSH_NONE) {
				g_aw_stale++;
			} else if (errors++ < 5) {
				fprintf(stderr, "verify: 0x%" PRIx64 " is readable but nothing is mapped there in the model\n", lo + (i << PS));
			}
		}
	}
	for (uint32_t id = 0; id < g_nmaps; id++) {
		const map_t* m = &g_maps[id];
		if (!m->live) {
			continue;
		}
		if (probe_read(m->va, NULL) != 0 || probe_read(m->va + m->size - PAGE, NULL) != 0) {
			if (errors++ < 5) {
				fprintf(stderr, "verify: live mapping %u at 0x%" PRIx64 " +0x%" PRIx64 " is not readable\n", id, m->va, m->size);
			}
			continue;
		}
		for (uint64_t done = 0; done < m->size;) {
			const uint64_t part = m->size - done < AW_SCRATCH ? m->size - done : AW_SCRATCH;
			for (uint64_t o = 0; o < part; o += PAGE) {
				*(volatile uint64_t*)(m->va + done + o) = AW_TAG + ((m->toff + done + o) >> PS);
			}
			struct amm_aw_op op = {g_aw_scratch, part, m->toff + done, AMM_AW_OP_MAP, AMM_AW_PROT_RO};
			const int        r  = aw_dev_batch(&op, 1, &b, AMM_AW_FLUSH_ZAP);
			if (r != 0) {
				fprintf(stderr, "verify: the scratch view of pool 0x%" PRIx64 " +0x%" PRIx64 " failed: %s\n", m->toff + done, part, strerror(-r));
				errors++;
				break;
			}
			for (uint64_t o = 0; o < part; o += PAGE) {
				if (*(volatile uint64_t*)(g_aw_scratch + o) != AW_TAG + ((m->toff + done + o) >> PS)) {
					if (errors++ < 5) {
						fprintf(stderr, "verify: 0x%" PRIx64 " (mapping %u) is not pool page 0x%" PRIx64 "\n", m->va + done + o, id,
						        m->toff + done + o);
					}
					break;
				}
			}
			done += part;
		}
	}
	struct amm_aw_op un = {g_aw_scratch, AW_SCRATCH, 0, AMM_AW_OP_UNMAP, 0};
	if (aw_dev_batch(&un, 1, &b, AMM_AW_FLUSH_ZAP) != 0) {
		errors++;
	}
	g_aw_verify_ns = now_ns() - t0;
	return errors;
}

/* Compares /proc/self/maps with the model: an accessible VMA in the window must be the view of the live mapping
 * there, at the right file offset; everything else must be PROT_NONE; no holes. Returns the number of mismatches. */
static uint64_t verify_final(void) {
	if (cfg.strat == S_AMMWIN) {
		return aw_verify();
	}
	FILE* f = fopen("/proc/self/maps", "r");
	if (f == NULL) {
		return 1;
	}
	const uint64_t lo = g_va_lo, hi = g_va_lo + (g_va_pages << PS);
	uint64_t       errors = 0, covered = 0;
	char*          line = NULL;
	size_t         cap  = 0;
	while (getline(&line, &cap, f) > 0) {
		uint64_t s, e, fo;
		char     perms[8];
		if (sscanf(line, "%" SCNx64 "-%" SCNx64 " %7s %" SCNx64, &s, &e, perms, &fo) != 4 || e <= lo || s >= hi) {
			continue;
		}
		const uint64_t cs = s < lo ? lo : s, ce = e > hi ? hi : e;
		covered += ce - cs;
		const bool none = perms[0] == '-' && perms[1] == '-' && perms[2] == '-';
		for (uint64_t a = cs; a < ce; a += PAGE) {
			const uint32_t o = va_owner[(a - lo) >> PS];
			if (none) {
				if (o != 0 && errors++ < 5) {
					fprintf(stderr, "verify: live mapping %u at 0x%" PRIx64 " is PROT_NONE\n", o - 1, a);
				}
				continue;
			}
			if (o == 0) {
				if (errors++ < 5) {
					fprintf(stderr, "verify: 0x%" PRIx64 " is accessible (%s) but nothing is mapped there\n", a, perms);
				}
				continue;
			}
			const map_t*   m     = &g_maps[o - 1];
			const uint64_t at    = m->off + (a - m->va), blk = at / cfg.block;
			const uint64_t want  = bk_off((uint32_t)blk) + (at - blk * cfg.block);
			if (fo + (a - s) != want && errors++ < 5) {
				fprintf(stderr, "verify: 0x%" PRIx64 " maps file offset 0x%" PRIx64 ", the model expects 0x%" PRIx64 "\n", a, fo + (a - s),
				        want);
			}
		}
	}
	free(line);
	fclose(f);
	if (covered != hi - lo) {
		fprintf(stderr, "verify: the window has holes: %" PRIu64 " of %" PRIu64 " bytes are mapped\n", covered, hi - lo);
		errors++;
	}
	return errors;
}

/* ------------------------------------------------------------------------------------------------------------
 * Spinner threads
 * ---------------------------------------------------------------------------------------------------------- */
#define WS_PAGES 64
static void* spinner(void* arg) {
	spin_t* s = arg;
	if (s->cpu >= 0) {
		cpu_set_t set;
		CPU_ZERO(&set);
		CPU_SET(s->cpu, &set);
		pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
	}
	uint8_t* ws = aligned_alloc(PAGE, WS_PAGES * PAGE);
	if (ws == NULL) {
		return NULL;
	}
	memset(ws, 1, WS_PAGES * PAGE);
	static __thread volatile int      in_job;
	static __thread volatile uint32_t job_id;
	volatile uint64_t                 sum = 0;
	t_guard                               = 1;
	if (sigsetjmp(t_jmp, 0) != 0) {
		/* a read of a guest page the mapper unmapped meanwhile (strict strategies): counted, the loop goes on */
		atomic_fetch_add_explicit(&s->segv, 1, memory_order_relaxed);
		if (in_job) {
			atomic_store_explicit(&g_maps[job_id].touch_done, 1, memory_order_release);
			atomic_fetch_add(&g_job_done, 1);
			in_job = 0;
		}
	}
	uint64_t it = atomic_load_explicit(&s->iters, memory_order_relaxed);
	while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
		if (g_touch_async && (it & 15) == 0) {
			uint64_t t = atomic_load_explicit(&g_job_claim, memory_order_relaxed);
			if (t < atomic_load_explicit(&g_job_head, memory_order_acquire)) {
				const job_t j = g_jobs[t % JOBCAP];
				if (atomic_compare_exchange_strong(&g_job_claim, &t, t + 1)) {
					job_id            = j.id;
					in_job            = 1;
					const uint64_t t0 = now_ns();
					touch_range(j.va, j.size, cfg.touch);
					atomic_fetch_add_explicit(&s->touch_ns, now_ns() - t0, memory_order_relaxed);
					atomic_fetch_add_explicit(&s->touch_n, 1, memory_order_relaxed);
					in_job = 0;
					atomic_store_explicit(&g_maps[j.id].touch_done, 1, memory_order_release);
					atomic_fetch_add(&g_job_done, 1);
				}
			}
		}
		for (unsigned k = 0; k < WS_PAGES; k++) {
			sum += ws[k * PAGE + ((it * 64) & (PAGE - 1))];
		}
		const uintptr_t p = atomic_load_explicit(&g_probe[(it + (uint64_t)s->idx * 37) & (NPROBE - 1)], memory_order_relaxed);
		if (p != 0) {
			sum += *(volatile uint8_t*)p;
		}
		it++;
		atomic_store_explicit(&s->iters, it, memory_order_relaxed);
	}
	t_guard = 0;
	free(ws);
	return NULL;
}

static void spinners_start(void) {
	cpu_set_t allowed;
	int       cpus[CPU_SETSIZE], ncpu = 0;
	if (sched_getaffinity(0, sizeof(allowed), &allowed) == 0) {
		for (int c = 0; c < CPU_SETSIZE; c++) {
			if (CPU_ISSET(c, &allowed)) {
				cpus[ncpu++] = c;
			}
		}
	}
	if (ncpu == 0) {
		cpus[ncpu++] = 0;
	}
	g_nspin = cfg.threads;
	if (cfg.pin && g_nspin > ncpu - 1) {
		fprintf(stderr, "ammbench: --threads %d with %d CPUs: %d spinners, so that each has a CPU of its own and the mapper too\n",
		        cfg.threads, ncpu, ncpu - 1 > 0 ? ncpu - 1 : 0);
		g_nspin = ncpu - 1 > 0 ? ncpu - 1 : 0;
	}
	g_touch_async = cfg.toucher_spinner && g_nspin > 0 && cfg.touch != T_NONE;
	g_spin        = aligned_alloc(64, sizeof(spin_t) * (size_t)(g_nspin ? g_nspin : 1));
	memset(g_spin, 0, sizeof(spin_t) * (size_t)(g_nspin ? g_nspin : 1));
	if (cfg.pin) { /* the mapper takes the last allowed CPU, spinners the first ones */
		cpu_set_t set;
		CPU_ZERO(&set);
		CPU_SET(cpus[ncpu - 1], &set);
		sched_setaffinity(0, sizeof(set), &set);
	}
	for (int i = 0; i < g_nspin; i++) {
		g_spin[i].idx = i;
		g_spin[i].cpu = cfg.pin ? cpus[i % ncpu] : -1;
		if (pthread_create(&g_spin[i].th, NULL, spinner, &g_spin[i]) != 0) {
			die("pthread_create failed");
		}
	}
}
static void spinners_stop(void) {
	atomic_store(&g_stop, 1);
	for (int i = 0; i < g_nspin; i++) {
		pthread_join(g_spin[i].th, NULL);
	}
}

/* ------------------------------------------------------------------------------------------------------------
 * System counters
 * ---------------------------------------------------------------------------------------------------------- */
/* One line of /proc/interrupts summed over CPUs (the whole machine, other processes included).
 * "TLB": TLB shootdown IPIs received. "CAL": function-call IPIs; the kernel's shootdowns arrive as such too, and
 * so do the flush rounds of the ammwin module's ipi modes, which the TLB line does not count. */
static uint64_t irq_read(const char* name) {
	FILE* f = fopen("/proc/interrupts", "r");
	if (f == NULL) {
		return 0;
	}
	const size_t nl   = strlen(name);
	char*        line = NULL;
	size_t       cap  = 0;
	uint64_t     sum  = 0;
	while (getline(&line, &cap, f) > 0) {
		char* p = line;
		while (*p == ' ') {
			p++;
		}
		if (strncmp(p, name, nl) == 0 && p[nl] == ':') {
			p += nl + 1;
			for (;;) {
				char*                    e;
				const unsigned long long v = strtoull(p, &e, 10);
				if (e == p) {
					break;
				}
				sum += v;
				p = e;
			}
			break;
		}
	}
	free(line);
	fclose(f);
	return sum;
}
static uint64_t tlb_read(void) { return irq_read("TLB"); }
static uint64_t cal_read(void) { return irq_read("CAL"); }
static uint64_t vma_count(void) {
	const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return 0;
	}
	static char buf[1 << 16];
	uint64_t    n = 0;
	ssize_t     r;
	while ((r = read(fd, buf, sizeof(buf))) > 0) {
		for (ssize_t i = 0; i < r; i++) {
			n += buf[i] == '\n';
		}
	}
	close(fd);
	return n;
}
static uint64_t minflt(int who) {
	struct rusage ru;
	getrusage(who, &ru);
	return (uint64_t)ru.ru_minflt;
}

/* ------------------------------------------------------------------------------------------------------------
 * Trace
 * ---------------------------------------------------------------------------------------------------------- */
typedef struct {
	uint64_t va, size, off;
	int      kind; /* 0 map, 1 unmap, 2 the end of a command buffer (va: its commands) */
	uint64_t t_us; /* the trace's time of the line, UINT64_MAX without one */
} rec_t;
static rec_t*   g_rec;
static size_t   g_nrec, g_nmaprec;
static uint64_t g_trace_lo = UINT64_MAX, g_trace_hi, g_outside, g_trace_bytes;

/* "# pool base size" lines (Kyty writes one per piece of direct memory given to the AMM pool) set the pool when
 * neither --pool-base nor --pool-size was given: the span from the lowest base to the highest end. */
static void scan_pool_lines(void) {
	FILE* f = fopen(cfg.trace, "r");
	if (f == NULL) {
		die("cannot open trace %s: %s", cfg.trace, strerror(errno));
	}
	uint64_t lo = UINT64_MAX, hi = 0;
	char     buf[512];
	while (fgets(buf, sizeof(buf), f) != NULL) {
		unsigned long long base = 0, size = 0;
		if (buf[0] == '#' && sscanf(buf, "# pool %llx %llx", &base, &size) == 2 && size != 0) {
			g_pool_lines++;
			lo = base < lo ? base : lo;
			hi = base + size > hi ? base + size : hi;
		}
	}
	fclose(f);
	if (g_pool_lines > 0 && !cfg.pool_given) {
		if (((lo | hi) & (PAGE - 1)) != 0 || hi - lo > 64 * 1024 * MIB) {
			die("%s: the pool lines span [0x%" PRIx64 ", 0x%" PRIx64 "): not usable, give --pool-base and --pool-size", cfg.trace, lo, hi);
		}
		cfg.pool_base = lo;
		cfg.pool_size = hi - lo;
	}
}

static void load_trace(void) {
	scan_pool_lines();
	FILE* f = fopen(cfg.trace, "r");
	if (f == NULL) {
		die("cannot open trace %s: %s", cfg.trace, strerror(errno));
	}
	const uint64_t bk_base = cfg.pool_base & ~(cfg.block - 1);
	size_t         cap = 0, lineno = 0;
	char           buf[512];
	while (fgets(buf, sizeof(buf), f) != NULL) {
		lineno++;
		if (cfg.limit > 0 && lineno > (size_t)cfg.limit) {
			break;
		}
		/* "va size dmem" (a map), "M va size dmem", "U va size" (an unmap), "B commands" (a command buffer ended);
		 * hex except the B count; each may end with the time of the line in microseconds (decimal). "#": a comment. */
		unsigned long long va = 0, size = 0, off = 0, t = 0;
		const char*        p  = buf;
		int                kind = 0, have_t = 0;
		while (*p == ' ' || *p == '\t') {
			p++;
		}
		if (*p == '#') {
			continue;
		}
		if ((*p == 'M' || *p == 'm') && (p[1] == ' ' || p[1] == '\t')) {
			p++;
		} else if ((*p == 'U' || *p == 'u') && (p[1] == ' ' || p[1] == '\t')) {
			kind = 1;
			p++;
		} else if ((*p == 'B' || *p == 'b') && (p[1] == ' ' || p[1] == '\t')) {
			kind = 2;
			p++;
		}
		if (kind == 2) {
			const int n = sscanf(p, "%llu %llu", &va, &t);
			if (n < 1) {
				continue;
			}
			have_t      = n == 2;
			g_has_batch = 1;
		} else if (kind == 1) {
			const int n = sscanf(p, "%llx %llx %llu", &va, &size, &t);
			if (n < 2 || size == 0) {
				continue;
			}
			have_t     = n == 3;
			g_explicit = 1;
		} else {
			const int n = sscanf(p, "%llx %llx %llx %llu", &va, &size, &off, &t);
			if (n < 3) {
				continue;
			}
			have_t = n == 4;
			if (off < cfg.pool_base || size == 0 || size > cfg.pool_size || off - cfg.pool_base > cfg.pool_size - size) {
				g_outside++; /* other direct memory: not part of the streamed pool, left out */
				continue;
			}
		}
		if (have_t) {
			g_ts_first = g_ts_first == UINT64_MAX ? t : g_ts_first;
			g_ts_last  = t > g_ts_last ? t : g_ts_last;
		} else {
			g_ts_missing++;
		}
		if (kind == 2) {
			size = 0;
		}
		if (kind != 2 && ((va | size | off) & (PAGE - 1)) != 0) {
			die("%s:%zu: values are not 4 KiB aligned", cfg.trace, lineno);
		}
		if (g_nrec == cap) {
			cap   = cap ? cap * 2 : 1 << 16;
			g_rec = realloc(g_rec, cap * sizeof(rec_t));
			if (g_rec == NULL) {
				die("out of memory (trace)");
			}
		}
		g_rec[g_nrec++] = (rec_t) {va, size, kind == 0 ? off - bk_base : 0, kind, have_t ? t : UINT64_MAX};
		if (kind != 0) {
			continue;
		}
		g_nmaprec++;
		g_trace_bytes += size;
		if (va < g_trace_lo) {
			g_trace_lo = va;
		}
		if (va + size > g_trace_hi) {
			g_trace_hi = va + size;
		}
	}
	fclose(f);
	/* unmaps of ranges outside the window the maps span belong to other direct memory: left out */
	size_t keep = 0;
	for (size_t i = 0; i < g_nrec; i++) {
		if (g_rec[i].kind == 1 && (g_rec[i].va + g_rec[i].size <= g_trace_lo || g_rec[i].va >= g_trace_hi)) {
			g_trace_u_outside++;
			continue;
		}
		g_rec[keep++] = g_rec[i];
	}
	g_nrec = keep;
	if (g_nmaprec == 0) {
		die("no usable lines in %s (pool [0x%" PRIx64 ", +0x%" PRIx64 "))", cfg.trace, cfg.pool_base, cfg.pool_size);
	}
}

/* ------------------------------------------------------------------------------------------------------------
 * Replay of one strategy
 * ---------------------------------------------------------------------------------------------------------- */
typedef struct {
	uint64_t iters[256], touch_ns[256];
	uint64_t t;
} snap_t;
static void spin_snap(snap_t* s) {
	s->t = now_ns();
	for (int i = 0; i < g_nspin && i < 256; i++) {
		s->iters[i]    = atomic_load_explicit(&g_spin[i].iters, memory_order_relaxed);
		s->touch_ns[i] = atomic_load_explicit(&g_spin[i].touch_ns, memory_order_relaxed);
	}
}
/* summed iterations per second of the spinners between two snapshots, outside their touch jobs */
static double spin_rate(const snap_t* a, const snap_t* b) {
	double total = 0;
	for (int i = 0; i < g_nspin && i < 256; i++) {
		const double secs = (double)(b->t - a->t) / 1e9 - (double)(b->touch_ns[i] - a->touch_ns[i]) / 1e9;
		if (secs > 0) {
			total += (double)(b->iters[i] - a->iters[i]) / secs;
		}
	}
	return total;
}

static void touch_after_map(uint32_t id) {
	map_t* m = &g_maps[id];
	if (cfg.touch == T_NONE) {
		return;
	}
	if (g_touch_async) {
		uint64_t h = atomic_load_explicit(&g_job_head, memory_order_relaxed);
		if (h - atomic_load(&g_job_claim) >= JOBCAP) {
			const uint64_t t0 = now_ns();
			while (h - atomic_load(&g_job_claim) >= JOBCAP) {
				cpu_relax();
			}
			g_touch_wait_ns += now_ns() - t0;
		}
		m->touch_queued    = 1;
		g_jobs[h % JOBCAP] = (job_t) {m->va, m->size, id};
		atomic_store_explicit(&g_job_head, h + 1, memory_order_release);
	} else {
		const uint64_t t0 = now_ns();
		touch_range(m->va, m->size, cfg.touch);
		lat_add(&L_touch, now_ns() - t0);
	}
	m->probe_slot = (int32_t)(id & (NPROBE - 1));
	atomic_store_explicit(&g_probe[m->probe_slot], (uintptr_t)m->va, memory_order_relaxed);
}

static int run_replay(int result_fd) {
	if (cfg.strat == S_AMMWIN) {
		cfg.backing = B_AMMWIN; /* whatever backing the other strategies of this invocation use */
		cfg.cmdbuf  = 0;        /* its batches end at the trace's B lines or every --batch ops */
	}
	const uint64_t bk_base = cfg.pool_base & ~(cfg.block - 1);
	const uint64_t bk_end  = (cfg.pool_base + cfg.pool_size + cfg.block - 1) & ~(cfg.block - 1);
	const uint64_t va_lo   = g_trace_lo & ~(2 * MIB - 1);
	const uint64_t va_hi   = (g_trace_hi + 2 * MIB - 1) & ~(2 * MIB - 1);
	if ((va_hi - va_lo) / (1024 * MIB) > (uint64_t)cfg.max_window_gib) {
		die("the trace spans %" PRIu64 " GiB of guest addresses; more than --max-window-gib %d", (va_hi - va_lo) / (1024 * MIB),
		    cfg.max_window_gib);
	}
	const size_t total = g_nrec * (size_t)cfg.repeat;
	if (g_explicit && cfg.evict_ahead > 0) {
		cfg.evict_ahead = 0; /* the trace has its own unmaps */
	}
	g_pool_lo = cfg.pool_base - bk_base;
	g_pool_hi = g_pool_lo + cfg.pool_size;
	engine_init(va_lo, va_hi, bk_end - bk_base, (uint32_t)total * 4 + 64);
	if (cfg.strat == S_REVIVE) {
		pool_release(g_pool_lo, cfg.pool_size);
	}
	spinners_start();

	/* Calibration: the spinners alone while this thread computes without mapping anything. */
	snap_t         c0, c1, r0, r1;
	const uint64_t tlb_c0 = tlb_read(), cal_c0 = cal_read();
	spin_snap(&c0);
	{
		volatile uint64_t x   = 1;
		const uint64_t    end = now_ns() + (uint64_t)cfg.calib_ms * 1000000ull;
		while (now_ns() < end) {
			for (int i = 0; i < 2000; i++) {
				x = x * 6364136223846793005ull + 1442695040888963407ull;
			}
		}
	}
	spin_snap(&c1);
	const uint64_t tlb_c1     = tlb_read(), cal_c1 = cal_read();
	const double   idle_rate  = spin_rate(&c0, &c1);
	const double   tlb_bg_s   = (double)(tlb_c1 - tlb_c0) / ((double)(c1.t - c0.t) / 1e9);
	const double   cal_bg_s   = (double)(cal_c1 - cal_c0) / ((double)(c1.t - c0.t) / 1e9);

	const long     vma_every  = cfg.vma_sample > 0 ? cfg.vma_sample : (long)(total / 8 ? total / 8 : 1);
	uint64_t       vma_peak = 0, vma_at_peak = 0, vma_peak_bytes = 0;
	const uint64_t flt0 = minflt(RUSAGE_SELF), fltm0 = minflt(RUSAGE_THREAD);
	const uint64_t tlb0 = tlb_read(), cal0 = cal_read();
	uint32_t*      victims = xcalloc(1024, sizeof(uint32_t));
	size_t         vcap    = 1024;
	spin_snap(&r0);
	const uint64_t t_start = now_ns();
	size_t         n = 0, nm = 0;
	for (int rep = 0; rep < cfg.repeat; rep++) {
		for (size_t i = 0; i < g_nrec; i++, n++) {
			const rec_t* r = &g_rec[i];
			if (cfg.pace_trace && r->t_us != UINT64_MAX) {
				/* the recorded time of the line, every pass of --repeat one trace span later */
				const uint64_t at_us  = r->t_us - g_ts_first + (uint64_t)rep * (g_ts_last - g_ts_first);
				const uint64_t target = t_start + (uint64_t)((double)at_us * 1000.0 / cfg.speed);
				const uint64_t now    = now_ns();
				if (now < target) {
					struct timespec ts = {(time_t)(target / 1000000000ull), (long)(target % 1000000000ull)};
					clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
				} else if (now - target > 1000000ull) { /* the replay is more than 1 ms behind the recording */
					g_pace_late++;
					g_pace_lag_max_ns = now - target > g_pace_lag_max_ns ? now - target : g_pace_lag_max_ns;
				}
			}
			if (r->kind == 2) { /* the end of a command buffer in the trace: the batch strategies flush here */
				g_trace_batches++;
				flush_queue();
			} else if (r->kind == 1) { /* an unmap from the trace */
				g_trace_unmaps++;
				if (unmap_range(r->va, r->size) == 0) {
					g_unmap_nothing++;
				}
			} else {
			const uint64_t vp = (r->va - g_va_lo) >> PS, np = r->size >> PS, pp = r->off >> PS;
			if (g_explicit) {
				/* the trace has its own unmaps: only what this map replaces goes, as an mmap over it would */
				g_aw_implicit = 1; /* ammwin: the MAP itself replaces what is there */
				g_implicit_unmaps += unmap_range(r->va, r->size);
				g_aw_implicit = 0;
				for (uint64_t k = 0; k < np; k++) {
					if (pool_owner[pp + k] != 0) {
						g_trace_aliases++; /* the trace maps pool pages that are still mapped elsewhere */
						break;
					}
				}
			} else {
			/* Synthesized unmaps: every live mapping that overlaps the range or holds any of its pool pages. */
			size_t nv = 0;
			g_mark++;
			for (int pass = 0; pass < 2; pass++) {
				const uint32_t* owner = pass == 0 ? va_owner + vp : pool_owner + pp;
				for (uint64_t k = 0; k < np; k++) {
					const uint32_t o = owner[k];
					if (o != 0 && g_maps[o - 1].mark != g_mark) {
						g_maps[o - 1].mark = g_mark;
						if (pass == 0) {
							g_victims_va++; /* its addresses are mapped over right away */
						} else {
							g_victims_pool++; /* only its pool pages are reused, at other addresses */
						}
						if (nv == vcap) {
							vcap *= 2;
							victims = realloc(victims, vcap * sizeof(uint32_t));
							if (victims == NULL) {
								die("out of memory (victims)");
							}
						}
						victims[nv++] = o - 1;
					}
				}
			}
			for (size_t k = 0; k < nv; k++) {
				op_unmap(victims[k]);
			}
			g_victims += nv;
			/* --evict-ahead: the game's own eviction, arriving as a batch in one command buffer. */
			if (cfg.evict_ahead > 0 && g_live_bytes + cfg.evict_free > cfg.pool_size) {
				int done = 0;
				while (done < cfg.evict_ahead) {
					while (g_oldest < g_nmaps && !g_maps[g_oldest].live) {
						g_oldest++;
					}
					if (g_oldest >= g_nmaps) {
						break;
					}
					op_unmap(g_oldest);
					g_evict_unmaps++;
					done++;
				}
				if (done > 0) {
					g_evict_batches++;
					flush_queue();
				}
			}
			}
			uint32_t  ids[64];
			const int nid = do_map(r->va, r->size, r->off, ids, 64);
			for (int k = 0; k < nid && cfg.strat != S_AMMWIN; k++) { /* ammwin touches after the call that maps it */
				touch_after_map(ids[k]);
			}
			nm++;
			}
			if (r->kind == 0 && !g_has_batch && cfg.cmdbuf > 0 && nm % (size_t)cfg.cmdbuf == 0) {
				flush_queue(); /* synthetic command-buffer end */
			}
			if ((long)((n + 1) % (size_t)vma_every) == 0) {
				const uint64_t v = vma_count();
				if (v > vma_peak) {
					vma_peak = v;
				}
				if (g_live_bytes >= vma_peak_bytes) {
					vma_peak_bytes = g_live_bytes;
					vma_at_peak    = v;
				}
			}
			if (cfg.rate > 0) {
				const uint64_t target = t_start + (uint64_t)((double)nm * 1e9 / cfg.rate);
				if (now_ns() < target) {
					struct timespec ts = {(time_t)(target / 1000000000ull), (long)(target % 1000000000ull)};
					clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
				}
			}
		}
	}
	if (cfg.strat == S_AMMWIN) {
		aw_flush(); /* what the last command buffer left in the queue */
	}
	const uint64_t t_end = now_ns();
	while (g_touch_async && atomic_load(&g_job_done) < atomic_load(&g_job_head)) {
		cpu_relax(); /* the queued touches finish before the counters are read */
	}
	spin_snap(&r1);
	const uint64_t tlb1 = tlb_read(), cal1 = cal_read();
	const uint64_t flt1 = minflt(RUSAGE_SELF), fltm1 = minflt(RUSAGE_THREAD);
	{
		const uint64_t v = vma_count();
		if (v > vma_peak) {
			vma_peak = v;
		}
		if (g_live_bytes >= vma_peak_bytes) {
			vma_at_peak = v;
		}
	}
	uint64_t segv = 0, touch_ns = 0, touch_n = 0;
	for (int i = 0; i < g_nspin; i++) {
		segv += atomic_load(&g_spin[i].segv);
		touch_ns += atomic_load(&g_spin[i].touch_ns);
		touch_n += atomic_load(&g_spin[i].touch_n);
	}
	const double run_rate = spin_rate(&r0, &r1);
	uint64_t     sc_run[SC_N];
	memcpy(sc_run, g_sc, sizeof(sc_run));
	const uint64_t acc_run = g_acc;

	/* Stop the load, then bring every strategy to the same final state and check it. */
	spinners_stop();
	double gpu_drain_ms = 0;
	if ((cfg.gpu_va || wm_gpu()) && g_syncobj != 0) {
		const uint64_t t0 = now_ns();
		if (gem_va_wait(g_va_point, 5000) != 0) {
			g_va_timeouts++;
		}
		gpu_drain_ms = (double)(now_ns() - t0) / 1e6;
	}
	const uint64_t ev_run_bytes = g_ev_bytes, cache_end = g_cache_bytes;
	const uint64_t f0 = g_acc;
	finalize();
	const double   finalize_ms = (double)(g_acc - f0) / 1e6;
	const uint64_t verr        = cfg.verify ? verify_final() : 0;

	const double wall = (double)(t_end - t_start) / 1e9, win = (double)(r1.t - r0.t) / 1e9;
	double       mm, md, mp, vm_, vd, vp99, bm, bd, bp, um, ud, up, ubm, ubd, ubp, fm, fd, fp, tm, td, tp;
	lat_stats(&L_map, &mm, &md, &mp);
	lat_stats(&L_view, &vm_, &vd, &vp99);
	lat_stats(&L_bind, &bm, &bd, &bp);
	lat_stats(&L_unmap, &um, &ud, &up);
	lat_stats(&L_unbind, &ubm, &ubd, &ubp);
	lat_stats(&L_flush, &fm, &fd, &fp);
	lat_stats(&L_touch, &tm, &td, &tp);
	if (g_touch_async && touch_n != 0) {
		tm = (double)touch_ns / (double)touch_n / 1e3; /* per touch job, on the spinner that ran it */
	}
	uint64_t sc_total = 0;
	for (int k = 0; k < SC_N; k++) {
		sc_total += sc_run[k];
	}
	const double    maps    = (double)(g_maps_done ? g_maps_done : 1);
	const uint64_t  tlb     = tlb1 - tlb0;
	const uint64_t  cal     = cal1 - cal0;
	const double    sys_us  = (double)acc_run / 1e3 / maps;
	const double    spinrel = g_nspin > 0 && idle_rate > 0 ? run_rate / idle_rate : NAN;
	struct utsname  un;
	uname(&un);

	char  line[8192];
	int   o = 0;
#define ADD(...) o += snprintf(line + o, sizeof(line) - (size_t)o, __VA_ARGS__)
	ADD("RESULT strategy=%s backing=%s view_map=%s gpu_va=%d gpu_va_wait=%d threads=%d pinned=%d touch=%s touch_op=%s toucher=%s",
	    strat_name[cfg.strat], backing_name(), view_name(), cfg.gpu_va || wm_gpu(), cfg.gpu_va_wait, g_nspin, cfg.pin,
	    touch_name[cfg.touch], cfg.touch_read ? "read" : "write", cfg.touch == T_NONE ? "none" : g_touch_async ? "spinner" : "mapper");
	ADD(" rate=%.0f limit=%ld repeat=%d cmdbuf=%d flush_every=%d evict_ahead=%d evict_free_mib=%" PRIu64 " stale_max=%d", cfg.rate, cfg.limit,
	    cfg.repeat, cfg.cmdbuf, cfg.flush_every, cfg.evict_ahead, cfg.evict_free / MIB, cfg.stale_max);
	ADD(" zap_on_map=%s span_gap_kib=%" PRIu64 " park_guard=%d no_merge=%d", cfg.zap_on_map_flush ? "flush" : "over", cfg.span_gap / KIB,
	    cfg.park_guard, g_no_merge);
	ADD(" maps=%" PRIu64 " unmaps=%" PRIu64 " pieces=%" PRIu64 " outside_pool=%" PRIu64 " mapped_mib=%" PRIu64, g_maps_done, g_unmaps_done,
	    g_pieces, g_outside, g_map_bytes / MIB);
	ADD(" wall_s=%.3f maps_per_s=%.0f", wall, maps / wall);
	ADD(" map_us_mean=%.2f map_us_med=%.2f map_us_p99=%.2f view_us_mean=%.2f bind_us_mean=%.2f", mm, md, mp, vm_, bm);
	ADD(" unmap_us_mean=%.2f unmap_us_med=%.2f unmap_us_p99=%.2f unbind_us_mean=%.2f", um, ud, up, ubm);
	ADD(" flushes=%" PRIu64 " flush_us_mean=%.2f flush_us_p99=%.2f flush_ranges=%" PRIu64 " flush_calls=%" PRIu64 " zap_call=%s", g_flushes,
	    fm, fp, g_flush_ranges, g_flush_calls, cfg.strat == S_BATCH_ZAP ? g_zap_how : "n/a");
	ADD(" sys_us_per_map=%.2f touch_us_mean=%.2f touch_wait_ms=%.1f", sys_us, tm, (double)g_touch_wait_ns / 1e6);
	for (int k = 0; k < SC_N; k++) {
		ADD(" sc_%s=%" PRIu64, sc_name[k], sc_run[k]);
	}
	ADD(" sc_total=%" PRIu64 " sc_per_map=%.2f", sc_total, (double)sc_total / maps);
	ADD(" tlb_shootdowns=%" PRIu64 " tlb_per_s=%.0f tlb_per_map=%.2f tlb_background_per_s=%.0f tlb_flushes_est=%.0f", tlb, (double)tlb / win,
	    (double)tlb / maps, tlb_bg_s, g_nspin > 0 ? (double)tlb / g_nspin : 0.0);
	ADD(" cal_ipis=%" PRIu64 " cal_per_s=%.0f cal_per_map=%.2f cal_background_per_s=%.0f", cal, (double)cal / win, (double)cal / maps, cal_bg_s);
	ADD(" minflt=%" PRIu64 " minflt_mapper=%" PRIu64, flt1 - flt0, fltm1 - fltm0);
	ADD(" spin_idle_per_s=%.0f spin_run_per_s=%.0f spin_rel=%.4f spin_faults=%" PRIu64, idle_rate, run_rate, spinrel, segv);
	ADD(" peak_mapped_mib=%" PRIu64 " live_end=%" PRIu64 " vma_peak=%" PRIu64 " vma_at_peak_mapped=%" PRIu64, g_peak_bytes / MIB, g_nlive,
	    vma_peak, vma_at_peak);
	ADD(" victims=%" PRIu64 " victims_va=%" PRIu64 " victims_pool=%" PRIu64 " evict_batches=%" PRIu64 " evict_unmaps=%" PRIu64
	    " stale_evicted=%" PRIu64 " revives=%" PRIu64 " move_fallback=%" PRIu64 " move_split=%" PRIu64,
	    g_victims, g_victims_va, g_victims_pool, g_evict_batches, g_evict_unmaps, g_evicted, g_revives, g_move_fallback, g_move_split);
	ADD(" pace=%s speed=%.2f trace_span_s=%.3f trace_batches=%" PRIu64 " batches_from_trace=%d pace_late=%" PRIu64 " pace_lag_max_ms=%.2f"
	    " pool_base=0x%" PRIx64 " pool_mib=%" PRIu64 " pool_from_trace=%d",
	    cfg.pace_trace ? "trace" : cfg.rate > 0 ? "rate" : "none", cfg.speed,
	    g_ts_first != UINT64_MAX ? (double)(g_ts_last - g_ts_first) / 1e6 : 0.0, g_trace_batches, g_has_batch, g_pace_late,
	    (double)g_pace_lag_max_ns / 1e6, cfg.pool_base, cfg.pool_size / MIB, g_pool_lines > 0 && !cfg.pool_given);
	ADD(" unmaps_from_trace=%d trace_unmap_lines=%" PRIu64 " unmap_nothing=%" PRIu64 " splits=%" PRIu64 " implicit_unmaps=%" PRIu64
	    " trace_aliases=%" PRIu64,
	    g_explicit, g_trace_unmaps, g_unmap_nothing, g_splits, g_implicit_unmaps, g_trace_aliases);
	if (cfg.strat == S_REVIVE) {
		ADD(" revive_max_mib=%" PRIu64 " revive_hits=%" PRIu64 " revive_hit_rate=%.4f revive_hit_mib=%" PRIu64 " revive_hit_mib_rate=%.4f"
		    " revive_hit_rate_meaningful=%d",
		    cfg.revive_max / MIB, g_revive_hits, (double)g_revive_hits / maps, g_revive_hit_bytes / MIB,
		    g_map_bytes ? (double)g_revive_hit_bytes / (double)g_map_bytes : 0.0, g_explicit);
		ADD(" revive_evict_bound=%" PRIu64 " revive_evict_pool=%" PRIu64 " revive_evict_overlap=%" PRIu64 " revive_evict_mib=%" PRIu64
		    " revive_cache_peak_mib=%" PRIu64 " revive_cache_end_mib=%" PRIu64 " revive_frag_allocs=%" PRIu64 " revive_forced_unmaps=%" PRIu64,
		    g_ev[EV_BOUND], g_ev[EV_POOL], g_ev[EV_OVERLAP], ev_run_bytes / MIB, g_cache_peak / MIB, cache_end / MIB, g_revive_frag,
		    g_revive_forced);
	}
	if (cfg.strat == S_AMMWIN) {
		ADD(" aw_flush_mode=%s aw_flush_default=%d aw_batch=%d aw_batches=%" PRIu64 " aw_ops=%" PRIu64 " aw_ops_per_batch=%.2f"
		    " aw_forced_flushes=%" PRIu64,
		    aw_flush_name[cfg.aw_flush], g_aw_flush_auto, g_has_batch ? 0 : cfg.aw_batch, sc_run[SC_AMMWIN], g_aw_ops,
		    sc_run[SC_AMMWIN] ? (double)g_aw_ops / (double)sc_run[SC_AMMWIN] : 0.0, g_aw_forced);
		ADD(" aw_flushes=%" PRIu64 " aw_flush_cpus=%" PRIu64 " aw_flushes_per_map=%.3f aw_pages_installed=%" PRIu64 " aw_pages_cleared=%" PRIu64
		    " aw_pages_replaced=%" PRIu64 " aw_caps=0x%x aw_flush_ceiling=%u aw_verify_probes=%" PRIu64 " aw_verify_stale=%" PRIu64
		    " aw_verify_ms=%.1f",
		    g_aw_flushes, g_aw_flush_cpus, (double)g_aw_flushes / maps, g_aw_installed, g_aw_cleared, g_aw_replaced, g_aw_info.caps,
		    g_aw_info.flush_ceiling, g_aw_probes, g_aw_stale, (double)g_aw_verify_ns / 1e6);
		if (cfg.aw_winmap) {
			ADD(" wm_gpu=%d wm_max_ops=%u wm_max_pinned_mib=%" PRIu64 " wm_eintr=%" PRIu64, wm_gpu(), g_wm_query.max_ops,
			    (uint64_t)g_wm_query.max_pinned / MIB, g_wm_eintr);
		}
	}
	ADD(" populate_fail=%" PRIu64 " populate_errno=%s zap_refused=%" PRIu64 " zap_errno=%s zap_partial=%" PRIu64 " direct_refused=%s",
	    g_pop_fail, errname(g_pop_errno), g_zap_refused, errname(g_zap_errno), g_zap_partial, errname(g_direct_refused));
	ADD(" bo_created=%" PRIu64 " bo_create_ms=%.1f gpu_drain_ms=%.1f va_timeouts=%d va_explicit=%d prt_net=%d va_timeline=%d", g_bo_created,
	    (double)g_bo_create_ns / 1e6, gpu_drain_ms, g_va_timeouts, g_va_explicit, g_prt_net, g_syncobj != 0);
	ADD(" finalize_ms=%.2f stale_read=%s verify=%s kernel=%s", finalize_ms,
	    cfg.strat == S_AMMWIN && cfg.aw_flush == AMM_AW_FLUSH_NONE ? "until-tlb-entry-evicted" : strat_stale[cfg.strat],
	    !cfg.verify ? "skipped" : verr == 0 ? "ok" : "FAIL", un.release);
#undef ADD

	if (!cfg.quiet) {
	printf("\n== %s (%s, view-map %s%s) ==\n", strat_name[cfg.strat], backing_name(), view_name(),
	       cfg.gpu_va || wm_gpu() ? ", gpu-va" : "");
	printf("  maps %" PRIu64 " (%" PRIu64 " pieces), unmaps %" PRIu64 " (%" PRIu64 " mapped over at once, %" PRIu64 " for their pool pages, %" PRIu64
	       " evicted ahead), %.3f s, %.0f maps/s%s\n",
	       g_maps_done, g_pieces, g_unmaps_done, g_victims_va, g_victims_pool, g_evict_unmaps, wall, maps / wall, cfg.rate > 0 || cfg.pace_trace ? " (paced)" : "");
	printf("  map   us  mean %.2f  median %.2f  p99 %.2f   (cpu view %.2f, gpu bind %.2f)\n", mm, md, mp, vm_, bm);
	printf("  unmap us  mean %.2f  median %.2f  p99 %.2f   (gpu unbind %.2f)\n", um, ud, up, ubm);
	if (g_flushes != 0) {
		printf("  flush us  mean %.2f  p99 %.2f   %" PRIu64 " flushes, %" PRIu64 " ranges -> %" PRIu64 " calls%s%s\n", fm, fp, g_flushes,
		       g_flush_ranges, g_flush_calls, cfg.strat == S_BATCH_ZAP ? " via " : "", cfg.strat == S_BATCH_ZAP ? g_zap_how : "");
	}
	printf("  mapper time in syscalls per map: %.2f us; syscalls per map: %.2f (", sys_us, (double)sc_total / maps);
	for (int k = 0, first = 1; k < SC_N; k++) {
		if (sc_run[k] != 0) {
			printf("%s%s %" PRIu64, first ? "" : ", ", sc_name[k], sc_run[k]);
			first = 0;
		}
	}
	printf(")\n");
	printf("  TLB shootdowns %" PRIu64 " (%.0f/s, %.2f per map; about %.0f flushes if each reached every spinner; machine background %.0f/s)\n",
	       tlb, (double)tlb / win, (double)tlb / maps, g_nspin > 0 ? (double)tlb / g_nspin : 0.0, tlb_bg_s);
	printf("  function-call IPIs (CAL; kernel shootdowns and the ammwin module's flush rounds both arrive as these) %" PRIu64
	       " (%.0f/s, %.2f per map; machine background %.0f/s)\n",
	       cal, (double)cal / win, (double)cal / maps, cal_bg_s);
	if (cfg.strat == S_AMMWIN) {
		printf("  ammwin: flush mode %s%s; %" PRIu64 " BATCH calls with %" PRIu64 " ops (%.2f per call%s); module: %" PRIu64 " flushes addressing %" PRIu64
		       " CPUs in all, %" PRIu64 " PTEs installed, %" PRIu64 " cleared, %" PRIu64 " replaced; %" PRIu64 " pool blocks first used in %.1f ms (not timed)\n",
		       aw_flush_name[cfg.aw_flush], g_aw_flush_auto ? " (default)" : "", sc_run[SC_AMMWIN], g_aw_ops,
		       sc_run[SC_AMMWIN] ? (double)g_aw_ops / (double)sc_run[SC_AMMWIN] : 0.0,
		       g_has_batch ? ", one call per command buffer of the trace" : "", g_aw_flushes, g_aw_flush_cpus, g_aw_installed, g_aw_cleared,
		       g_aw_replaced, g_bo_created, (double)g_bo_create_ns / 1e6);
		printf("  ammwin: verify probed %" PRIu64 " unmapped guest pages (%" PRIu64 " readable through a stale TLB entry) in %.1f ms\n", g_aw_probes,
		       g_aw_stale, (double)g_aw_verify_ns / 1e6);
		if (cfg.aw_mock) {
			printf("  ammwin: --ammwin-mock: the module was emulated with mmap calls; none of these times say anything about it\n");
		}
		if (cfg.aw_winmap) {
			printf("  winmap: the device was DRM_IOCTL_AMDGPU_BC250_WINMAP, GPU side %s%s; 'flushes' are not reported by it (one CPU "
			       "TLB flush per call); PTEs cleared include replaced ones; %" PRIu64 " calls repeated after EINTR\n",
			       wm_gpu() ? "on" : "off (SKIP_GPU)", wm_gpu() && cfg.gpu_va_wait ? ", each call waited for its page-table update" : "",
			       g_wm_eintr);
		}
	}
	printf("  page faults %" PRIu64 " (mapper thread %" PRIu64 "); touch %s by %s, %.2f us mean\n", flt1 - flt0, fltm1 - fltm0,
	       touch_name[cfg.touch], cfg.touch == T_NONE ? "nobody" : g_touch_async ? "spinners" : "mapper", tm);
	printf("  spinners: %d, %.0f iterations/s with the mapper idle, %.0f during the replay: %.4f of idle; guarded faults %" PRIu64 "\n",
	       g_nspin, idle_rate, run_rate, spinrel, segv);
	printf("  peak mapped %" PRIu64 " MiB; VMAs at peak %" PRIu64 ", most seen %" PRIu64 "; stale read possible: %s; final state %s\n",
	       g_peak_bytes / MIB, vma_at_peak, vma_peak, strat_stale[cfg.strat], !cfg.verify ? "not checked" : verr == 0 ? "ok" : "WRONG");
	if (g_pop_fail != 0) {
		printf("  populate: MADV_POPULATE_WRITE refused %" PRIu64 " times (%s)\n", g_pop_fail, errname(g_pop_errno));
	}
	if (g_zap_refused != 0) {
		printf("  batch-zap: MADV_DONTNEED refused (%s) on this backing: the views were kept and replaced at the next map, as lazy does\n",
		       errname(g_zap_errno));
	}
	if (cfg.pace_trace) {
		printf("  paced by the trace's timestamps at speed %.2f (%.3f s recorded): %" PRIu64 " lines ran more than 1 ms late, at most %.2f ms\n",
		       cfg.speed, (double)(g_ts_last - g_ts_first) / 1e6, g_pace_late, (double)g_pace_lag_max_ns / 1e6);
	}
	if (g_has_batch) {
		printf("  command-buffer ends from the trace: %" PRIu64 " (the batch strategies flush there; --cmdbuf is not used)\n", g_trace_batches);
	}
	if (g_explicit) {
		printf("  unmaps from the trace: %" PRIu64 " lines (%" PRIu64 " found nothing mapped), %" PRIu64 " mappings cut, %" PRIu64
		       " mappings replaced by a map over them, %" PRIu64 " maps of pool pages still mapped elsewhere\n",
		       g_trace_unmaps, g_unmap_nothing, g_splits, g_implicit_unmaps, g_trace_aliases);
	}
	if (cfg.strat == S_REVIVE) {
		printf("  revive: %" PRIu64 " of %" PRIu64 " maps served from the cache (%.1f%%), %" PRIu64 " of %" PRIu64 " MiB (%.1f%%)%s\n",
		       g_revive_hits, g_maps_done, 100.0 * (double)g_revive_hits / maps, g_revive_hit_bytes / MIB, g_map_bytes / MIB,
		       g_map_bytes ? 100.0 * (double)g_revive_hit_bytes / (double)g_map_bytes : 0.0,
		       g_explicit ? "" : "  [unmaps are synthesized right before the map that needs them: this rate says nothing about the game]");
		printf("  revive: cache bound %" PRIu64 " MiB, peak %" PRIu64 " MiB, at the end %" PRIu64 " MiB; evictions: %" PRIu64 " at the bound, %" PRIu64
		       " for pool pages, %" PRIu64 " partly overlapped by a map (%" PRIu64 " MiB in all); %" PRIu64 " maps placed in pieces, %" PRIu64
		       " forced unmaps\n",
		       cfg.revive_max / MIB, g_cache_peak / MIB, cache_end / MIB, g_ev[EV_BOUND], g_ev[EV_POOL], g_ev[EV_OVERLAP], ev_run_bytes / MIB,
		       g_revive_frag, g_revive_forced);
	}
	if (cfg.strat == S_VIEW_MOVE || cfg.strat == S_NOPH) {
		printf("  view-move: %" PRIu64 " maps got a fresh view instead, %" PRIu64 " extra mremaps at cuts; no-placeholder: %" PRIu64
		       " maps only needed mprotect\n",
		       g_move_fallback, g_move_split, g_revives);
	}
	}
	puts(line);
	fflush(stdout);
	if (result_fd >= 0) {
		if (write(result_fd, line, strlen(line)) < 0) {
		}
	}
	gem_destroy();
	return verr == 0 ? 0 : 1;
}

/* ------------------------------------------------------------------------------------------------------------
 * Self-test: aliasing and final state, for the strategy and view-map in cfg
 * ---------------------------------------------------------------------------------------------------------- */
static uint8_t pat(uint8_t seed, uint64_t i) { return (uint8_t)(seed + (i >> PS) * 7 + (i & 0xff)); }
static void    fill(uint64_t va, uint64_t len, uint8_t seed) {
	for (uint64_t i = 0; i < len; i++) {
		((volatile uint8_t*)va)[i] = pat(seed, i);
	}
}
static bool check(uint64_t va, uint64_t len, uint8_t seed) {
	for (uint64_t i = 0; i < len; i++) {
		if (((volatile uint8_t*)va)[i] != pat(seed, i)) {
			return false;
		}
	}
	return true;
}
/* as check(), for bytes [start, start+len) of a range that fill() wrote from its byte 0 */
static bool check_from(uint64_t va, uint64_t len, uint8_t seed, uint64_t start) {
	for (uint64_t i = 0; i < len; i++) {
		if (((volatile uint8_t*)va)[i] != pat(seed, start + i)) {
			return false;
		}
	}
	return true;
}
/* ammwin: the pool itself is read through a read-only view of the range in the scratch area. */
static bool aw_pool_check(uint64_t off, uint64_t len, uint8_t seed) {
	struct amm_aw_op    op = {g_aw_scratch, len, off, AMM_AW_OP_MAP, AMM_AW_PROT_RO}, un = {g_aw_scratch, len, 0, AMM_AW_OP_UNMAP, 0};
	struct amm_aw_batch b;
	if (len > AW_SCRATCH || aw_dev_batch(&op, 1, &b, AMM_AW_FLUSH_ZAP) != 0) {
		return false;
	}
	const bool ok = check(g_aw_scratch, len, seed);
	return aw_dev_batch(&un, 1, &b, AMM_AW_FLUSH_ZAP) == 0 && ok;
}
/* Reads the backing itself, not through a guest view: pread of the memfd, or a temporary map of the block. */
static bool backing_check(uint64_t off, uint64_t len, uint8_t seed) {
	if (cfg.backing == B_AMMWIN) {
		return aw_pool_check(off, len, seed);
	}
	for (uint64_t done = 0; done < len;) {
		const uint64_t at = off + done, blk = at / cfg.block, inner = at - blk * cfg.block;
		const uint64_t part = len - done < cfg.block - inner ? len - done : cfg.block - inner;
		uint8_t*       p    = mmap(NULL, cfg.block, PROT_READ, MAP_SHARED, bk_fd(), (off_t)bk_off((uint32_t)blk));
		if (p == MAP_FAILED) {
			return false;
		}
		bool ok = true;
		for (uint64_t i = 0; i < part && ok; i++) {
			ok = p[inner + i] == pat(seed, done + i);
		}
		munmap(p, cfg.block);
		if (!ok) {
			return false;
		}
		done += part;
	}
	return true;
}

/* revive ignores the trace's pool offsets, so the aliasing checks of the other strategies do not apply to it. */
static int selftest_revive(void) {
	const uint64_t K64  = 64 * KIB, L = 4 * K64;
	const uint64_t base = cfg.va_base ? cfg.va_base : 0x80000000000ull;
	cfg.touch           = T_NONE;
	cfg.revive_max      = 2 * MIB;
	engine_init(base, base + 256 * MIB, 4 * cfg.block, 256);
	pool_release(0, g_bk_size);
	const uint64_t VA1 = base + MIB, VA2 = base + 64 * MIB + K64, VA3 = base + 8 * MIB, VA4 = base + 16 * MIB, VA5 = base + 96 * MIB;
	int            fail = 0;
#define CHECK(cond, text) \
	do { \
		if (!(cond)) { \
			fail++; \
			fprintf(stderr, "  selftest %s/%s: FAIL: %s\n", strat_name[cfg.strat], view_name(), text); \
		} \
	} while (0)
#define SC_TOTAL() \
	(g_sc[SC_MMAP_VIEW] + g_sc[SC_MMAP_WHOLE] + g_sc[SC_MMAP_PH] + g_sc[SC_MUNMAP] + g_sc[SC_MREMAP] + g_sc[SC_MPROTECT] + \
	 g_sc[SC_MADVISE] + g_sc[SC_GEM_VA])
	/* a range unmapped and mapped again comes back from the cache without a syscall, with its old contents */
	uint32_t a = op_map(VA1, L, 0);
	fill(VA1, L, 0x31);
	op_unmap(a);
	CHECK(probe_read(VA1, NULL) == 0, "a cached range is not readable (its view was not kept)");
	const uint64_t sc0 = SC_TOTAL();
	a                  = op_map(VA1, L, 0);
	CHECK(SC_TOTAL() == sc0 && g_revive_hits == 1, "a map of a cached range was not served from the cache without a syscall");
	CHECK(check(VA1, L, 0x31), "a revived range does not show its pages");
	/* a map that covers only part of a cached range evicts it: the rest is really unmapped */
	op_unmap(a);
	op_map(VA1, 2 * K64, 0);
	CHECK(g_ev[EV_OVERLAP] == 1 && probe_read(VA1 + 2 * K64, NULL) < 0, "the rest of a partly overlapped cached range is still mapped");
	fill(VA1, 2 * K64, 0x32);
	/* two cached neighbours serve one map that covers exactly both */
	const uint32_t d1 = op_map(VA2, K64, 0), d2 = op_map(VA2 + K64, K64, 0);
	fill(VA2, 2 * K64, 0x33);
	op_unmap(d1);
	op_unmap(d2);
	uint32_t  ids[8];
	const int nd = do_map(VA2, 2 * K64, 0, ids, 8);
	CHECK(nd == 2 && g_revive_hits == 2 && check(VA2, 2 * K64, 0x33), "a map exactly covered by two cached ranges was not served from them");
	/* an unmap of the middle of a mapping: the rest stays mapped */
	op_map(VA3, L, 0);
	fill(VA3, K64, 0x35);
	fill(VA3 + 2 * K64, 2 * K64, 0x36);
	CHECK(unmap_range(VA3 + K64, K64) == 1 && g_splits == 2, "an unmap of the middle of a mapping did not cut it twice");
	CHECK(check(VA3, K64, 0x35) && check(VA3 + 2 * K64, 2 * K64, 0x36), "the rest of a mapping lost data when its middle was unmapped");
	/* the bound (2 MiB here): the oldest cached range is really unmapped */
	uint32_t e[3];
	for (int k = 0; k < 3; k++) {
		e[k] = op_map(VA4 + (uint64_t)k * 2 * MIB, MIB, 0);
	}
	for (int k = 0; k < 3; k++) {
		op_unmap(e[k]);
	}
	CHECK(g_ev[EV_BOUND] >= 1 && probe_read(VA4, NULL) < 0 && probe_read(VA4 + 4 * MIB, NULL) == 0 && g_cache_bytes <= cfg.revive_max,
	      "the cache bound did not evict the oldest range");
	/* pool pressure: with a large bound the cache fills the 64 MiB pool and must give pages back for new maps */
	cfg.revive_max = 1024 * MIB;
	for (int k = 0; k < 6; k++) {
		const uint32_t id                                  = op_map(VA5 + (uint64_t)k * 20 * MIB, 16 * MIB, 0);
		*(volatile uint8_t*)(VA5 + (uint64_t)k * 20 * MIB) = (uint8_t)k;
		op_unmap(id);
	}
	CHECK(g_ev[EV_POOL] >= 1, "a full pool did not evict cached ranges");
	CHECK(g_free_bytes + g_cache_bytes + g_live_bytes == g_bk_size, "pool pages were lost or counted twice");
	unmap_range(base, 256 * MIB);
	finalize();
	CHECK(g_cache_bytes == 0 && g_free_bytes == g_bk_size && g_nfree == 1, "the pool is not whole again after the final eviction");
	CHECK(probe_read(VA1, NULL) < 0 && probe_read(VA2, NULL) < 0 && probe_read(VA3, NULL) < 0 && probe_read(VA5, NULL) < 0,
	      "an unmapped address is still readable after the final eviction");
	CHECK(verify_final() == 0, "the final VMA layout differs from the model");
	printf("SELFTEST strategy=%s backing=%s view_map=%s gpu_va=%d cache_hits=%" PRIu64 " evict_bound=%" PRIu64 " evict_pool=%" PRIu64
	       " evict_overlap=%" PRIu64 " splits=%" PRIu64 " result=%s\n",
	       strat_name[cfg.strat], backing_name(), view_name(), cfg.gpu_va, g_revive_hits, g_ev[EV_BOUND],
	       g_ev[EV_POOL], g_ev[EV_OVERLAP], g_splits, fail == 0 ? "PASS" : "FAIL");
	fflush(stdout);
	gem_destroy();
	return fail == 0 ? 0 : 1;
#undef CHECK
#undef SC_TOTAL
}

static int selftest_one(void) {
	if (cfg.strat == S_REVIVE) {
		return selftest_revive();
	}
	const uint64_t K64  = 64 * KIB;
	const uint64_t base = cfg.va_base ? cfg.va_base : 0x80000000000ull;
	cfg.touch           = T_NONE;
	engine_init(base, base + 256 * MIB, 4 * cfg.block, 64);
	const uint64_t P = cfg.block - 2 * K64, PL = 4 * K64; /* crosses the boundary of blocks 0 and 1: two pieces */
	const uint64_t Q = 2 * cfg.block + K64, QL = 3 * K64; /* inside block 2, not at its start */
	const uint64_t VA1 = base + MIB, VA2 = base + 64 * MIB + K64, VA3 = base + 128 * MIB;
	int            fail = 0;
#define CHECK(cond, text) \
	do { \
		if (!(cond)) { \
			fail++; \
			fprintf(stderr, "  selftest %s/%s: FAIL: %s\n", strat_name[cfg.strat], view_name(), text); \
		} \
	} while (0)
	const uint32_t a = op_map(VA1, PL, P);
	fill(VA1, PL, 0x11);
	CHECK(backing_check(P, PL, 0x11), "the backing does not hold what was written through the first view");
	op_unmap(a);
	const int r_unmap = probe_read(VA1, NULL);
	flush_queue();
	const int      r_flush = probe_read(VA1, NULL);
	const uint32_t b       = op_map(VA2, PL, P);
	CHECK(check(VA2, PL, 0x11), "the same pool pages mapped at another address do not show the data");
	const uint32_t c = op_map(VA1, QL, Q); /* other pool pages at the first address, shorter than the old view */
	fill(VA1, QL, 0x22);
	CHECK(check(VA2, PL, 0x11), "writing the new view at the old address changed the other pool pages");
	CHECK(backing_check(Q, QL, 0x22) && backing_check(P, PL, 0x11), "the backing does not match after the remap");
	const int      r_tail = probe_read(VA1 + QL, NULL); /* the old view's tail past the new, shorter one */
	const uint32_t d      = op_map(VA3, PL, P);         /* an alias while the view at VA2 is live */
	*(volatile uint8_t*)(VA3 + 5) = 0x77;
	CHECK(*(volatile uint8_t*)(VA2 + 5) == 0x77, "two live views of the same pool pages do not share writes");
	*(volatile uint8_t*)(VA3 + 5) = pat(0x11, 5);
	op_unmap(b);
	CHECK(check(VA3, PL, 0x11), "the alias lost its data when the other view was unmapped");
	op_unmap(c);
	const uint32_t c2 = op_map(VA1, QL, Q); /* same address, same pool pages: no-placeholder's mprotect path */
	CHECK(check(VA1, QL, 0x22), "a view mapped again at the same address does not show its data");
	op_unmap(c2);
	op_unmap(d);
	/* an unmap of the middle of a mapping (a trace with U lines): the rest stays mapped with its data */
	const bool     strict_now = cfg.strat == S_BASELINE || cfg.strat == S_POPULATE || cfg.strat == S_NOPH || cfg.strat == S_VIEW_MOVE ||
	                            cfg.strat == S_AMMWIN;
	const uint64_t VA4 = base + 200 * MIB, R = 3 * cfg.block;
	op_map(VA4, PL, R);
	fill(VA4, K64, 0x41);
	fill(VA4 + 2 * K64, 2 * K64, 0x42);
	CHECK(unmap_range(VA4 + K64, K64) == 1 && g_splits == 2, "an unmap of the middle of a mapping did not cut it twice");
	CHECK(check(VA4, K64, 0x41) && check(VA4 + 2 * K64, 2 * K64, 0x42), "the rest of a mapping lost data when its middle was unmapped");
	if (strict_now) {
		CHECK(probe_read(VA4 + K64, NULL) < 0, "the unmapped middle of a mapping is still readable");
	}
	CHECK(unmap_range(VA4 - K64, PL + 2 * K64) == 2, "an unmap over two mappings did not unmap both");
	if (cfg.strat == S_AMMWIN) {
		/* What only this backend does: several ops in one call, a MAP over live pieces, one UNMAP over parts of two
		 * pieces and the never-mapped addresses between them. Pool ranges S and T get their contents first. */
		const uint64_t VA5 = base + 220 * MIB, S = cfg.block + 8 * K64, TT = 2 * cfg.block + 8 * K64;
		const uint32_t s0 = op_map(VA5, 4 * K64, S);
		fill(VA5, 4 * K64, 0x51);
		op_unmap(s0);
		const uint32_t t0 = op_map(VA5, 2 * K64, TT);
		fill(VA5, 2 * K64, 0x52);
		op_unmap(t0);
		CHECK(probe_read(VA5, NULL) < 0, "an unmapped address is readable before the batch test");
		const uint64_t calls0 = g_sc[SC_AMMWIN], splits0 = g_splits;
		cfg.aw_batch          = 64; /* from here the ops wait in the queue */
		op_map(VA5, 4 * K64, S);
		g_aw_implicit = 1; /* as the replay does for an M line of a trace with U lines */
		CHECK(unmap_range(VA5 + K64, 2 * K64) == 1, "a map over the middle of a mapping did not take that part out of the model");
		g_aw_implicit = 0;
		op_map(VA5 + K64, 2 * K64, TT);
		op_map(VA5 + 8 * K64, 2 * K64, TT); /* the same pool pages once more, elsewhere */
		CHECK(unmap_range(VA5 + 3 * K64, 6 * K64) == 2, "an unmap over the tail of one mapping and the head of another did not unmap two parts");
		CHECK(g_sc[SC_AMMWIN] == calls0 && g_aw_qn == 4, "the ops did not wait in the queue (3 MAPs and 1 UNMAP expected)");
		CHECK(probe_read(VA5, NULL) < 0, "a queued MAP was in place before its call");
		flush_queue();
		cfg.aw_batch = 1;
		CHECK(g_sc[SC_AMMWIN] == calls0 + 1 && g_aw_last_n == 4 && g_aw_last.ops_done == 4, "the queue did not go out as one call of 4 ops");
		CHECK(g_splits == splits0 + 3, "the model did not cut the mappings three times");
		CHECK(g_aw_last.pages_installed == 8 * (K64 >> PS), "the module did not report 8 x 64 KiB of PTEs installed");
		CHECK(check(VA5, K64, 0x51), "the head of the first piece lost its data when its middle was mapped over");
		CHECK(check(VA5 + K64, 2 * K64, 0x52), "the map over the middle of a live piece does not show the new pool pages");
		CHECK(check_from(VA5 + 9 * K64, K64, 0x52, K64), "the rest of the alias does not show its half of the pool range");
		CHECK(probe_read(VA5 + 3 * K64, NULL) < 0 && probe_read(VA5 + 4 * K64 - 1, NULL) < 0 && probe_read(VA5 + 8 * K64, NULL) < 0 &&
		          probe_read(VA5 + 6 * K64, NULL) < 0,
		      "an address inside the batched UNMAP is still readable");
		/* the three remaining parts stay live: the final check has something to look at */
	}
	finalize();
	CHECK(probe_read(VA1, NULL) < 0 && probe_read(VA1 + QL, NULL) < 0 && probe_read(VA2, NULL) < 0 && probe_read(VA3, NULL) < 0,
	      "an unmapped address is still readable after the final flush");
	CHECK(verify_final() == 0, "the final VMA layout differs from the model");
	const bool strict_flush = strict_now || cfg.strat == S_BATCH_MUNMAP;
	if (strict_now) {
		CHECK(r_unmap < 0 && r_tail < 0, "the strategy is strict but an unmapped address was readable");
	}
	if (strict_flush) {
		CHECK(r_flush < 0, "an unmapped address was readable after the flush");
	}
	if (cfg.strat == S_AMMWIN) {
		printf("SELFTEST strategy=ammwin backing=%s flush=%s read_after_unmap=%s read_old_tail=%s batch_calls=%" PRIu64 " splits=%" PRIu64
		       " result=%s\n",
		       backing_name(), aw_flush_name[cfg.aw_flush], r_unmap < 0 ? "fault" : "STALE", r_tail < 0 ? "fault" : "STALE", g_sc[SC_AMMWIN],
		       g_splits, fail == 0 ? "PASS" : "FAIL");
	} else
	printf("SELFTEST strategy=%s backing=%s view_map=%s gpu_va=%d read_after_unmap=%s read_after_flush=%s read_old_tail=%s "
	       "revives=%" PRIu64 " move_fallback=%" PRIu64 " zap_call=%s zap_refused=%" PRIu64 " result=%s\n",
	       strat_name[cfg.strat], backing_name(), view_name(), cfg.gpu_va,
	       r_unmap < 0 ? "fault" : "STALE", r_flush < 0 ? "fault" : "STALE", r_tail < 0 ? "fault" : "STALE", g_revives, g_move_fallback,
	       cfg.strat == S_BATCH_ZAP ? g_zap_how : "n/a", g_zap_refused, fail == 0 ? "PASS" : "FAIL");
	fflush(stdout);
	gem_destroy();
	return fail == 0 ? 0 : 1;
#undef CHECK
}

/* ------------------------------------------------------------------------------------------------------------
 * --probe: what this kernel allows on a view of the selected backing
 * ---------------------------------------------------------------------------------------------------------- */
static uint64_t vmas_in(uint64_t lo, uint64_t hi) {
	FILE* f = fopen("/proc/self/maps", "r");
	if (f == NULL) {
		return 0;
	}
	char*    line = NULL;
	size_t   cap  = 0;
	uint64_t n    = 0, s, e;
	while (getline(&line, &cap, f) > 0) {
		if (sscanf(line, "%" SCNx64 "-%" SCNx64, &s, &e) == 2 && e > lo && s < hi) {
			n++;
		}
	}
	free(line);
	fclose(f);
	return n;
}
static uint64_t touch_faults(uint64_t va, uint64_t len) {
	const uint64_t f0 = minflt(RUSAGE_THREAD);
	touch_range(va, len, T_ALL);
	return minflt(RUSAGE_THREAD) - f0;
}
static int run_probe(void) {
	const uint64_t base = cfg.va_base ? cfg.va_base : 0x80000000000ull;
	cfg.strat           = S_BASELINE;
	engine_init(base, base + 64 * MIB, 2 * cfg.block, 16);
	block_ready(0);
	block_ready(1);
	const int      fd = bk_fd();
	const uint64_t o0 = bk_off(0), L = MIB, K64 = 64 * KIB;
	const uint64_t A = base + 1 * MIB, B = base + 4 * MIB, C = base + 8 * MIB, D = base + 12 * MIB, E = base + 16 * MIB, F = base + 20 * MIB,
	               G = base + 24 * MIB;
	const int      rw = PROT_READ | PROT_WRITE;
	struct utsname un;
	uname(&un);
	printf("PROBE backing=%s kernel=%s\n", backing_name(), un.release);
#define REPORT(key, ok) printf("PROBE %s=%s\n", key, (ok) ? "ok" : errname(errno))
	void* p = mmap(NULL, cfg.block, rw, MAP_SHARED, fd, (off_t)o0);
	REPORT("mmap_whole_block", p != MAP_FAILED);
	if (p != MAP_FAILED) {
		munmap(p, cfg.block);
	}
	p = mmap((void*)A, K64, rw, MAP_SHARED | MAP_FIXED, fd, (off_t)(o0 + K64));
	REPORT("mmap_at_offset_inside_block", p != MAP_FAILED);
	p = mmap((void*)A, K64, rw, MAP_SHARED | MAP_FIXED, fd, (off_t)o0);
	REPORT("mmap_prefix_of_block", p != MAP_FAILED);
	mmap((void*)A, K64, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);

	uint8_t* whole = mmap(NULL, cfg.block, rw, MAP_SHARED, fd, (off_t)o0);
	if (whole == MAP_FAILED) {
		printf("PROBE stop=no CPU view of the block\n");
		gem_destroy();
		return 1;
	}
	p = mremap(whole + L, L, L, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)B);
	REPORT("mremap_piece_to_fixed_address", p == (void*)B);
	munmap(whole, L);
	munmap(whole + 2 * L, cfg.block - 2 * L);
	if (p != (void*)B) {
		gem_destroy();
		return 1;
	}
	uint64_t n = touch_faults(B, L);
	printf("PROBE first_touch_faults=%" PRIu64 " pages=%" PRIu64 " pages_per_fault=%.1f\n", n, L >> PS, n ? (double)(L >> PS) / (double)n : 0.0);
	printf("PROBE second_touch_faults=%" PRIu64 "\n", touch_faults(B, L));
	p = mremap((void*)B, L, L, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)C);
	REPORT("mremap_move_populated_view", p == (void*)C);
	mmap((void*)B, L, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (p == (void*)C) {
		printf("PROBE faults_after_move=%" PRIu64 " (0: the PTEs moved with the view)\n", touch_faults(C, L));
		int r = mprotect((void*)C, L, PROT_NONE);
		REPORT("mprotect_none", r == 0);
		if (r == 0) {
			printf("PROBE read_after_mprotect_none=%s\n", probe_read(C, NULL) < 0 ? "fault" : "readable");
			r = mprotect((void*)C, L, rw);
			REPORT("mprotect_back", r == 0);
			printf("PROBE faults_after_mprotect_roundtrip=%" PRIu64 " (0: the PTEs were kept)\n", touch_faults(C, L));
		}
		r = madvise((void*)C, L, MADV_DONTNEED);
		REPORT("madvise_dontneed", r == 0);
		if (r == 0) {
			printf("PROBE faults_after_dontneed=%" PRIu64 "\n", touch_faults(C, L));
		}
		struct iovec iov = {(void*)C, L};
		long         pr  = syscall(SYS_process_madvise, AMM_PIDFD_SELF_THREAD, &iov, 1, MADV_DONTNEED, 0u);
		REPORT("process_madvise_dontneed_pidfd_self", pr >= 0);
		const int pfd = (int)syscall(SYS_pidfd_open, getpid(), 0);
		pr            = pfd >= 0 ? syscall(SYS_process_madvise, pfd, &iov, 1, MADV_DONTNEED, 0u) : -1;
		REPORT("process_madvise_dontneed_pidfd_open", pr >= 0);
		r = madvise((void*)C, L, MADV_POPULATE_WRITE);
		REPORT("madvise_populate_write", r == 0);
		printf("PROBE faults_after_populate_write=%" PRIu64 "\n", touch_faults(C, L));
		p = mremap((void*)C, L, L, MREMAP_MAYMOVE | MREMAP_FIXED | MREMAP_DONTUNMAP, (void*)E);
		REPORT("mremap_dontunmap", p == (void*)E);
	}
	p = mmap((void*)D, L, rw, MAP_SHARED | MAP_FIXED | MAP_POPULATE, fd, (off_t)o0);
	REPORT("mmap_map_populate", p != MAP_FAILED);
	if (p != MAP_FAILED) {
		printf("PROBE faults_after_map_populate=%" PRIu64 " (0: MAP_POPULATE filled the view)\n", touch_faults(D, L));
	}
	/* two adjacent pieces placed one by one: do their VMAs merge, and does one mremap move both? */
	bool placed = true;
	for (int k = 0; k < 2 && placed; k++) {
		whole = mmap(NULL, cfg.block, rw, MAP_SHARED, fd, (off_t)o0);
		if (whole == MAP_FAILED) {
			placed = false;
			break;
		}
		const uint64_t in = (uint64_t)k * K64;
		placed            = mremap(whole + in, K64, K64, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)(F + in)) == (void*)(F + in);
		if (in != 0) {
			munmap(whole, in);
		}
		munmap(whole + in + K64, cfg.block - in - K64);
	}
	if (placed) {
		printf("PROBE adjacent_views_vmas=%" PRIu64 " (1: adjacent views merge into one VMA)\n", vmas_in(F, F + 2 * K64));
		p = mremap((void*)F, 2 * K64, 2 * K64, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)G);
		REPORT("mremap_two_adjacent_views_in_one_call", p == (void*)G);
	}
	if (cfg.backing == B_GEM && cfg.gpu_va) {
		printf("PROBE gem_va_timeline=%d gem_va_explicit_sync=%d prt_net=%d\n", g_syncobj != 0, g_va_explicit, g_prt_net);
		const uint64_t a0 = g_acc;
		int            r  = 0;
		for (int k = 0; k < 200 && r == 0; k++) {
			r = gem_va_op(AMM_VA_OP_REPLACE, g_bo[0].handle, A, 0, K64, AMM_VM_PAGE_READABLE | AMM_VM_PAGE_WRITEABLE | AMM_VM_PAGE_EXECUTABLE);
			if (r == 0) {
				r = g_va_explicit ? gem_va_op(AMM_VA_OP_REPLACE, 0, A, 0, K64, AMM_VM_PAGE_PRT) : gem_va_op(AMM_VA_OP_CLEAR, 0, A, 0, K64, 0);
			}
		}
		printf("PROBE gem_va_bind_unbind_pairs=%s mean_us_per_ioctl=%.2f\n", r == 0 ? "ok" : strerror(-r), (double)(g_acc - a0) / 400e3);
		gem_va_wait(g_va_point, 2000);
	}
#undef REPORT
	fflush(stdout);
	gem_destroy();
	return 0;
}

/* ------------------------------------------------------------------------------------------------------------
 * Command line
 * ---------------------------------------------------------------------------------------------------------- */
static void usage(void) {
	puts("ammbench: replay of GTA VI's direct-memory maps against one mapping strategy (see README.md)\n"
	     "\n"
	     "  --strategy NAME[,NAME..]|all  baseline lazy batch-zap batch-munmap-coalesce no-placeholder populate view-move revive;\n"
	     "                                ammwin (not part of 'all')\n"
	     "  --backing memfd|gem|ammwin|winmap  pool backing (default memfd); gem, winmap: --device PATH (default /dev/dri/renderD128)\n"
	     "                                ammwin: /dev/ammwin, one window VMA, the trace's maps and unmaps as ops of BATCH ioctls;\n"
	     "                                it is the strategy 'ammwin' (may also be named in --strategy next to the others)\n"
	     "  --ammwin-flush zap|ipi-op|ipi-batch|none  the module's TLB flush mode (default ipi-batch where the module offers it,\n"
	     "                                else zap; none needs the module parameter unsafe_noflush=1)\n"
	     "                                winmap: the strategy ammwin with the kernel's DRM_IOCTL_AMDGPU_BC250_WINMAP (patch 0044)\n"
	     "                                as device: 16 MiB GTT always-valid buffers as Kyty's, one window over the guest window,\n"
	     "                                one BATCH per B line; CPU and GPU side (compare --backing gem --gpu-va)\n"
	     "  --winmap-skip-gpu             winmap: CPU side only (SKIP_GPU; compare --backing gem); --gpu-va-wait: wait for each\n"
	     "                                BATCH's page-table update; --prealloc: create and pin every buffer up front\n"
	     "  --batch K                     ammwin, winmap, trace without B lines: one BATCH call per K ops (default 1; with B lines: per B)\n"
	     "  --ammwin-mock                 ammwin without the module: its ioctl emulated by mmap calls, to test this tool only\n"
	     "  --prealloc                    gem: create every block up front instead of at first use\n"
	     "  --gpu-va                      gem: also bind/unbind each piece in the fd's own GPU VM (GEM_VA)\n"
	     "  --gpu-va-wait                 gem: wait for each map's page-table update (Kyty with KYTY_NATIVE_GPU_VA_DEFER=0)\n"
	     "  --view-map auto|direct|kyty|prefix  how a fresh view is made (auto: memfd direct, gem kyty)\n"
	     "  --trace PATH                  default /dev/shm/gta-drive-maps.txt; --pool-base HEX --pool-size HEX --block-mib N\n"
	     "                                lines (hex): 'va size dmem' or 'M va size dmem' map, 'U va size' unmap, 'B n' end of a\n"
	     "                                command buffer, each with an optional last column t_us; '#' comment. With U lines no\n"
	     "                                unmaps are synthesized; with B lines the batch strategies flush there (not --cmdbuf);\n"
	     "                                '# pool BASE SIZE' lines set the pool unless --pool-base/--pool-size are given\n"
	     "  --pace trace [--speed X]      replay at the trace's timestamps, X times as fast (default 1); --pace none: flat out\n"
	     "  --revive-max-mib N            revive: bound of the soft-free cache (default 1536)\n"
	     "  --limit N  --repeat N  --rate MAPS_PER_S (default: as fast as possible)\n"
	     "  --threads N                   spinner threads (default 15, at most CPUs - 1 when pinned); --no-pin\n"
	     "  --touch none|first|all        touch each new view (default all); --toucher mapper|spinner (default spinner)\n"
	     "  --touch-op write|read         how a page is touched (default write: the page is dirty afterwards)\n"
	     "  --runs N                      every strategy N times, in rounds; the table shows medians (default 1); --quiet\n"
	     "  --evict-ahead N               when less than --evict-free-mib X (default 256) of the pool is free, unmap the N oldest\n"
	     "  --cmdbuf R                    a command buffer ends every R trace records (default 8, 0: never)\n"
	     "  --flush-every K               batch strategies flush at K queued unmaps at the latest (default 64)\n"
	     "  --zap-on-map over|flush       batch-zap: map straight over a queued range, or zap it first (default over)\n"
	     "  --zap-call auto|pmadvise|madvise  batch-zap: process_madvise or one madvise per range\n"
	     "  --span-gap-kib N              batch-munmap-coalesce: also merge across gaps up to N KiB that hold nothing live\n"
	     "  --stale-max N                 bound of kept views (lazy, batch-zap, no-placeholder), default 4096\n"
	     "  --park-guard                  view-move: keep a PROT_NONE mapping in the parking slot of a view that is out\n"
	     "  --assume-no-merge             view-move: move piece by piece as if adjacent VMAs never merged (GEM behaviour)\n"
	     "  --calib-ms N                  spinner calibration with the mapper idle (default 1000)\n"
	     "  --vma-sample N                count VMAs every N maps (default: 8 times per run); --no-verify\n"
	     "  --selftest                    aliasing and final-state checks for every strategy and view-map (winmap: skipped where\n"
	     "                                --device has no such ioctl)\n"
	     "  --probe                       what the kernel allows on a view of this backing (madvise, mprotect, mremap ..)\n");
}

static uint64_t parse_u64(const char* s) { return strtoull(s, NULL, 0); }
static int      find_name(const char* s, const char* const* names, int n) {
	for (int i = 0; i < n; i++) {
		if (strcmp(s, names[i]) == 0) {
			return i;
		}
	}
	return -1;
}
/* value of key=... in a RESULT line, or "" */
static const char* kv(const char* line, const char* key, char* buf, size_t cap) {
	char pat_[64];
	snprintf(pat_, sizeof(pat_), " %s=", key);
	const char* p = strstr(line, pat_);
	buf[0]        = 0;
	if (p != NULL) {
		p += strlen(pat_);
		size_t i = 0;
		while (p[i] != 0 && p[i] != ' ' && p[i] != '\n' && i + 1 < cap) {
			buf[i] = p[i];
			i++;
		}
		buf[i] = 0;
	}
	return buf;
}

int main(int argc, char** argv) {
	int  strategies[S_COUNT * 4], nstrat = 0;
	bool selftest = false, probe = false, aw_opt = false;
	for (int i = 1; i < argc; i++) {
		const char* a = argv[i];
#define VAL() (i + 1 < argc ? argv[++i] : (die("%s needs a value", a), ""))
		if (!strcmp(a, "--strategy")) {
			char* list = strdup(VAL());
			for (char* t = strtok(list, ","); t != NULL; t = strtok(NULL, ",")) {
				if (!strcmp(t, "all")) {
					for (int s = 0; s < S_CLASSIC; s++) { /* ammwin only when named */
						strategies[nstrat++] = s;
					}
				} else {
					const int s = find_name(t, strat_name, S_COUNT);
					if (s < 0) {
						die("unknown strategy '%s'", t);
					}
					if (nstrat < (int)(sizeof(strategies) / sizeof(strategies[0]))) {
						strategies[nstrat++] = s;
					}
				}
			}
			free(list);
		} else if (!strcmp(a, "--backing")) {
			const char* v = VAL();
			cfg.aw_winmap = !strcmp(v, "winmap"); /* the ammwin strategy with the kernel's window map as its device */
			cfg.backing   = !strcmp(v, "gem") ? B_GEM : !strcmp(v, "memfd") ? B_MEMFD : !strcmp(v, "ammwin") || cfg.aw_winmap ? B_AMMWIN
			                                                                                                     : (die("unknown backing '%s'", v), 0);
		} else if (!strcmp(a, "--winmap-skip-gpu")) {
			cfg.wm_skip_gpu = 1;
		} else if (!strcmp(a, "--ammwin-flush")) {
			const char* v = VAL();
			cfg.aw_flush  = find_name(v, aw_flush_name, 4);
			aw_opt        = true;
			if (cfg.aw_flush < 0) {
				die("--ammwin-flush takes zap, ipi-op, ipi-batch or none");
			}
		} else if (!strcmp(a, "--batch")) {
			cfg.aw_batch = atoi(VAL());
			aw_opt       = true;
		} else if (!strcmp(a, "--ammwin-mock")) {
			cfg.aw_mock = 1;
			aw_opt      = true;
		} else if (!strcmp(a, "--device")) {
			cfg.device = VAL();
		} else if (!strcmp(a, "--prealloc")) {
			cfg.prealloc = 1;
		} else if (!strcmp(a, "--gpu-va")) {
			cfg.gpu_va = 1;
		} else if (!strcmp(a, "--gpu-va-wait")) {
			cfg.gpu_va = cfg.gpu_va_wait = 1;
		} else if (!strcmp(a, "--view-map")) {
			const char* v = VAL();
			cfg.viewmap   = find_name(v, viewmap_name, 4);
			if (cfg.viewmap < 0) {
				die("unknown view-map '%s'", v);
			}
		} else if (!strcmp(a, "--trace")) {
			cfg.trace = VAL();
		} else if (!strcmp(a, "--pace")) {
			const char* v = VAL();
			if (!strcmp(v, "trace")) {
				cfg.pace_trace = 1;
			} else if (!strcmp(v, "none")) {
				cfg.pace_trace = 0;
			} else {
				die("--pace takes trace or none");
			}
		} else if (!strcmp(a, "--speed")) {
			cfg.speed = atof(VAL());
		} else if (!strcmp(a, "--pool-base")) {
			cfg.pool_given = 1;
			cfg.pool_base = parse_u64(VAL());
		} else if (!strcmp(a, "--pool-size")) {
			cfg.pool_given = 1;
			cfg.pool_size = parse_u64(VAL());
		} else if (!strcmp(a, "--block-mib")) {
			cfg.block = parse_u64(VAL()) * MIB;
		} else if (!strcmp(a, "--va-base")) {
			cfg.va_base = parse_u64(VAL());
		} else if (!strcmp(a, "--limit")) {
			cfg.limit = atol(VAL());
		} else if (!strcmp(a, "--repeat")) {
			cfg.repeat = atoi(VAL());
		} else if (!strcmp(a, "--rate")) {
			cfg.rate = atof(VAL());
		} else if (!strcmp(a, "--threads")) {
			cfg.threads = atoi(VAL());
		} else if (!strcmp(a, "--no-pin")) {
			cfg.pin = 0;
		} else if (!strcmp(a, "--touch")) {
			const char* v = VAL();
			cfg.touch     = find_name(v, touch_name, 3);
			if (cfg.touch < 0) {
				die("unknown touch mode '%s'", v);
			}
		} else if (!strcmp(a, "--toucher")) {
			const char* v       = VAL();
			cfg.toucher_spinner = !strcmp(v, "spinner") ? 1 : !strcmp(v, "mapper") ? 0 : (die("unknown toucher '%s'", v), 0);
		} else if (!strcmp(a, "--touch-op")) {
			const char* v  = VAL();
			cfg.touch_read = !strcmp(v, "read") ? 1 : !strcmp(v, "write") ? 0 : (die("unknown touch-op '%s'", v), 0);
		} else if (!strcmp(a, "--runs")) {
			cfg.runs = atoi(VAL());
		} else if (!strcmp(a, "--quiet")) {
			cfg.quiet = 1;
		} else if (!strcmp(a, "--evict-ahead")) {
			cfg.evict_ahead = atoi(VAL());
		} else if (!strcmp(a, "--evict-free-mib")) {
			cfg.evict_free = parse_u64(VAL()) * MIB;
		} else if (!strcmp(a, "--cmdbuf")) {
			cfg.cmdbuf = atoi(VAL());
		} else if (!strcmp(a, "--flush-every")) {
			cfg.flush_every = atoi(VAL());
		} else if (!strcmp(a, "--zap-on-map")) {
			const char* v        = VAL();
			cfg.zap_on_map_flush = !strcmp(v, "flush") ? 1 : !strcmp(v, "over") ? 0 : (die("unknown zap-on-map '%s'", v), 0);
		} else if (!strcmp(a, "--zap-call")) {
			const char* v = VAL();
			cfg.zap_call  = !strcmp(v, "auto") ? ZC_AUTO : !strcmp(v, "pmadvise") ? ZC_PMADVISE : !strcmp(v, "madvise") ? ZC_MADVISE
			                                                                                   : (die("unknown zap-call '%s'", v), 0);
		} else if (!strcmp(a, "--span-gap-kib")) {
			cfg.span_gap = parse_u64(VAL()) * KIB;
		} else if (!strcmp(a, "--stale-max")) {
			cfg.stale_max = atoi(VAL());
		} else if (!strcmp(a, "--revive-max-mib")) {
			cfg.revive_max = parse_u64(VAL()) * MIB;
		} else if (!strcmp(a, "--park-guard")) {
			cfg.park_guard = 1;
		} else if (!strcmp(a, "--assume-no-merge")) {
			cfg.no_merge = 1;
		} else if (!strcmp(a, "--calib-ms")) {
			cfg.calib_ms = atoi(VAL());
		} else if (!strcmp(a, "--vma-sample")) {
			cfg.vma_sample = atol(VAL());
		} else if (!strcmp(a, "--max-window-gib")) {
			cfg.max_window_gib = atoi(VAL());
		} else if (!strcmp(a, "--no-verify")) {
			cfg.verify = 0;
		} else if (!strcmp(a, "--selftest")) {
			selftest = true;
		} else if (!strcmp(a, "--probe")) {
			probe = true;
		} else if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
			usage();
			return 0;
		} else {
			usage();
			die("unknown option '%s'", a);
		}
#undef VAL
	}
	if (cfg.block < 2 * MIB || (cfg.block & (cfg.block - 1)) != 0) {
		die("--block-mib must be a power of two, at least 2");
	}
	{ /* ammwin: a strategy with its own backing */
		bool aw = cfg.backing == B_AMMWIN;
		for (int k = 0; k < nstrat; k++) {
			if (cfg.backing == B_AMMWIN && strategies[k] != S_AMMWIN) {
				die("--backing %s is the strategy 'ammwin' itself; '%s' maps views of a memfd or of GEM buffers and does not apply to it. "
				    "Leave --strategy out, or name ammwin among the strategies of a memfd or gem run to compare them",
				    backing_name(), strat_name[strategies[k]]);
			}
			aw = aw || strategies[k] == S_AMMWIN;
		}
		if (cfg.wm_skip_gpu && !cfg.aw_winmap) {
			die("--winmap-skip-gpu needs --backing winmap");
		}
		if (cfg.aw_winmap) {
			if (cfg.aw_mock || cfg.aw_flush >= 0) {
				die("--ammwin-mock and --ammwin-flush do not apply to --backing winmap: the kernel flushes once per call");
			}
			if (cfg.wm_skip_gpu && (cfg.gpu_va || cfg.gpu_va_wait)) {
				die("--winmap-skip-gpu leaves the GPU side out; --gpu-va and --gpu-va-wait want it");
			}
			cfg.gpu_va = 0; /* the GPU side is in the BATCH itself (wm_gpu), not in separate GEM_VA calls */
		}
		if (aw && !cfg.aw_winmap && (cfg.gpu_va || cfg.prealloc)) {
			die("ammwin: --gpu-va, --gpu-va-wait and --prealloc are not possible: an ammwin piece has no buffer object that a GPU VM could "
			    "bind. The GPU half belongs to the amdgpu stage of this work");
		}
		if (cfg.backing == B_AMMWIN) {
			if (cfg.viewmap != VM_AUTO) {
				die("--view-map does not apply to --backing %s: there are no views, only ops", backing_name());
			}
			if (probe) {
				die("--probe looks at views of a memfd or GEM backing; it has nothing to ask of ammwin");
			}
			nstrat               = 0;
			strategies[nstrat++] = S_AMMWIN;
		} else if (aw_opt && !aw && !selftest) {
			die("--ammwin-flush, --batch and --ammwin-mock need --backing ammwin or the strategy ammwin");
		}
		if (cfg.aw_batch < 1 || cfg.aw_batch > 4096) {
			die("--batch takes 1 to 4096 ops per call");
		}
	}
	if (cfg.backing != B_GEM && cfg.backing != B_AMMWIN && (cfg.gpu_va || cfg.prealloc)) {
		die("--gpu-va and --prealloc need --backing gem");
	}
	if (cfg.threads < 0 || cfg.threads > 255 || cfg.repeat < 1 || cfg.flush_every < 1 || cfg.stale_max < 1 || cfg.cmdbuf < 0 ||
	    cfg.runs < 1 || cfg.runs > 64) {
		die("a numeric option is out of range");
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	if (probe) {
		return run_probe();
	}
	if (selftest) {
		/* every strategy with every view-map this backing can do, each in its own process */
		int        failed = 0, ran = 0;
		const int  modes_memfd[] = {VM_DIRECT, VM_KYTY, VM_PREFIX}, modes_gem[] = {VM_KYTY, VM_PREFIX};
		const int* modes  = cfg.backing == B_GEM ? modes_gem : modes_memfd;
		const int  nmodes = cfg.backing == B_GEM ? 2 : 3;
		for (int s = 0; s < S_CLASSIC && cfg.backing != B_AMMWIN; s++) {
			for (int k = 0; k < nmodes; k++) {
				fflush(stdout);
				const pid_t pid = fork();
				if (pid < 0) {
					die("fork failed: %s", strerror(errno));
				}
				if (pid == 0) {
					cfg.strat   = s;
					cfg.viewmap = modes[k];
					_exit(selftest_one());
				}
				int st = 0;
				waitpid(pid, &st, 0);
				ran++;
				if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
					failed++;
					if (!WIFEXITED(st)) {
						printf("SELFTEST strategy=%s view_map=%s result=CRASH signal=%d\n", strat_name[s], viewmap_name[modes[k]],
						       WIFSIGNALED(st) ? WTERMSIG(st) : 0);
					}
				}
			}
		}
		printf("SELFTEST total=%d failed=%d\n", ran, failed);
		/* The ammwin strategy: always against the emulation (the tool's own logic), and against /dev/ammwin in every
		 * flush mode it offers when the module is loaded. Without the module that part is skipped, not failed. */
		{
			int                modes[4], nm = 0, skipped = 0, aw_ran = 0, aw_failed = 0;
			struct amm_aw_info info;
			memset(&info, 0, sizeof(info));
			const int fd = open("/dev/ammwin", O_RDWR | O_CLOEXEC);
			if (fd < 0) {
				printf("SELFTEST strategy=ammwin backing=ammwin result=SKIP reason=\"/dev/ammwin: %s%s\"\n", strerror(errno),
				       errno == ENOENT ? " (module not loaded)" : errno == EACCES ? " (sudo chmod 666 /dev/ammwin)" : "");
				skipped = 1;
			} else if (ioctl(fd, AMM_AW_IOC_INFO, &info) != 0 || info.version != AMM_AW_VERSION) {
				printf("SELFTEST strategy=ammwin backing=ammwin result=FAIL reason=\"AMMWIN_IOC_INFO: %s, uapi version %u\"\n", strerror(errno), info.version);
				aw_ran++;
				aw_failed++;
			} else {
				modes[nm++] = AMM_AW_FLUSH_ZAP;
				if (info.caps & AMM_AW_CAP_IPI_FLUSH) {
					modes[nm++] = AMM_AW_FLUSH_IPI_OP;
					modes[nm++] = AMM_AW_FLUSH_IPI_BATCH;
				} /* not "none": this thread's own TLB would still reach an unmapped page */
			}
			if (fd >= 0) {
				close(fd);
			}
			for (int k = -1; k < nm; k++) { /* -1: the emulation */
				fflush(stdout);
				const pid_t pid = fork();
				if (pid < 0) {
					die("fork failed: %s", strerror(errno));
				}
				if (pid == 0) {
					cfg.strat     = S_AMMWIN;
					cfg.backing   = B_AMMWIN;
					cfg.aw_winmap = 0; /* the module or its emulation, also in a --backing winmap invocation */
					cfg.viewmap   = VM_AUTO;
					cfg.aw_batch  = 1;
					cfg.aw_mock   = k < 0;
					cfg.aw_flush = k < 0 ? AMM_AW_FLUSH_ZAP : modes[k];
					_exit(selftest_one());
				}
				int st = 0;
				waitpid(pid, &st, 0);
				aw_ran++;
				if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
					aw_failed++;
					if (!WIFEXITED(st)) {
						printf("SELFTEST strategy=ammwin backing=%s flush=%s result=CRASH signal=%d\n", k < 0 ? "ammwin-mock" : "ammwin",
						       aw_flush_name[k < 0 ? 0 : modes[k]], WIFSIGNALED(st) ? WTERMSIG(st) : 0);
					}
				}
			}
			printf("SELFTEST ammwin total=%d failed=%d device=%s\n", aw_ran, aw_failed,
			       skipped ? "skipped (only the emulation of its ioctl ran, backing=ammwin-mock)" : "tested");
			failed += aw_failed;
		}
		/* The ammwin strategy over the kernel's window map (--backing winmap), with its GPU side and without, on
		 * --device. Skipped, not failed, where there is no amdgpu node, no such ioctl (a kernel without patch 0044)
		 * or the map is switched off (amdgpu.bc250_winmap=0). */
		{
			int                 wm_ran = 0, wm_failed = 0, fatal = 0;
			struct amm_wm_query q;
			const char*         why = NULL;
			char                name[32] = {0}, buf[200];
			const int           fd = open(cfg.device, O_RDWR | O_CLOEXEC);
			if (fd < 0) {
				snprintf(buf, sizeof(buf), "%s: %s", cfg.device, strerror(errno));
				why = buf;
			} else {
				struct amm_drm_version v;
				memset(&v, 0, sizeof(v));
				v.name     = name;
				v.name_len = sizeof(name) - 1;
				if (ioctl(fd, AMM_IOCTL_VERSION, &v) != 0 || strcmp(name, "amdgpu") != 0) {
					snprintf(buf, sizeof(buf), "%s is not an amdgpu node (driver '%s')", cfg.device, name);
					why = buf;
				} else {
					why = wm_probe(fd, &q, &fatal);
				}
				close(fd);
			}
			if (why != NULL) {
				printf("SELFTEST strategy=ammwin backing=winmap result=%s reason=\"%s\"\n", fatal ? "FAIL" : "SKIP", why);
				wm_ran += fatal;
				wm_failed += fatal;
			} else {
				for (int k = 0; k < 2; k++) { /* 0: with the GPU side, 1: --winmap-skip-gpu */
					fflush(stdout);
					const pid_t pid = fork();
					if (pid < 0) {
						die("fork failed: %s", strerror(errno));
					}
					if (pid == 0) {
						cfg.strat       = S_AMMWIN;
						cfg.backing     = B_AMMWIN;
						cfg.aw_winmap   = 1;
						cfg.wm_skip_gpu = k;
						cfg.aw_mock     = 0;
						cfg.viewmap     = VM_AUTO;
						cfg.aw_batch    = 1;
						cfg.gpu_va      = 0;
						cfg.gpu_va_wait = 0;
						cfg.prealloc    = 0;
						_exit(selftest_one());
					}
					int st = 0;
					waitpid(pid, &st, 0);
					wm_ran++;
					if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
						wm_failed++;
						if (!WIFEXITED(st)) {
							printf("SELFTEST strategy=ammwin backing=%s result=CRASH signal=%d\n", k ? "winmap-skip-gpu" : "winmap",
							       WIFSIGNALED(st) ? WTERMSIG(st) : 0);
						}
					}
				}
			}
			printf("SELFTEST winmap total=%d failed=%d device=%s\n", wm_ran, wm_failed, why == NULL ? "tested" : fatal ? "refused" : "skipped");
			failed += wm_failed;
		}
		return failed ? 1 : 0;
	}

	if (nstrat == 0) {
		strategies[nstrat++] = S_BASELINE;
	}
	load_trace();
	printf("ammbench: %zu maps from %s (%" PRIu64 " lines outside the pool left out), %" PRIu64 " MiB mapped in total, guest window "
	       "[0x%" PRIx64 ", 0x%" PRIx64 "), pool %" PRIu64 " MiB in %" PRIu64 " MiB blocks\n",
	       g_nmaprec, cfg.trace, g_outside, g_trace_bytes / MIB, g_trace_lo, g_trace_hi, cfg.pool_size / MIB, cfg.block / MIB);
	if (g_pool_lines > 0) {
		printf("ammbench: %d pool lines in the trace: pool [0x%" PRIx64 ", +%" PRIu64 " MiB)%s\n", g_pool_lines, cfg.pool_base,
		       cfg.pool_size / MIB, cfg.pool_given ? " NOT used (--pool-base/--pool-size given)" : "");
	}
	if (g_ts_first != UINT64_MAX) {
		printf("ammbench: timestamps: %.3f s recorded, %" PRIu64 " lines without one%s\n", (double)(g_ts_last - g_ts_first) / 1e6, g_ts_missing,
		       cfg.pace_trace ? "" : " (replayed flat out; --pace trace follows them)");
	}
	if (cfg.pace_trace && (g_ts_first == UINT64_MAX || g_ts_missing != 0)) {
		die("--pace trace: %" PRIu64 " lines of %s have no timestamp column", g_ts_missing, cfg.trace);
	}
	if (cfg.pace_trace && (cfg.rate > 0 || !(cfg.speed > 0))) {
		die("--pace trace: not together with --rate, and --speed must be above 0");
	}
	if (g_has_batch) {
		printf("ammbench: the trace has command-buffer ends (B lines): batch flushes follow them, --cmdbuf is not used\n");
	}
	if (g_explicit) {
		printf("ammbench: the trace has its own unmaps (U lines; %" PRIu64 " outside the window left out): none are synthesized%s\n",
		       g_trace_u_outside, cfg.evict_ahead > 0 ? "; --evict-ahead is ignored" : "");
	}
	for (int k = 0; k < nstrat; k++) {
		if (strategies[k] == S_REVIVE && !g_explicit) {
			printf("ammbench: WARNING: revive with a map-only trace: the unmaps are synthesized right before the map that overlaps them, so the "
			       "cache hit rate says nothing about the game. The run tests the mechanics; use a trace with U lines for the rate.\n");
			break;
		}
	}
	if (nstrat == 1 && cfg.runs == 1) {
		cfg.strat = strategies[0];
		return run_replay(-1);
	}
	/* several strategies or runs: each replay in its own process, in rounds, then one table of medians */
	const int nres   = nstrat * cfg.runs;
	char (*results)[8192] = xcalloc((size_t)nres, 8192);
	int failed = 0;
	for (int run = 0; run < cfg.runs; run++) {
		for (int k = 0; k < nstrat; k++) {
			char* out = results[k * cfg.runs + run];
			int   fds[2];
			if (pipe(fds) != 0) {
				die("pipe failed: %s", strerror(errno));
			}
			fflush(stdout);
			const pid_t pid = fork();
			if (pid < 0) {
				die("fork failed: %s", strerror(errno));
			}
			if (pid == 0) {
				close(fds[0]);
				cfg.strat    = strategies[k];
				const int rc = run_replay(fds[1]);
				fflush(stdout);
				_exit(rc);
			}
			close(fds[1]);
			size_t  got = 0;
			ssize_t r;
			while ((r = read(fds[0], out + got, 8191 - got)) > 0) {
				got += (size_t)r;
			}
			out[got] = 0;
			close(fds[0]);
			int st = 0;
			waitpid(pid, &st, 0);
			if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
				failed++;
				printf("ammbench: strategy %s did not finish cleanly (%s %d)\n", strat_name[strategies[k]],
				       WIFSIGNALED(st) ? "signal" : "exit status", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
			}
		}
	}
	static const struct {
		const char *key, *h1, *h2;
		int         width, prec;
	} cols[] = {{"wall_s", "wall_s", "", 7, 3},          {"map_us_mean", "map_us", "mean", 7, 2},  {"map_us_med", "map_us", "median", 7, 2},
	            {"map_us_p99", "map_us", "p99", 8, 2},   {"unmap_us_mean", "unmap", "mean", 7, 2}, {"unmap_us_med", "unmap", "median", 7, 2},
	            {"unmap_us_p99", "unmap", "p99", 8, 2},  {"flush_us_mean", "flush", "mean", 7, 2}, {"sys_us_per_map", "sys_us", "/map", 7, 2},
	            {"sc_per_map", "sysc", "/map", 5, 2},    {"tlb_per_s", "tlb", "/s", 7, 0},         {"tlb_per_map", "tlb", "/map", 6, 2},
	            {"cal_per_map", "cal", "/map", 6, 2},
	            {"minflt", "faults", "", 8, 0},          {"touch_us_mean", "touch", "us", 7, 1},   {"spin_rel", "spin", "rel", 7, 4},
	            {"peak_mapped_mib", "peak", "MiB", 6, 0}, {"vma_peak", "VMAs", "peak", 6, 0}};
	const int ncols = (int)(sizeof(cols) / sizeof(cols[0]));
	printf("\n%s%d run%s per strategy%s\n", cfg.runs > 1 ? "medians of " : "", cfg.runs, cfg.runs > 1 ? "s" : "",
	       cfg.runs > 1 ? "; [min..max] of sys_us/map, tlb/map and spin_rel below each row" : "");
	for (int h = 0; h < 2; h++) {
		printf("%-22s", h == 0 ? "strategy" : "");
		for (int c = 0; c < ncols; c++) {
			printf(" %*s", cols[c].width, h == 0 ? cols[c].h1 : cols[c].h2);
		}
		printf(" %5s\n", h == 0 ? "final" : "");
	}
	for (int k = 0; k < nstrat; k++) {
		double vals[64];
		char   b[64];
		int    have = 0, bad = 0;
		for (int run = 0; run < cfg.runs; run++) {
			const char* L = results[k * cfg.runs + run];
			if (L[0] != 0) {
				have++;
				bad += strcmp(kv(L, "verify", b, sizeof(b)), "FAIL") == 0;
			}
		}
		printf("%-22s", strat_name[strategies[k]]);
		if (have == 0) {
			printf(" (no result)\n");
			continue;
		}
		double spread[3][2] = {{0, 0}, {0, 0}, {0, 0}};
		for (int c = 0; c < ncols; c++) {
			int n = 0;
			for (int run = 0; run < cfg.runs; run++) {
				const char* L = results[k * cfg.runs + run];
				if (L[0] != 0) {
					vals[n++] = atof(kv(L, cols[c].key, b, sizeof(b)));
				}
			}
			for (int x = 1; x < n; x++) { /* insertion sort */
				const double v = vals[x];
				int          y = x - 1;
				for (; y >= 0 && vals[y] > v; y--) {
					vals[y + 1] = vals[y];
				}
				vals[y + 1] = v;
			}
			printf(" %*.*f", cols[c].width, cols[c].prec, (n & 1) ? vals[n / 2] : (vals[n / 2 - 1] + vals[n / 2]) / 2);
			const int sp = !strcmp(cols[c].key, "sys_us_per_map") ? 0 : !strcmp(cols[c].key, "tlb_per_map") ? 1 : !strcmp(cols[c].key, "spin_rel") ? 2 : -1;
			if (sp >= 0) {
				spread[sp][0] = vals[0];
				spread[sp][1] = vals[n - 1];
			}
		}
		printf(" %5s\n", bad ? "FAIL" : "ok");
		if (cfg.runs > 1) {
			printf("%-22s  sys_us/map [%.2f..%.2f]  tlb/map [%.2f..%.2f]  spin_rel [%.4f..%.4f]  (%d runs)\n", "", spread[0][0], spread[0][1],
			       spread[1][0], spread[1][1], spread[2][0], spread[2][1], have);
		}
	}
	printf("\nmap_us, unmap, flush: time inside the mapping syscalls of one map, one unmap, one batch flush, in us.\n"
	       "sys_us/map: all of that per trace map. sysc/map: mapping syscalls per trace map. tlb: TLB shootdown interrupts of the whole machine\n"
	       "(one flush counts once per CPU it reaches). cal: function-call interrupts (the kernel's shootdowns and the ammwin module's own\n"
	       "flush rounds both arrive as these; compare ammwin's ipi modes with the others by this column). ammwin: map_us and unmap are each\n"
	       "op's equal share of its BATCH call, flush is one call. faults: minor faults of the process. touch us: mean time of one touch of a new view.\n"
	       "spin rel: spinner iterations per second relative to the calibration with the mapper idle. final: the VMA layout matched the model.\n");
	return failed ? 1 : 0;
}
