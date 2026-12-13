/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * ammwin - uapi of the "one VMA window + batched piece map/unmap" measurement prototype.
 *
 * Per open file of /dev/ammwin: one pool of pages and one window.
 *
 *   fd = open("/dev/ammwin", O_RDWR | O_CLOEXEC)
 *   ioctl(fd, AMMWIN_IOC_POOL_CREATE, &(struct ammwin_pool_create){ .size = N })
 *   mmap(fixed_addr, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0)   -> the window (one VMA)
 *   ioctl(fd, AMMWIN_IOC_BATCH, &(struct ammwin_batch){ .ops = (uintptr_t)ops, .nr_ops = n, .flags = AMMWIN_FLUSH_* })
 *
 * A touch of a window address with no piece mapped (or a write to a read-only piece) raises SIGSEGV.
 * All addresses, lengths and pool offsets are multiples of 4096.
 */
#ifndef AMMWIN_UAPI_H
#define AMMWIN_UAPI_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define AMMWIN_UAPI_VERSION 1

#define AMMWIN_BLOCK_SIZE (16ull << 20) /* pool pages are allocated in blocks of this size at first use */
#define AMMWIN_MAX_POOL   (8ull << 30)
#define AMMWIN_MAX_WINDOW (32ull << 30)
#define AMMWIN_MAX_OPS    4096u

/* ammwin_op.op */
#define AMMWIN_OP_MAP   1u
#define AMMWIN_OP_UNMAP 2u

/* ammwin_op.prot (MAP only). NONE is the same as UNMAP: the single VMA keeps no per-piece state. */
#define AMMWIN_PROT_NONE 0u
#define AMMWIN_PROT_RO   1u
#define AMMWIN_PROT_RW   3u

/*
 * ammwin_batch.flags, bits 0..1: how cleared or replaced PTEs are flushed from the other CPUs' TLBs.
 *
 * ZAP        The kernel's own path: zap_special_vma_range() per range (its mmu_gather issues one flush per
 *            range that had PTEs). A MAP over existing PTEs zaps the range first. Correct on any CPU.
 * IPI_OP     Cost approximation: PTEs are cleared/replaced by the module, then one IPI round to
 *            mm_cpumask(mm) after each op that cleared or replaced something.
 * IPI_BATCH  Cost approximation: as IPI_OP, but one IPI round for the whole call.
 * NONE       No flush at all (lower bound; only with the module parameter unsafe_noflush=1). Other threads
 *            keep reading/writing unmapped pieces until their TLB entries go away.
 *
 * The IPI modes are refused (EOPNOTSUPP) on CPUs with PCID or under Xen PV; see AMMWIN_CAP_IPI_FLUSH.
 */
#define AMMWIN_FLUSH_ZAP       0u
#define AMMWIN_FLUSH_IPI_OP    1u
#define AMMWIN_FLUSH_IPI_BATCH 2u
#define AMMWIN_FLUSH_NONE      3u
#define AMMWIN_FLUSH_MASK      3u

struct ammwin_pool_create {
	__u64 size;  /* bytes, multiple of 4096, 1 page .. AMMWIN_MAX_POOL; once per file */
	__u64 flags; /* 0 */
};

struct ammwin_op {
	__u64 va;          /* inside the window */
	__u64 len;         /* > 0 */
	__u64 pool_offset; /* MAP: offset into the pool; ignored for UNMAP and PROT_NONE */
	__u32 op;          /* AMMWIN_OP_* */
	__u32 prot;        /* AMMWIN_PROT_* (MAP); 0 for UNMAP */
};

struct ammwin_batch {
	/* in */
	__u64 ops;    /* pointer to struct ammwin_op[nr_ops] */
	__u32 nr_ops; /* 1 .. AMMWIN_MAX_OPS */
	__u32 flags;  /* AMMWIN_FLUSH_* */
	/* out (written on success and on failure) */
	__u32 ops_done;        /* ops fully applied; on an argument error 0: nothing was changed */
	__u32 fail_index;      /* index of the op that failed, ~0u if none */
	__u32 flushes;         /* ZAP: zap calls (each flushes at most once); IPI modes: IPI rounds */
	__u32 flush_cpus;      /* IPI modes: CPUs addressed, summed over the rounds */
	__u64 pages_installed; /* PTEs written by MAP (replaced ones included) */
	__u64 pages_cleared;   /* IPI modes: PTEs that were present and are now empty. ZAP: pages of the UNMAP ranges */
	__u64 pages_replaced;  /* IPI modes: PTEs that pointed elsewhere. ZAP: pages of the MAP ranges that were zapped first */
};

struct ammwin_stats {
	__u64 batch_calls;
	__u64 ops;
	__u64 pages_installed;
	__u64 pages_cleared;
	__u64 pages_replaced;
	__u64 flushes;       /* zap calls + IPI rounds */
	__u64 zap_calls;
	__u64 ipi_rounds;
	__u64 ipi_full;      /* IPI rounds that reloaded CR3 instead of INVLPG per page */
	__u64 ipi_cpus;      /* CPUs addressed, summed */
	__u64 pool_bytes_allocated;
	__u64 pool_blocks_allocated;
	__u64 reserved[4];
};

#define AMMWIN_CAP_IPI_FLUSH (1u << 0) /* AMMWIN_FLUSH_IPI_OP / IPI_BATCH accepted */
#define AMMWIN_CAP_NOFLUSH   (1u << 1) /* AMMWIN_FLUSH_NONE accepted */

struct ammwin_info {
	__u32 version;   /* AMMWIN_UAPI_VERSION */
	__u32 caps;      /* AMMWIN_CAP_* */
	__u32 max_ops;
	__u32 flush_ceiling; /* IPI modes: bounding span in pages above which a round is a full flush */
	__u64 block_size;
	__u64 max_pool;
	__u64 max_window;
	__u64 pool_size;    /* 0: no pool yet */
	__u64 window_start; /* 0: no window */
	__u64 window_len;
	__u64 reserved[2];
};

#define AMMWIN_IOC_MAGIC       0xA7
#define AMMWIN_IOC_INFO        _IOR(AMMWIN_IOC_MAGIC, 0, struct ammwin_info)
#define AMMWIN_IOC_POOL_CREATE _IOW(AMMWIN_IOC_MAGIC, 1, struct ammwin_pool_create)
#define AMMWIN_IOC_BATCH       _IOWR(AMMWIN_IOC_MAGIC, 2, struct ammwin_batch)
#define AMMWIN_IOC_STATS       _IOR(AMMWIN_IOC_MAGIC, 3, struct ammwin_stats)

/*
 * errno of AMMWIN_IOC_BATCH:
 *   EINVAL      nr_ops 0 or too large, unknown flags, bad op/prot, address/length/offset not page aligned, len 0,
 *               va + len or pool_offset + len overflows
 *   ERANGE      a range is not inside the window, or not inside the pool
 *   ENXIO       no pool (for a MAP) or the calling process has no window of this file at ops[0].va
 *   EACCES      prot asks for more than the window's mmap protection
 *   EOPNOTSUPP  flush mode not available (see caps)
 *   EFAULT      ops pointer
 *   ENOMEM      pool block or page table allocation failed (ops_done ops are applied)
 *   EBUSY       ZAP mode: a MAP kept finding foreign PTEs (a concurrent batch on the same range)
 *   EINTR       fatal signal
 */

#endif /* AMMWIN_UAPI_H */
