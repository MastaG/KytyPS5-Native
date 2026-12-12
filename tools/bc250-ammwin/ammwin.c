// SPDX-License-Identifier: GPL-2.0
/*
 * ammwin - measurement prototype: one VMA for a whole streaming address window, one ioctl that installs or
 * removes many pieces of a page pool in it.
 *
 * NOT for real use. See the notes marked PROTOTYPE.
 *
 * Design
 *  - /dev/ammwin, per open file one pool (pages allocated lazily in 16 MiB blocks, zeroed, freed only in
 *    ->release) and one window (one VM_PFNMAP | VM_IO | VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY VMA).
 *  - PTEs are written directly with apply_to_page_range() as special PTEs (pte_mkspecial(pfn_pte())), the way
 *    i915's remap_io_sg() does it. No struct page refcount, no rmap, no RSS accounting: zapping them needs no
 *    per-page work. The pool pages are owned by the file; the VMA pins the file.
 *  - The fault handler never installs anything: a touch outside a mapped piece is SIGSEGV.
 *  - Locking: mmap_lock for read around the whole batch (keeps the VMA and its page tables), the page-table
 *    lock per PTE page inside apply_to_page_range(). No per-file lock on the map path; batches of several
 *    threads run in parallel. pool_lock only for pool creation and the first use of a block.
 *  - TLB: see enum in ammwin.h. A module cannot call flush_tlb_mm_range() or use an mmu_gather, so "one flush
 *    per batch" is approximated with one on_each_cpu_mask(mm_cpumask(mm)) round.
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/fs.h>
#include <linux/highmem.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/overflow.h>
#include <linux/pgtable.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/uaccess.h>

#include <asm/cpufeature.h>
#include <asm/special_insns.h>

#include "ammwin.h"

#ifndef CONFIG_X86_64
#error "ammwin: x86-64 only (the IPI flush is written for it)"
#endif

#define AMMWIN_BLOCK_SHIFT	24
#define AMMWIN_BLOCK_PAGES	(1UL << (AMMWIN_BLOCK_SHIFT - PAGE_SHIFT))
#define AMMWIN_CHUNK		(32UL << 20)	/* bytes per apply_to_page_range() call */
#define AMMWIN_STACK_OPS	16
#define AMMWIN_GFP		(GFP_HIGHUSER | __GFP_ZERO | __GFP_NOWARN | __GFP_RETRY_MAYFAIL)

static unsigned int max_total_mib = 8192;
module_param(max_total_mib, uint, 0644);
MODULE_PARM_DESC(max_total_mib, "Upper bound of pool memory over all open files, MiB");

static unsigned int min_avail_mib = 2048;
module_param(min_avail_mib, uint, 0644);
MODULE_PARM_DESC(min_avail_mib, "Refuse a new pool block when MemAvailable would drop below this, MiB");

static unsigned int flush_ceiling = 33;
module_param(flush_ceiling, uint, 0644);
MODULE_PARM_DESC(flush_ceiling, "IPI modes: full flush above this many pages (x86 tlb_single_page_flush_ceiling)");

static bool unsafe_noflush;
module_param(unsafe_noflush, bool, 0444);
MODULE_PARM_DESC(unsafe_noflush, "Accept AMMWIN_FLUSH_NONE (stale TLB entries; measurement lower bound only)");

static const struct vm_operations_struct ammwin_vm_ops;
static bool ammwin_ipi_ok __ro_after_init;
static atomic_long_t ammwin_total_pages;

struct ammwin_file {
	struct mutex pool_lock;		/* pool creation, first use of a block */
	u64 pool_size;			/* bytes; 0 until created, then constant (smp_store_release) */
	unsigned long nr_blocks;
	struct page ***blocks;		/* [nr_blocks], entry NULL until first use, then constant */
	unsigned long blocks_allocated;	/* pool_lock */
	unsigned long pages_allocated;	/* pool_lock */

	atomic_t win_vmas;		/* VMAs of this file; one window per file, see ammwin_vm_open() */
	unsigned long win_start;	/* informational, written under mmap_lock (write) */
	unsigned long win_len;

	atomic_t raw_tlb;		/* an IPI/NONE mode batch ran: flush everything before the pool is freed */

	atomic64_t st_calls, st_ops, st_installed, st_cleared, st_replaced;
	atomic64_t st_zaps, st_ipi_rounds, st_ipi_full, st_ipi_cpus;
};

/* ------------------------------------------------------------------------------------------------------------
 * Pool
 * ---------------------------------------------------------------------------------------------------------- */

static void ammwin_block_free(struct page **pages, unsigned long nr)
{
	unsigned long i;

	for (i = 0; i < nr; i++) {
		if (pages[i])
			__free_page(pages[i]);
		if ((i & 1023) == 1023)
			cond_resched();
	}
	kvfree(pages);
}

static unsigned long ammwin_block_nr_pages(u64 pool_size, unsigned long b)
{
	unsigned long total = pool_size >> PAGE_SHIFT;

	return min(AMMWIN_BLOCK_PAGES, total - b * AMMWIN_BLOCK_PAGES);
}

/* Make sure block @b has its pages. Lock-free when it has. */
static int ammwin_block_ensure(struct ammwin_file *f, u64 pool_size, unsigned long b)
{
	unsigned long nr, got = 0, limit, avail_min;
	struct page **pages;
	int err = 0;

	if (smp_load_acquire(&f->blocks[b]))
		return 0;

	mutex_lock(&f->pool_lock);
	if (f->blocks[b])
		goto out;

	nr = ammwin_block_nr_pages(pool_size, b);
	limit = (unsigned long)max_total_mib << (20 - PAGE_SHIFT);
	avail_min = (unsigned long)min_avail_mib << (20 - PAGE_SHIFT);

	if (atomic_long_add_return(nr, &ammwin_total_pages) > limit ||
	    si_mem_available() < (long)(nr + avail_min)) {
		err = -ENOMEM;
		goto out_uncharge;
	}

	pages = kvcalloc(AMMWIN_BLOCK_PAGES, sizeof(*pages), GFP_KERNEL);
	if (!pages) {
		err = -ENOMEM;
		goto out_uncharge;
	}
	while (got < nr) {
		unsigned long n = alloc_pages_bulk(AMMWIN_GFP, nr - got, pages + got);

		if (!n)
			break;
		got += n;
		cond_resched();
	}
	if (got < nr) {
		ammwin_block_free(pages, got);
		err = -ENOMEM;
		goto out_uncharge;
	}
	f->blocks_allocated++;
	f->pages_allocated += nr;
	smp_store_release(&f->blocks[b], pages);
	goto out;

out_uncharge:
	atomic_long_sub(nr, &ammwin_total_pages);
out:
	mutex_unlock(&f->pool_lock);
	return err;
}

static long ammwin_pool_create(struct ammwin_file *f, void __user *argp)
{
	struct ammwin_pool_create a;
	struct page ***blocks;
	unsigned long nr;
	long ret = 0;

	if (copy_from_user(&a, argp, sizeof(a)))
		return -EFAULT;
	if (a.flags || !a.size || a.size > AMMWIN_MAX_POOL || !PAGE_ALIGNED(a.size))
		return -EINVAL;

	nr = DIV_ROUND_UP_ULL(a.size, AMMWIN_BLOCK_SIZE);
	blocks = kvcalloc(nr, sizeof(*blocks), GFP_KERNEL);
	if (!blocks)
		return -ENOMEM;

	mutex_lock(&f->pool_lock);
	if (f->pool_size) {
		ret = -EBUSY;
	} else {
		f->blocks = blocks;
		f->nr_blocks = nr;
		blocks = NULL;
		smp_store_release(&f->pool_size, a.size);
	}
	mutex_unlock(&f->pool_lock);
	kvfree(blocks);
	return ret;
}

/* ------------------------------------------------------------------------------------------------------------
 * TLB flush by IPI (cost approximation of flush_tlb_mm_range(), which a module cannot call)
 *
 * PROTOTYPE: valid only without PCID (every CR3 switch then empties the TLB, so only CPUs in mm_cpumask(mm) can
 * hold entries of the mm) and on bare metal or HVM. It does not take part in the kernel's mm->context.tlb_gen
 * bookkeeping and it does not call mmu notifiers. Extra flushes are harmless; that is all this adds.
 * ---------------------------------------------------------------------------------------------------------- */

struct ammwin_flush {
	unsigned long start, end;
	bool full;
};

static void ammwin_flush_local(void *info)
{
	const struct ammwin_flush *fl = info;
	unsigned long addr;

	if (!fl || fl->full) {
		/* Without PCID a CR3 reload drops every non-global entry; user PTEs are never global. */
		native_write_cr3(__native_read_cr3());
		return;
	}
	for (addr = fl->start; addr < fl->end; addr += PAGE_SIZE)
		asm volatile("invlpg (%0)" : : "r"(addr) : "memory");
}

struct ammwin_res {
	u64 installed, cleared, replaced;
	u32 zaps, ipi_rounds, ipi_full, ipi_cpus;
};

static void ammwin_ipi_flush(struct mm_struct *mm, unsigned long lo, unsigned long hi, struct ammwin_res *r)
{
	struct ammwin_flush fl = {
		.start = lo,
		.end = hi,
		.full = ((hi - lo) >> PAGE_SHIFT) > flush_ceiling,
	};

	r->ipi_rounds++;
	r->ipi_full += fl.full;
	r->ipi_cpus += cpumask_weight(mm_cpumask(mm));
	on_each_cpu_mask(mm_cpumask(mm), ammwin_flush_local, &fl, true);
}

/* ------------------------------------------------------------------------------------------------------------
 * PTE work
 * ---------------------------------------------------------------------------------------------------------- */

struct ammwin_ctx {
	struct ammwin_file *f;
	struct mm_struct *mm;
	pgprot_t prot;
	bool dirty;
	bool strict;			/* ZAP mode: do not replace, report -EEXIST */
	unsigned long pidx;		/* next pool page */
	unsigned long installed, cleared, replaced;
	unsigned long flush_lo, flush_hi;	/* span of PTEs that need a flush; lo == ULONG_MAX: none */
};

static inline void ammwin_need_flush(struct ammwin_ctx *c, unsigned long addr)
{
	if (addr < c->flush_lo)
		c->flush_lo = addr;
	if (addr + PAGE_SIZE > c->flush_hi)
		c->flush_hi = addr + PAGE_SIZE;
}

/* Called under the page-table lock for every PTE of the range. */
static int ammwin_pte_map(pte_t *ptep, unsigned long addr, void *data)
{
	struct ammwin_ctx *c = data;
	unsigned long pidx = c->pidx++;
	struct page *page = c->f->blocks[pidx >> (AMMWIN_BLOCK_SHIFT - PAGE_SHIFT)][pidx & (AMMWIN_BLOCK_PAGES - 1)];
	pte_t new = pte_mkyoung(pte_mkspecial(pfn_pte(page_to_pfn(page), c->prot)));
	pte_t old = ptep_get(ptep);

	if (c->dirty)
		new = pte_mkdirty(new);

	if (pte_none(old)) {
		set_pte_at(c->mm, addr, ptep, new);
		c->installed++;
		return 0;
	}
	if (pte_same(old, new)) {
		c->installed++;
		return 0;
	}
	if (c->strict)
		return -EEXIST;

	ptep_get_and_clear(c->mm, addr, ptep);
	set_pte_at(c->mm, addr, ptep, new);
	c->installed++;
	c->replaced++;
	ammwin_need_flush(c, addr);
	return 0;
}

static int ammwin_pte_clear(pte_t *ptep, unsigned long addr, void *data)
{
	struct ammwin_ctx *c = data;

	if (pte_none(ptep_get(ptep)))
		return 0;
	ptep_get_and_clear(c->mm, addr, ptep);
	c->cleared++;
	ammwin_need_flush(c, addr);
	return 0;
}

static int ammwin_apply(struct ammwin_ctx *c, unsigned long va, unsigned long len, pte_fn_t fn)
{
	while (len) {
		unsigned long n = min(len, AMMWIN_CHUNK);
		int err = apply_to_page_range(c->mm, va, n, fn, c);

		if (err)
			return err;
		va += n;
		len -= n;
		if (len) {
			if (fatal_signal_pending(current))
				return -EINTR;
			cond_resched();
		}
	}
	return 0;
}

static int ammwin_do_op(struct ammwin_ctx *c, struct vm_area_struct *vma, const struct ammwin_op *op,
			unsigned int mode, struct ammwin_res *r)
{
	unsigned long va = op->va, len = op->len, npages = op->len >> PAGE_SHIFT;
	unsigned long installed0;
	int tries, err;

	if (op->op == AMMWIN_OP_UNMAP || op->prot == AMMWIN_PROT_NONE) {
		if (mode == AMMWIN_FLUSH_ZAP) {
			zap_special_vma_range(vma, va, len);
			r->zaps++;
			c->cleared += npages;	/* not known how many were present */
			return 0;
		}
		return ammwin_apply(c, va, len, ammwin_pte_clear);
	}

	if (op->prot == AMMWIN_PROT_RW) {
		c->prot = vm_get_page_prot(vma->vm_flags);
		c->dirty = true;
	} else {
		c->prot = vm_get_page_prot(vma->vm_flags & ~VM_WRITE);
		c->dirty = false;
	}
	c->strict = mode == AMMWIN_FLUSH_ZAP;
	installed0 = c->installed;

	for (tries = 0; ; tries++) {
		c->pidx = op->pool_offset >> PAGE_SHIFT;
		c->installed = installed0;
		err = ammwin_apply(c, va, len, ammwin_pte_map);
		if (err != -EEXIST)
			return err;
		if (tries == 3)
			return -EBUSY;
		/* ZAP mode, range holds other PTEs: let the kernel clear and flush it, then install into empty PTEs. */
		zap_special_vma_range(vma, va, len);
		r->zaps++;
		if (!tries)
			c->replaced += npages;	/* not known how many were present */
	}
}

/* Argument checks that need neither the mm nor the pool pages. */
static int ammwin_check_op(const struct ammwin_op *op, u64 pool_size)
{
	u64 end;

	if (op->op != AMMWIN_OP_MAP && op->op != AMMWIN_OP_UNMAP)
		return -EINVAL;
	if (!op->len || !PAGE_ALIGNED(op->va) || !PAGE_ALIGNED(op->len))
		return -EINVAL;
	if (check_add_overflow(op->va, op->len, &end))
		return -EINVAL;
	if (op->op == AMMWIN_OP_UNMAP)
		return op->prot ? -EINVAL : 0;

	if (op->prot != AMMWIN_PROT_NONE && op->prot != AMMWIN_PROT_RO && op->prot != AMMWIN_PROT_RW)
		return -EINVAL;
	if (op->prot == AMMWIN_PROT_NONE)
		return 0;
	if (!PAGE_ALIGNED(op->pool_offset))
		return -EINVAL;
	if (check_add_overflow(op->pool_offset, op->len, &end))
		return -EINVAL;
	if (!pool_size)
		return -ENXIO;
	if (end > pool_size)
		return -ERANGE;
	return 0;
}

static long ammwin_batch(struct ammwin_file *f, void __user *argp)
{
	struct ammwin_op stack_ops[AMMWIN_STACK_OPS], *ops = stack_ops;
	struct mm_struct *mm = current->mm;
	struct ammwin_res r = {};
	struct ammwin_ctx c = { .f = f, .mm = mm, .flush_lo = ULONG_MAX };
	struct vm_area_struct *vma;
	struct ammwin_batch b;
	unsigned int mode, i, done = 0, fail = ~0u;
	u64 pool_size;
	long ret = 0;

	if (copy_from_user(&b, argp, sizeof(b)))
		return -EFAULT;
	if (!mm || !b.nr_ops || b.nr_ops > AMMWIN_MAX_OPS || (b.flags & ~AMMWIN_FLUSH_MASK))
		return -EINVAL;
	mode = b.flags & AMMWIN_FLUSH_MASK;
	if ((mode == AMMWIN_FLUSH_IPI_OP || mode == AMMWIN_FLUSH_IPI_BATCH) && !ammwin_ipi_ok)
		return -EOPNOTSUPP;
	if (mode == AMMWIN_FLUSH_NONE && !unsafe_noflush)
		return -EOPNOTSUPP;

	if (b.nr_ops > AMMWIN_STACK_OPS) {
		ops = kvmalloc_array(b.nr_ops, sizeof(*ops), GFP_KERNEL);
		if (!ops)
			return -ENOMEM;
	}
	if (copy_from_user(ops, u64_to_user_ptr(b.ops), (size_t)b.nr_ops * sizeof(*ops))) {
		ret = -EFAULT;
		goto out_free;
	}

	/* Pass 1: arguments, and the pool blocks the MAPs need (may sleep and allocate; mmap_lock not held). */
	pool_size = smp_load_acquire(&f->pool_size);
	for (i = 0; i < b.nr_ops; i++) {
		ret = ammwin_check_op(&ops[i], pool_size);
		if (ret) {
			fail = i;
			goto out_result;
		}
	}
	for (i = 0; i < b.nr_ops; i++) {
		unsigned long blk, last;

		if (ops[i].op != AMMWIN_OP_MAP || ops[i].prot == AMMWIN_PROT_NONE)
			continue;
		blk = ops[i].pool_offset >> AMMWIN_BLOCK_SHIFT;
		last = (ops[i].pool_offset + ops[i].len - 1) >> AMMWIN_BLOCK_SHIFT;
		for (; blk <= last; blk++) {
			ret = ammwin_block_ensure(f, pool_size, blk);
			if (ret) {
				fail = i;
				goto out_result;
			}
		}
	}

	if (mmap_read_lock_killable(mm)) {
		ret = -EINTR;
		goto out_result;
	}

	/* The window is whatever VMA of this file the caller has at the first address; nothing else is trusted. */
	vma = vma_lookup(mm, ops[0].va);
	if (!vma || vma->vm_ops != &ammwin_vm_ops || vma->vm_private_data != f) {
		ret = -ENXIO;
		fail = 0;
		goto out_unlock;
	}
	for (i = 0; i < b.nr_ops; i++) {
		const struct ammwin_op *op = &ops[i];

		if (op->va < vma->vm_start || op->va + op->len > vma->vm_end) {
			ret = -ERANGE;
		} else if (op->op == AMMWIN_OP_MAP &&
			   (((op->prot & AMMWIN_PROT_RO) && !(vma->vm_flags & VM_READ)) ||
			    (op->prot == AMMWIN_PROT_RW && !(vma->vm_flags & VM_WRITE)))) {
			ret = -EACCES;
		}
		if (ret) {
			fail = i;
			goto out_unlock;
		}
	}

	if (mode != AMMWIN_FLUSH_ZAP)
		atomic_set(&f->raw_tlb, 1);

	/* Pass 2: page tables. */
	for (i = 0; i < b.nr_ops; i++) {
		ret = ammwin_do_op(&c, vma, &ops[i], mode, &r);
		if (mode == AMMWIN_FLUSH_IPI_OP && c.flush_lo != ULONG_MAX) {
			ammwin_ipi_flush(mm, c.flush_lo, c.flush_hi, &r);
			c.flush_lo = ULONG_MAX;
			c.flush_hi = 0;
		}
		if (ret) {
			fail = i;
			break;
		}
		done++;
		if ((i & 63) == 63) {
			if (fatal_signal_pending(current)) {
				ret = -EINTR;
				fail = i + 1 < b.nr_ops ? i + 1 : i;
				break;
			}
			cond_resched();
		}
	}
	/* Also on failure: whatever was cleared so far gets its flush. */
	if (mode == AMMWIN_FLUSH_IPI_BATCH && c.flush_lo != ULONG_MAX)
		ammwin_ipi_flush(mm, c.flush_lo, c.flush_hi, &r);

out_unlock:
	mmap_read_unlock(mm);

	r.installed = c.installed;
	r.cleared = c.cleared;
	r.replaced = c.replaced;
	atomic64_inc(&f->st_calls);
	atomic64_add(done, &f->st_ops);
	atomic64_add(r.installed, &f->st_installed);
	atomic64_add(r.cleared, &f->st_cleared);
	atomic64_add(r.replaced, &f->st_replaced);
	atomic64_add(r.zaps, &f->st_zaps);
	atomic64_add(r.ipi_rounds, &f->st_ipi_rounds);
	atomic64_add(r.ipi_full, &f->st_ipi_full);
	atomic64_add(r.ipi_cpus, &f->st_ipi_cpus);

out_result:
	b.ops_done = done;
	b.fail_index = fail;
	b.flushes = r.zaps + r.ipi_rounds;
	b.flush_cpus = r.ipi_cpus;
	b.pages_installed = r.installed;
	b.pages_cleared = r.cleared;
	b.pages_replaced = r.replaced;
	if (copy_to_user(argp, &b, sizeof(b)) && !ret)
		ret = -EFAULT;
out_free:
	if (ops != stack_ops)
		kvfree(ops);
	return ret;
}

/* ------------------------------------------------------------------------------------------------------------
 * VMA
 * ---------------------------------------------------------------------------------------------------------- */

static vm_fault_t ammwin_vm_fault(struct vm_fault *vmf)
{
	/* Nothing is ever faulted in: an address without a piece is an error, as Kyty's PROT_NONE placeholder is. */
	return VM_FAULT_SIGSEGV;
}

static vm_fault_t ammwin_vm_pfn_mkwrite(struct vm_fault *vmf)
{
	/* Without this hook the core would make a read-only PTE of a shared writable VMA writable. */
	return VM_FAULT_SIGSEGV;
}

/*
 * ->open is not reached by fork (VM_DONTCOPY) or split (->may_split), but mremap() copies the VMA before it asks
 * ->mremap, and closes the copy when that refuses. Count, so that the copy's ->close does not release the window.
 */
static void ammwin_vm_open(struct vm_area_struct *vma)
{
	struct ammwin_file *f = vma->vm_private_data;

	atomic_inc(&f->win_vmas);
}

static void ammwin_vm_close(struct vm_area_struct *vma)
{
	struct ammwin_file *f = vma->vm_private_data;

	if (atomic_dec_and_test(&f->win_vmas)) {
		WRITE_ONCE(f->win_start, 0);
		WRITE_ONCE(f->win_len, 0);
	}
}

static int ammwin_vm_mprotect(struct vm_area_struct *vma, unsigned long start, unsigned long end,
			      unsigned long newflags)
{
	/*
	 * mprotect() would rewrite every piece's PTE from vma->vm_page_prot, which is write-protected here
	 * (->pfn_mkwrite makes the VMA "want write notify"). Protections are per piece and set by MAP.
	 */
	return -EACCES;
}

static int ammwin_vm_may_split(struct vm_area_struct *vma, unsigned long addr)
{
	return -EINVAL;		/* no partial munmap/mprotect/mremap: the window stays one VMA */
}

static int ammwin_vm_mremap(struct vm_area_struct *vma)
{
	return -EINVAL;
}

/* ptrace / /proc/pid/mem (gdb): GUP refuses VM_IO | VM_PFNMAP, so the core asks here. One page per call. */
static int ammwin_vm_access(struct vm_area_struct *vma, unsigned long addr, void *buf, int len, int write)
{
	struct follow_pfnmap_args args = { .vma = vma, .address = addr };
	unsigned long pfn, off = offset_in_page(addr);
	bool writable;
	void *kaddr;

	if (len <= 0)
		return 0;
	if (follow_pfnmap_start(&args))
		return -EFAULT;
	pfn = args.pfn;
	writable = args.writable;
	follow_pfnmap_end(&args);
	if (write && !writable)
		return -EFAULT;

	/* The PTE may change now, but it pointed at a pool page and those live as long as the VMA does. */
	len = min_t(int, len, PAGE_SIZE - off);
	kaddr = kmap_local_page(pfn_to_page(pfn));
	if (write)
		memcpy(kaddr + off, buf, len);
	else
		memcpy(buf, kaddr + off, len);
	kunmap_local(kaddr);
	return len;
}

static const struct vm_operations_struct ammwin_vm_ops = {
	.open = ammwin_vm_open,
	.close = ammwin_vm_close,
	.may_split = ammwin_vm_may_split,
	.mremap = ammwin_vm_mremap,
	.mprotect = ammwin_vm_mprotect,
	.fault = ammwin_vm_fault,
	.pfn_mkwrite = ammwin_vm_pfn_mkwrite,
	.access = ammwin_vm_access,
};

static int ammwin_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct ammwin_file *f = file->private_data;
	unsigned long len = vma->vm_end - vma->vm_start;

	if (!(vma->vm_flags & VM_SHARED) || vma->vm_pgoff || len > AMMWIN_MAX_WINDOW)
		return -EINVAL;
	if (atomic_cmpxchg(&f->win_vmas, 0, 1))
		return -EBUSY;

	/*
	 * VM_PFNMAP: the PTEs are special, the core never looks at the struct pages (as TTM's mappings).
	 * VM_DONTCOPY (TTM does not set it): a forked child would get PTEs this driver cannot reach by va;
	 * the child simply has no window.
	 */
	vm_flags_set(vma, VM_PFNMAP | VM_IO | VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
	vma->vm_ops = &ammwin_vm_ops;
	vma->vm_private_data = f;
	WRITE_ONCE(f->win_start, vma->vm_start);
	WRITE_ONCE(f->win_len, len);
	return 0;
}

/* ------------------------------------------------------------------------------------------------------------
 * File
 * ---------------------------------------------------------------------------------------------------------- */

static int ammwin_open(struct inode *inode, struct file *file)
{
	struct ammwin_file *f = kzalloc(sizeof(*f), GFP_KERNEL);

	if (!f)
		return -ENOMEM;
	mutex_init(&f->pool_lock);
	file->private_data = f;
	return 0;
}

static int ammwin_release(struct inode *inode, struct file *file)
{
	struct ammwin_file *f = file->private_data;
	unsigned long b;

	/*
	 * No VMA of this file exists any more (each holds a reference). If a batch used the module's own flush,
	 * do not rely on it having been complete: empty every TLB before the pages go back to the allocator.
	 */
	if (atomic_read(&f->raw_tlb))
		on_each_cpu(ammwin_flush_local, NULL, 1);

	for (b = 0; b < f->nr_blocks; b++) {
		if (f->blocks[b]) {
			unsigned long nr = ammwin_block_nr_pages(f->pool_size, b);

			ammwin_block_free(f->blocks[b], nr);
			atomic_long_sub(nr, &ammwin_total_pages);
		}
	}
	kvfree(f->blocks);
	mutex_destroy(&f->pool_lock);
	kfree(f);
	return 0;
}

static long ammwin_info(struct ammwin_file *f, void __user *argp)
{
	struct ammwin_info info = {
		.version = AMMWIN_UAPI_VERSION,
		.caps = (ammwin_ipi_ok ? AMMWIN_CAP_IPI_FLUSH : 0) | (unsafe_noflush ? AMMWIN_CAP_NOFLUSH : 0),
		.max_ops = AMMWIN_MAX_OPS,
		.flush_ceiling = flush_ceiling,
		.block_size = AMMWIN_BLOCK_SIZE,
		.max_pool = AMMWIN_MAX_POOL,
		.max_window = AMMWIN_MAX_WINDOW,
		.pool_size = smp_load_acquire(&f->pool_size),
		.window_start = READ_ONCE(f->win_start),
		.window_len = READ_ONCE(f->win_len),
	};

	return copy_to_user(argp, &info, sizeof(info)) ? -EFAULT : 0;
}

static long ammwin_stats(struct ammwin_file *f, void __user *argp)
{
	struct ammwin_stats st = {
		.batch_calls = atomic64_read(&f->st_calls),
		.ops = atomic64_read(&f->st_ops),
		.pages_installed = atomic64_read(&f->st_installed),
		.pages_cleared = atomic64_read(&f->st_cleared),
		.pages_replaced = atomic64_read(&f->st_replaced),
		.zap_calls = atomic64_read(&f->st_zaps),
		.ipi_rounds = atomic64_read(&f->st_ipi_rounds),
		.ipi_full = atomic64_read(&f->st_ipi_full),
		.ipi_cpus = atomic64_read(&f->st_ipi_cpus),
	};

	st.flushes = st.zap_calls + st.ipi_rounds;
	mutex_lock(&f->pool_lock);
	st.pool_bytes_allocated = (u64)f->pages_allocated << PAGE_SHIFT;
	st.pool_blocks_allocated = f->blocks_allocated;
	mutex_unlock(&f->pool_lock);
	return copy_to_user(argp, &st, sizeof(st)) ? -EFAULT : 0;
}

static long ammwin_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ammwin_file *f = file->private_data;
	void __user *argp = (void __user *)arg;

	switch (cmd) {
	case AMMWIN_IOC_BATCH:
		return ammwin_batch(f, argp);
	case AMMWIN_IOC_POOL_CREATE:
		return ammwin_pool_create(f, argp);
	case AMMWIN_IOC_INFO:
		return ammwin_info(f, argp);
	case AMMWIN_IOC_STATS:
		return ammwin_stats(f, argp);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations ammwin_fops = {
	.owner = THIS_MODULE,
	.open = ammwin_open,
	.release = ammwin_release,
	.unlocked_ioctl = ammwin_ioctl,
	.mmap = ammwin_mmap,
	.llseek = noop_llseek,
};

static struct miscdevice ammwin_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "ammwin",
	.fops = &ammwin_fops,
	.mode = 0600,
};

static int __init ammwin_init(void)
{
	int err;

	BUILD_BUG_ON(sizeof(struct ammwin_op) != 32);
	BUILD_BUG_ON(sizeof(struct ammwin_batch) != 56);

	ammwin_ipi_ok = !boot_cpu_has(X86_FEATURE_PCID) && !boot_cpu_has(X86_FEATURE_XENPV);

	err = misc_register(&ammwin_misc);
	if (err)
		return err;
	pr_info("loaded: uapi %u, IPI flush modes %s, noflush mode %s\n", AMMWIN_UAPI_VERSION,
		ammwin_ipi_ok ? "available" : "refused (PCID or Xen PV)", unsafe_noflush ? "ENABLED" : "off");
	return 0;
}

static void __exit ammwin_exit(void)
{
	misc_deregister(&ammwin_misc);
	WARN_ON(atomic_long_read(&ammwin_total_pages));
}

module_init(ammwin_init);
module_exit(ammwin_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Measurement prototype: one-VMA window with batched piece map/unmap");
