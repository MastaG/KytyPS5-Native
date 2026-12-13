// SPDX-License-Identifier: GPL-2.0
/*
 * ammwin-test - self-test and micro-benchmark of /dev/ammwin.
 *
 *   ammwin-test --selftest           correctness, small sizes, every flush mode the module offers
 *   ammwin-test --real               the real sizes: 24.4 GiB window, 6236 MiB pool, every pool page mapped twice
 *   ammwin-test --bench [--cycles N] [--piece-kib K] [--threads T]
 *   ammwin-test --stale-control      only with the module loaded with unsafe_noflush=1: shows that the
 *                                    cross-CPU stale-TLB check of the self-test does catch a missing flush
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ammwin.h"

#define PAGE 4096ull
#define KIB  1024ull
#define MIB  (1024ull * 1024ull)
#define GIB  (1024ull * MIB)

#define WIN_BASE 0x80000000000ull /* where Kyty's streaming window starts */

/* ------------------------------------------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------------------------------------- */
static int g_pass, g_fail;
static int g_verbose = 1;

__attribute__((format(printf, 2, 3))) static void check(bool ok, const char* fmt, ...) {
	va_list ap;
	if (ok) {
		g_pass++;
		if (!g_verbose) {
			return;
		}
	} else {
		g_fail++;
	}
	printf(ok ? "  ok    " : "  FAIL  ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fflush(stdout);
}

/* The condition first, then the message's arguments: they usually print what the condition's call returned. */
#define CHECK(cond, ...) \
	do { \
		const bool ok_ = (cond); \
		const int  errno_ = errno; \
		(void)errno_; \
		errno = errno_; \
		check(ok_, __VA_ARGS__); \
	} while (0)

static uint64_t now_ns(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline void cpu_relax(void) { __builtin_ia32_pause(); }

static void pin_cpu(int cpu) {
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	sched_setaffinity(0, sizeof(set), &set);
}

static uint64_t rnd(uint64_t* s) {
	uint64_t x = *s;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	return *s = x;
}

static uint64_t minflt(void) {
	struct rusage ru;
	getrusage(RUSAGE_SELF, &ru);
	return (uint64_t)ru.ru_minflt;
}

static uint64_t meminfo_kib(const char* key) {
	FILE* f = fopen("/proc/meminfo", "r");
	char  line[256];
	uint64_t v = 0;
	if (f == NULL) {
		return 0;
	}
	while (fgets(line, sizeof(line), f)) {
		if (strncmp(line, key, strlen(key)) == 0 && line[strlen(key)] == ':') {
			v = strtoull(line + strlen(key) + 1, NULL, 10);
			break;
		}
	}
	fclose(f);
	return v;
}

/* Sum over CPUs of one line of /proc/interrupts ("TLB", "CAL"). The whole machine, other processes included. */
static uint64_t irq_line(const char* name) {
	FILE*  f = fopen("/proc/interrupts", "r");
	char*  line = NULL;
	size_t cap = 0, nl = strlen(name);
	uint64_t sum = 0;
	if (f == NULL) {
		return 0;
	}
	while (getline(&line, &cap, f) > 0) {
		char* p = line;
		while (*p == ' ') {
			p++;
		}
		if (strncmp(p, name, nl) == 0 && p[nl] == ':') {
			p += nl + 1;
			for (;;) {
				char* e;
				const uint64_t v = strtoull(p, &e, 10);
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

/* ------------------------------------------------------------------------------------------------------------
 * Guarded accesses
 * ---------------------------------------------------------------------------------------------------------- */
static __thread sigjmp_buf   t_jmp;
static __thread volatile int t_guard;
static __thread volatile int t_sicode;

static void on_fault(int sig, siginfo_t* si, void* uc) {
	(void)uc;
	if (t_guard) {
		t_sicode = si->si_code;
		siglongjmp(t_jmp, 1);
	}
	signal(sig, SIG_DFL); /* not ours: the access repeats and kills the process */
}

static void install_fault_handler(void) {
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_fault;
	sa.sa_flags     = SA_SIGINFO | SA_NODEFER;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
}

/* 0: the access worked. Otherwise the signal's si_code (SEGV_MAPERR 1, SEGV_ACCERR 2). */
static int try_read(uint64_t va, uint8_t* out) {
	t_guard = 1;
	if (sigsetjmp(t_jmp, 0) != 0) {
		t_guard = 0;
		return t_sicode != 0 ? t_sicode : -1;
	}
	const uint8_t v = *(volatile uint8_t*)va;
	t_guard         = 0;
	if (out != NULL) {
		*out = v;
	}
	return 0;
}

static int try_write(uint64_t va, uint8_t v) {
	t_guard = 1;
	if (sigsetjmp(t_jmp, 0) != 0) {
		t_guard = 0;
		return t_sicode != 0 ? t_sicode : -1;
	}
	*(volatile uint8_t*)va = v;
	t_guard                = 0;
	return 0;
}

/* ------------------------------------------------------------------------------------------------------------
 * Device helpers
 * ---------------------------------------------------------------------------------------------------------- */
static const char* mode_name(unsigned mode) {
	switch (mode) {
		case AMMWIN_FLUSH_ZAP: return "zap";
		case AMMWIN_FLUSH_IPI_OP: return "ipi-op";
		case AMMWIN_FLUSH_IPI_BATCH: return "ipi-batch";
		case AMMWIN_FLUSH_NONE: return "noflush";
	}
	return "?";
}

static int dev_open(void) {
	return open("/dev/ammwin", O_RDWR | O_CLOEXEC);
}

static int pool_create(int fd, uint64_t size) {
	struct ammwin_pool_create a = {.size = size};
	return ioctl(fd, AMMWIN_IOC_POOL_CREATE, &a);
}

static void* win_map(int fd, uint64_t base, uint64_t len, int prot) {
	return mmap((void*)base, len, prot, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
}

static int batch(int fd, struct ammwin_op* ops, unsigned n, unsigned mode, struct ammwin_batch* out) {
	struct ammwin_batch b = {.ops = (uintptr_t)ops, .nr_ops = n, .flags = mode};
	const int           r = ioctl(fd, AMMWIN_IOC_BATCH, &b);
	const int           e = errno;
	if (out != NULL) {
		*out = b;
	}
	errno = e;
	return r;
}

static int map1(int fd, uint64_t va, uint64_t len, uint64_t off, unsigned prot, unsigned mode, struct ammwin_batch* out) {
	struct ammwin_op op = {.va = va, .len = len, .pool_offset = off, .op = AMMWIN_OP_MAP, .prot = prot};
	return batch(fd, &op, 1, mode, out);
}

static int unmap1(int fd, uint64_t va, uint64_t len, unsigned mode, struct ammwin_batch* out) {
	struct ammwin_op op = {.va = va, .len = len, .op = AMMWIN_OP_UNMAP};
	return batch(fd, &op, 1, mode, out);
}

/* errno of a one-op batch, 0 if it worked */
static int op_errno(int fd, struct ammwin_op op, unsigned mode, struct ammwin_batch* out) {
	return batch(fd, &op, 1, mode, out) == 0 ? 0 : errno;
}

static int count_maps_lines(uint64_t lo, uint64_t hi) {
	FILE* f = fopen("/proc/self/maps", "r");
	char  line[512];
	int   n = 0;
	if (f == NULL) {
		return -1;
	}
	while (fgets(line, sizeof(line), f)) {
		uint64_t s, e;
		if (sscanf(line, "%" SCNx64 "-%" SCNx64, &s, &e) == 2 && s < hi && e > lo) {
			n++;
		}
	}
	fclose(f);
	return n;
}

/* ------------------------------------------------------------------------------------------------------------
 * Cross-CPU stale-TLB check: a helper on another CPU touches V (its TLB then holds the entry), the main thread
 * changes V with one batch, and right after the ioctl returns the helper touches V again.
 * ---------------------------------------------------------------------------------------------------------- */
struct helper {
	pthread_t   th;
	int         cpu;
	atomic_uint req, ack;
	uint64_t    va;
	int         write;
	int         code;
	uint8_t     value;
};

static void* helper_main(void* arg) {
	struct helper* h = arg;
	unsigned       seen = 0;
	pin_cpu(h->cpu);
	for (;;) {
		unsigned r;
		while ((r = atomic_load_explicit(&h->req, memory_order_acquire)) == seen) {
			cpu_relax();
		}
		if (r == ~0u) {
			break;
		}
		seen = r;
		if (h->write) {
			h->code = try_write(h->va, 0x5a);
		} else {
			h->code = try_read(h->va, &h->value);
		}
		atomic_store_explicit(&h->ack, r, memory_order_release);
	}
	return NULL;
}

static void helper_do(struct helper* h, uint64_t va, int write) {
	const unsigned r = atomic_load(&h->req) + 1;
	h->va            = va;
	h->write         = write;
	atomic_store_explicit(&h->req, r, memory_order_release);
	while (atomic_load_explicit(&h->ack, memory_order_acquire) != r) {
		cpu_relax();
	}
}

/* Returns the number of stale observations; *wrong counts anything else unexpected. */
static int stale_check(int fd, unsigned mode, uint64_t W, uint64_t p1, uint64_t p2, int iters, int* wrong) {
	const uint64_t A1 = W + 100 * MIB, A2 = W + 101 * MIB, V = W + 102 * MIB;
	struct helper  h;
	int            stale = 0;
	*wrong               = 0;
	memset(&h, 0, sizeof(h));
	h.cpu = 1;
	pin_cpu(0);
	if (map1(fd, A1, PAGE, p1, AMMWIN_PROT_RW, mode, NULL) != 0 || map1(fd, A2, PAGE, p2, AMMWIN_PROT_RW, mode, NULL) != 0) {
		*wrong = 1000;
		return 0;
	}
	*(volatile uint8_t*)A1 = 0x11;
	*(volatile uint8_t*)A2 = 0x22;
	pthread_create(&h.th, NULL, helper_main, &h);
	for (int i = 0; i < iters; i++) {
		/* unmap */
		*wrong += map1(fd, V, PAGE, p1, AMMWIN_PROT_RW, mode, NULL) != 0;
		helper_do(&h, V, 0);
		*wrong += !(h.code == 0 && h.value == 0x11);
		*wrong += unmap1(fd, V, PAGE, mode, NULL) != 0;
		helper_do(&h, V, 0);
		stale += h.code == 0;
		/* replace with another page */
		*wrong += map1(fd, V, PAGE, p1, AMMWIN_PROT_RW, mode, NULL) != 0;
		helper_do(&h, V, 0);
		*wrong += !(h.code == 0 && h.value == 0x11);
		*wrong += map1(fd, V, PAGE, p2, AMMWIN_PROT_RW, mode, NULL) != 0;
		helper_do(&h, V, 0);
		stale += !(h.code == 0 && h.value == 0x22);
		/* rw -> ro of the same page */
		*wrong += map1(fd, V, PAGE, p1, AMMWIN_PROT_RW, mode, NULL) != 0;
		helper_do(&h, V, 1);
		*wrong += h.code != 0;
		*(volatile uint8_t*)A1 = 0x11;
		*wrong += map1(fd, V, PAGE, p1, AMMWIN_PROT_RO, mode, NULL) != 0;
		helper_do(&h, V, 1);
		stale += h.code == 0;
		*(volatile uint8_t*)A1 = 0x11;
		*wrong += unmap1(fd, V, PAGE, mode, NULL) != 0;
	}
	atomic_store(&h.req, ~0u);
	pthread_join(h.th, NULL);
	unmap1(fd, A1, PAGE, mode, NULL);
	unmap1(fd, A2, PAGE, mode, NULL);
	return stale;
}

/* ------------------------------------------------------------------------------------------------------------
 * Concurrency stress
 * ---------------------------------------------------------------------------------------------------------- */
struct stress {
	pthread_t   th;
	int         fd, idx;
	unsigned    mode;
	uint64_t    W;
	atomic_int* stop;
	uint64_t    iters, errs, ebusy, data_errs;
	int         last_errno;
};

#define ST_SHARED_VA   (128 * MIB)
#define ST_SHARED_LEN  (32 * MIB)
#define ST_SHARED_POOL (8 * MIB)
#define ST_SHARED_PLEN (8 * MIB)

static void* stress_worker(void* arg) {
	struct stress* s    = arg;
	uint64_t       seed = 0x9e3779b97f4a7c15ull * (uint64_t)(s->idx + 1);
	const uint64_t own_va = s->W + 160 * MIB + (uint64_t)s->idx * 4 * MIB, own_pool = 16 * MIB + (uint64_t)s->idx * MIB;
	struct ammwin_op ops[32];
	while (!atomic_load(s->stop)) {
		/* a slice only this thread uses: the data must be right */
		const unsigned n = 1 + (unsigned)(rnd(&seed) % 8);
		for (unsigned j = 0; j < n; j++) {
			ops[j] = (struct ammwin_op) {.va = own_va + j * 64 * KIB, .len = 4 * PAGE, .pool_offset = own_pool + j * 16 * KIB,
			                             .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW};
		}
		if (batch(s->fd, ops, n, s->mode, NULL) != 0) {
			s->errs++;
			s->last_errno = errno;
			continue;
		}
		for (unsigned j = 0; j < n; j++) {
			for (unsigned p = 0; p < 4; p++) {
				*(volatile uint8_t*)(own_va + j * 64 * KIB + p * PAGE) = (uint8_t)((s->idx << 5) | (j << 2) | p);
			}
		}
		for (unsigned j = 0; j < n; j++) {
			for (unsigned p = 0; p < 4; p++) {
				s->data_errs += *(volatile uint8_t*)(own_va + j * 64 * KIB + p * PAGE) != (uint8_t)((s->idx << 5) | (j << 2) | p);
			}
			ops[j].op   = AMMWIN_OP_UNMAP;
			ops[j].prot = 0;
		}
		if (batch(s->fd, ops, n, s->mode, NULL) != 0) {
			s->errs++;
			s->last_errno = errno;
		}
		for (unsigned j = 0; j < n; j++) {
			s->data_errs += try_read(own_va + j * 64 * KIB, NULL) == 0;
		}
		/* a region all threads fight over: only the kernel has to survive */
		const unsigned m = 1 + (unsigned)(rnd(&seed) % 32);
		for (unsigned j = 0; j < m; j++) {
			const uint64_t len  = (1 + rnd(&seed) % 32) * PAGE;
			const uint64_t va   = s->W + ST_SHARED_VA + (rnd(&seed) % ((ST_SHARED_LEN - len) / PAGE)) * PAGE;
			const uint64_t off  = ST_SHARED_POOL + (rnd(&seed) % ((ST_SHARED_PLEN - len) / PAGE)) * PAGE;
			const unsigned kind = (unsigned)(rnd(&seed) % 4);
			ops[j] = (struct ammwin_op) {.va = va, .len = len, .pool_offset = off,
			                             .op   = kind == 0 ? AMMWIN_OP_UNMAP : AMMWIN_OP_MAP,
			                             .prot = kind == 0 ? 0 : kind == 1 ? AMMWIN_PROT_RO : AMMWIN_PROT_RW};
		}
		if (batch(s->fd, ops, m, s->mode, NULL) != 0) {
			if (errno == EBUSY && s->mode == AMMWIN_FLUSH_ZAP) {
				s->ebusy++;
			} else {
				s->errs++;
				s->last_errno = errno;
			}
		}
		s->iters++;
	}
	return NULL;
}

static void* stress_prober(void* arg) {
	struct stress* s    = arg;
	uint64_t       seed = 0xdeadbeefcafef00dull + (uint64_t)s->idx;
	while (!atomic_load(s->stop)) {
		const uint64_t va = s->W + ST_SHARED_VA + (rnd(&seed) % ST_SHARED_LEN);
		if (rnd(&seed) & 1) {
			try_read(va, NULL);
		} else {
			try_write(va, (uint8_t)seed);
		}
		s->iters++;
	}
	return NULL;
}

/* ------------------------------------------------------------------------------------------------------------
 * Self-test, one flush mode
 * ---------------------------------------------------------------------------------------------------------- */
#define ST_WIN  (256 * MIB)
#define ST_POOL (40 * MIB + 8 * KIB)

static void selftest_mode(unsigned mode, const struct ammwin_info* cap) {
	const uint64_t      W = WIN_BASE;
	struct ammwin_batch r;
	struct ammwin_info  info;
	struct ammwin_stats st;
	uint8_t             v = 0;
	const bool          ipi = mode != AMMWIN_FLUSH_ZAP;

	printf("== self-test, flush mode %s ==\n", mode_name(mode));
	const int fd = dev_open();
	CHECK(fd >= 0, "open /dev/ammwin");
	if (fd < 0) {
		return;
	}

	/* --- before pool and window ---------------------------------------------------------------------------- */
	CHECK(map1(fd, W, PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == -1 && errno == ENXIO, "MAP without a pool: ENXIO (errno %d)", errno);
	CHECK(pool_create(fd, 0) == -1 && errno == EINVAL, "pool size 0: EINVAL");
	CHECK(pool_create(fd, 12345) == -1 && errno == EINVAL, "pool size not page aligned: EINVAL");
	CHECK(pool_create(fd, AMMWIN_MAX_POOL + PAGE) == -1 && errno == EINVAL, "pool above 8 GiB: EINVAL");
	CHECK(pool_create(fd, ST_POOL) == 0, "pool of 40 MiB + 8 KiB created");
	CHECK(pool_create(fd, ST_POOL) == -1 && errno == EBUSY, "second pool: EBUSY");
	CHECK(unmap1(fd, W, PAGE, mode, NULL) == -1 && errno == ENXIO, "batch without a window: ENXIO (errno %d)", errno);
	void* p = mmap((void*)W, ST_WIN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, 0);
	CHECK(p == MAP_FAILED && errno == EINVAL, "MAP_PRIVATE window: EINVAL");
	p = mmap((void*)W, ST_WIN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, PAGE);
	CHECK(p == MAP_FAILED && errno == EINVAL, "window at file offset 4096: EINVAL");
	p = mmap((void*)W, AMMWIN_MAX_WINDOW + PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
	CHECK(p == MAP_FAILED && errno == EINVAL, "window above 32 GiB: EINVAL");
	p = win_map(fd, W, ST_WIN, PROT_READ | PROT_WRITE);
	CHECK(p == (void*)W, "window of 256 MiB at 0x%" PRIx64, W);
	if (p != (void*)W) {
		close(fd);
		return;
	}
	CHECK(count_maps_lines(W, W + ST_WIN) == 1, "the window is one line of /proc/self/maps");
	p = win_map(fd, W + 4 * GIB, ST_WIN, PROT_READ | PROT_WRITE);
	CHECK(p == MAP_FAILED && errno == EBUSY, "second window on the same file: EBUSY");
	CHECK(ioctl(fd, AMMWIN_IOC_INFO, &info) == 0 && info.window_start == W && info.window_len == ST_WIN && info.pool_size == ST_POOL,
	      "INFO reports window and pool");

	/* --- map, alias, unmap, replace, protections ------------------------------------------------------------ */
	const uint64_t A = W + 1 * MIB, B = W + 8 * MIB, M = W + 24 * MIB, R = W + 16 * MIB, X = W + 20 * MIB;
	const uint64_t PIECE = 256 * KIB;
	int            code  = try_read(A, NULL);
	CHECK(code != 0, "read of an address with no piece: SIGSEGV, si_code %d (%s)", code, code == SEGV_MAPERR ? "SEGV_MAPERR" : code == SEGV_ACCERR ? "SEGV_ACCERR" : "?");
	code = try_write(A, 1);
	CHECK(code != 0, "write to an address with no piece: SIGSEGV, si_code %d", code);

	uint64_t f0 = minflt();
	CHECK(map1(fd, A, PIECE, 0, AMMWIN_PROT_RW, mode, &r) == 0 && r.ops_done == 1 && r.pages_installed == 64 && r.flushes == 0,
	      "MAP 256 KiB rw: ops_done %u installed %" PRIu64 " flushes %u", r.ops_done, (uint64_t)r.pages_installed, r.flushes);
	bool zero = true;
	for (uint64_t o = 0; o < PIECE; o++) {
		zero = zero && ((volatile uint8_t*)A)[o] == 0;
	}
	CHECK(zero, "fresh pool pages read as zero");
	for (uint64_t o = 0; o < PIECE; o += PAGE) {
		((volatile uint8_t*)A)[o] = (uint8_t)(0xA0 + o / PAGE);
	}
	uint64_t f1 = minflt();
	CHECK(f1 - f0 == 0, "read and write of all 64 pages: %" PRIu64 " page faults", f1 - f0);

	CHECK(map1(fd, B, PIECE, 0, AMMWIN_PROT_RW, mode, &r) == 0, "alias: the same pool pages at a second address");
	bool same = true;
	for (uint64_t o = 0; o < PIECE; o += PAGE) {
		same = same && ((volatile uint8_t*)B)[o] == (uint8_t)(0xA0 + o / PAGE);
	}
	CHECK(same, "alias shows the data written through the first address");
	((volatile uint8_t*)B)[5 * PAGE + 7] = 0x77;
	CHECK(((volatile uint8_t*)A)[5 * PAGE + 7] == 0x77, "a write through the alias is visible at the first address");

	CHECK(unmap1(fd, A, PIECE, mode, &r) == 0 && r.pages_cleared == 64 && r.flushes == 1, "UNMAP: cleared %" PRIu64 " flushes %u",
	      (uint64_t)r.pages_cleared, r.flushes);
	code = try_read(A, NULL);
	CHECK(code != 0, "read after UNMAP: SIGSEGV, si_code %d", code);
	CHECK(try_read(A + PIECE - 1, NULL) != 0, "last byte of the unmapped piece: SIGSEGV");
	CHECK(try_read(B + 5 * PAGE + 7, &v) == 0 && v == 0x77, "the alias is still mapped");
	CHECK(unmap1(fd, A, PIECE, mode, &r) == 0 && (ipi ? (r.pages_cleared == 0 && r.flushes == 0) : r.flushes == 1),
	      "UNMAP of nothing: cleared %" PRIu64 " flushes %u%s", (uint64_t)r.pages_cleared, r.flushes, ipi ? "" : " (zap mode counts the range and the zap call)");

	/* marker piece: pool 4 MiB filled with 0x44 */
	CHECK(map1(fd, M, PIECE, 4 * MIB, AMMWIN_PROT_RW, mode, NULL) == 0, "marker piece mapped");
	memset((void*)M, 0x44, PIECE);
	CHECK(map1(fd, B, PIECE, 4 * MIB, AMMWIN_PROT_RW, mode, &r) == 0 && r.pages_installed == 64 && r.pages_replaced == 64 && r.flushes == 1,
	      "MAP over a mapped range (replace): installed %" PRIu64 " replaced %" PRIu64 " flushes %u", (uint64_t)r.pages_installed,
	      (uint64_t)r.pages_replaced, r.flushes);
	CHECK(try_read(B, &v) == 0 && v == 0x44 && ((volatile uint8_t*)B)[PIECE - 1] == 0x44, "the replaced range shows the new pool pages");
	if (ipi) {
		CHECK(map1(fd, B, PIECE, 4 * MIB, AMMWIN_PROT_RW, mode, &r) == 0 && r.pages_replaced == 0 && r.flushes == 0,
		      "the same MAP again: replaced %" PRIu64 " flushes %u", (uint64_t)r.pages_replaced, r.flushes);
	} else {
		CHECK(map1(fd, B, PIECE, 4 * MIB, AMMWIN_PROT_RW, mode, &r) == 0 && r.flushes == 0, "the same MAP again: no zap (flushes %u)", r.flushes);
	}

	CHECK(map1(fd, R, PIECE, 4 * MIB, AMMWIN_PROT_RO, mode, NULL) == 0, "MAP read-only");
	CHECK(try_read(R, &v) == 0 && v == 0x44, "read of the read-only piece");
	code = try_write(R, 0x99);
	CHECK(code != 0, "write to the read-only piece: SIGSEGV, si_code %d", code);
	CHECK(try_read(M, &v) == 0 && v == 0x44, "the page was not written");
	CHECK(map1(fd, R, PIECE, 4 * MIB, AMMWIN_PROT_RW, mode, &r) == 0, "ro -> rw by MAP over it");
	CHECK(try_write(R, 0x45) == 0 && *(volatile uint8_t*)M == 0x45, "write works after ro -> rw");
	CHECK(map1(fd, R, PIECE, 4 * MIB, AMMWIN_PROT_RO, mode, &r) == 0 && r.flushes == 1, "rw -> ro by MAP over it: flushes %u", r.flushes);
	CHECK(try_write(R, 0x46) != 0 && *(volatile uint8_t*)M == 0x45, "write faults after rw -> ro (this CPU had a writable TLB entry)");
	CHECK(map1(fd, R, PIECE, 0, AMMWIN_PROT_NONE, mode, &r) == 0, "MAP with PROT_NONE");
	CHECK(try_read(R, NULL) != 0, "read of the PROT_NONE piece: SIGSEGV");

	/* a piece that crosses a 16 MiB pool block boundary */
	CHECK(map1(fd, X, 128 * KIB, 16 * MIB - 64 * KIB, AMMWIN_PROT_RW, mode, NULL) == 0, "piece across a pool block boundary");
	for (uint64_t o = 0; o < 128 * KIB; o += PAGE) {
		((volatile uint8_t*)X)[o] = (uint8_t)(0xC0 + o / PAGE);
	}
	CHECK(map1(fd, X + MIB, 64 * KIB, 16 * MIB, AMMWIN_PROT_RO, mode, NULL) == 0 && *(volatile uint8_t*)(X + MIB) == 0xC0 + 16 &&
	          *(volatile uint8_t*)(X + MIB + 15 * PAGE) == 0xC0 + 31,
	      "the second block's pages are the ones behind the crossing piece");
	CHECK(map1(fd, X + 2 * MIB, 64 * KIB, 16 * MIB - 64 * KIB, AMMWIN_PROT_RO, mode, NULL) == 0 && *(volatile uint8_t*)(X + 2 * MIB) == 0xC0 &&
	          *(volatile uint8_t*)(X + 2 * MIB + 15 * PAGE) == 0xC0 + 15,
	      "and the first block's too");

	/* edges of window and pool */
	CHECK(map1(fd, W, PAGE, ST_POOL - PAGE, AMMWIN_PROT_RW, mode, NULL) == 0 && try_write(W, 1) == 0, "first page of the window, last page of the pool");
	CHECK(map1(fd, W + ST_WIN - PAGE, PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == 0 && try_read(W + ST_WIN - PAGE, NULL) == 0, "last page of the window");
	CHECK(map1(fd, W + ST_WIN - PAGE, 2 * PAGE, 0, AMMWIN_PROT_RW, mode, &r) == -1 && errno == ERANGE && r.ops_done == 0, "range past the window end: ERANGE");
	CHECK(map1(fd, W - PAGE, 2 * PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == -1 && errno == ENXIO, "first op below the window: ENXIO");
	CHECK(map1(fd, W, 2 * PAGE, ST_POOL - PAGE, AMMWIN_PROT_RW, mode, NULL) == -1 && errno == ERANGE, "range past the pool end: ERANGE");
	CHECK(map1(fd, W, PAGE, ST_POOL, AMMWIN_PROT_RW, mode, NULL) == -1 && errno == ERANGE, "pool offset at the pool end: ERANGE");
	{
		struct ammwin_op two[2] = {{.va = W + 2 * MIB, .len = PAGE, .pool_offset = 0, .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW},
		                           {.va = W + ST_WIN, .len = PAGE, .pool_offset = 0, .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW}};
		CHECK(batch(fd, two, 2, mode, &r) == -1 && errno == ERANGE && r.ops_done == 0 && r.fail_index == 1 && try_read(W + 2 * MIB, NULL) != 0,
		      "a bad second op: ERANGE, fail_index %u, and the first op was not applied", r.fail_index);
	}

	/* --- bad arguments -------------------------------------------------------------------------------------- */
	{
		const struct ammwin_op good = {.va = W + 2 * MIB, .len = PAGE, .pool_offset = 0, .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW};
		struct ammwin_op       o;
		int                    bad = 0, n = 0;
#define BAD(field_assign, want) \
	do { \
		o = good; \
		field_assign; \
		const int e = op_errno(fd, o, mode, &r); \
		n++; \
		if (e != (want) || r.ops_done != 0) { \
			bad++; \
			printf("        %s: errno %d, wanted %d\n", #field_assign, e, (want)); \
		} \
	} while (0)
		BAD(o.va += 1, EINVAL);
		BAD(o.va += 2048, EINVAL);
		BAD(o.len = 0, EINVAL);
		BAD(o.len = 100, EINVAL);
		BAD(o.len += 1, EINVAL);
		BAD(o.pool_offset = 512, EINVAL);
		BAD(o.op = 0, EINVAL);
		BAD(o.op = 3, EINVAL);
		BAD(o.prot = 2, EINVAL);
		BAD(o.prot = 4, EINVAL);
		BAD(o.prot = 7, EINVAL);
		BAD((o.op = AMMWIN_OP_UNMAP, o.prot = AMMWIN_PROT_RW), EINVAL);
		BAD((o.va = 0xfffffffffffff000ull, o.len = 2 * PAGE), EINVAL);
		BAD(o.len = 0xfffffffffffff000ull, EINVAL);
		BAD((o.pool_offset = 0xfffffffffffff000ull, o.len = 2 * PAGE), EINVAL);
		BAD(o.pool_offset = 1ull << 40, ERANGE);
		BAD(o.len = 64 * GIB, ERANGE);
		BAD(o.va = 0x1000, ENXIO);
		BAD(o.va = 0xffff800000000000ull, ENXIO);
#undef BAD
		CHECK(bad == 0, "%d malformed ops rejected with the documented errno, nothing applied", n);
		o = good;
		struct ammwin_batch b = {.ops = (uintptr_t)&o, .nr_ops = 0, .flags = mode};
		CHECK(ioctl(fd, AMMWIN_IOC_BATCH, &b) == -1 && errno == EINVAL, "nr_ops 0: EINVAL");
		b.nr_ops = AMMWIN_MAX_OPS + 1;
		CHECK(ioctl(fd, AMMWIN_IOC_BATCH, &b) == -1 && errno == EINVAL, "nr_ops 4097: EINVAL");
		b.nr_ops = 1;
		b.flags  = 4;
		CHECK(ioctl(fd, AMMWIN_IOC_BATCH, &b) == -1 && errno == EINVAL, "unknown flags: EINVAL");
		b.flags = mode;
		b.ops   = 0;
		CHECK(ioctl(fd, AMMWIN_IOC_BATCH, &b) == -1 && errno == EFAULT, "ops pointer NULL: EFAULT");
		b.ops    = (uintptr_t)(W + 3 * MIB); /* window memory with no piece as the ops array */
		b.nr_ops = 100;
		CHECK(ioctl(fd, AMMWIN_IOC_BATCH, &b) == -1 && errno == EFAULT, "ops pointer into unmapped memory: EFAULT");
		CHECK(ioctl(fd, AMMWIN_IOC_BATCH, NULL) == -1 && errno == EFAULT, "argument pointer NULL: EFAULT");
		CHECK(ioctl(fd, _IO(AMMWIN_IOC_MAGIC, 99), 0) == -1 && errno == ENOTTY, "unknown ioctl: ENOTTY");
		if (!(cap->caps & AMMWIN_CAP_NOFLUSH)) {
			CHECK(map1(fd, W + 2 * MIB, PAGE, 0, AMMWIN_PROT_RW, AMMWIN_FLUSH_NONE, NULL) == -1 && errno == EOPNOTSUPP, "noflush mode without the module parameter: EOPNOTSUPP");
		}
		CHECK(try_read(W + 2 * MIB, NULL) != 0, "none of the rejected calls mapped anything");
	}

	/* --- many ops in one call ------------------------------------------------------------------------------- */
	{
		enum { N = 2048 };
		struct ammwin_op* ops = calloc(2 * N, sizeof(*ops));
		const uint64_t    base = W + 32 * MIB;
		for (unsigned i = 0; i < N; i++) {
			ops[i] = (struct ammwin_op) {.va = base + i * 32 * KIB, .len = 16 * KIB, .pool_offset = (uint64_t)((i * 7) % N) * 16 * KIB,
			                             .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW};
		}
		f0 = minflt();
		CHECK(batch(fd, ops, N, mode, &r) == 0 && r.ops_done == N && r.pages_installed == 4 * N, "2048 MAPs in one call: ops_done %u installed %" PRIu64 " flushes %u",
		      r.ops_done, (uint64_t)r.pages_installed, r.flushes);
		for (unsigned i = 0; i < N; i++) {
			for (unsigned pg = 0; pg < 4; pg++) {
				*(volatile uint32_t*)(base + i * 32 * KIB + pg * PAGE) = i * 4 + pg;
			}
		}
		bool ok = true, holes = true;
		for (unsigned i = 0; i < N; i++) {
			for (unsigned pg = 0; pg < 4; pg++) {
				ok = ok && *(volatile uint32_t*)(base + i * 32 * KIB + pg * PAGE) == i * 4 + pg;
			}
		}
		f1 = minflt();
		for (unsigned i = 0; i < N; i += 97) {
			holes = holes && try_read(base + i * 32 * KIB + 16 * KIB, NULL) != 0;
		}
		CHECK(ok && holes && f1 - f0 == 0, "each piece keeps its own data, the gaps fault, %" PRIu64 " page faults", f1 - f0);
		/* the pool pages are a permutation: check through a second view of pool page order */
		CHECK(map1(fd, M, 16 * KIB, 7 * 16 * KIB, AMMWIN_PROT_RO, mode, NULL) == 0 && *(volatile uint32_t*)M == 1 * 4, "pool offset of op 1 holds op 1's data");
		for (unsigned i = 0; i < N; i++) {
			ops[i].op   = AMMWIN_OP_UNMAP;
			ops[i].prot = 0;
		}
		const uint64_t tlb0 = irq_line("TLB"), cal0 = irq_line("CAL");
		CHECK(batch(fd, ops, N, mode, &r) == 0 && r.ops_done == N && r.pages_cleared == 4 * N &&
		          r.flushes == (mode == AMMWIN_FLUSH_IPI_BATCH ? 1u : (unsigned)N),
		      "2048 UNMAPs in one call: cleared %" PRIu64 " flushes %u flush_cpus %u (machine: TLB irq +%" PRIu64 ", CAL irq +%" PRIu64 ")",
		      (uint64_t)r.pages_cleared, r.flushes, r.flush_cpus, irq_line("TLB") - tlb0, irq_line("CAL") - cal0);
		bool gone = true;
		for (unsigned i = 0; i < N; i += 13) {
			gone = gone && try_read(base + i * 32 * KIB, NULL) != 0;
		}
		CHECK(gone, "all of them fault afterwards");
		/* the largest call: 2048 MAPs followed by their 2048 UNMAPs */
		for (unsigned i = 0; i < N; i++) {
			ops[N + i]  = ops[i];
			ops[i].op   = AMMWIN_OP_MAP;
			ops[i].prot = AMMWIN_PROT_RW;
		}
		CHECK(batch(fd, ops, 2 * N, mode, &r) == 0 && r.ops_done == 2 * N && r.pages_installed == 4 * N && r.pages_cleared == 4 * N,
		      "4096 ops in one call (map then unmap): installed %" PRIu64 " cleared %" PRIu64 " flushes %u", (uint64_t)r.pages_installed,
		      (uint64_t)r.pages_cleared, r.flushes);
		CHECK(try_read(base, NULL) != 0 && try_read(base + (N - 1) * 32 * KIB, NULL) != 0, "nothing is left mapped");
		free(ops);
	}

	/* --- what the VMA refuses ------------------------------------------------------------------------------- */
	CHECK(map1(fd, A, PIECE, 0, AMMWIN_PROT_RW, mode, NULL) == 0, "piece A mapped again");
	*(volatile uint8_t*)A = 0xA1;
	CHECK(munmap((void*)(W + 64 * MIB), 2 * MIB) == -1, "partial munmap of the window refused (errno %d)", errno);
	CHECK(mprotect((void*)(W + 64 * MIB), 2 * MIB, PROT_READ) == -1, "partial mprotect refused (errno %d)", errno);
	CHECK(mprotect((void*)W, ST_WIN, PROT_READ) == -1, "mprotect of the whole window refused (errno %d)", errno);
	p = mremap((void*)W, ST_WIN, ST_WIN, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)(W + 8 * GIB));
	CHECK(p == MAP_FAILED, "mremap (move) refused (errno %d)", errno);
	p = mremap((void*)W, ST_WIN, 2 * ST_WIN, 0);
	CHECK(p == MAP_FAILED, "mremap (grow) refused (errno %d)", errno);
	CHECK(madvise((void*)A, PIECE, MADV_DONTNEED) == -1, "madvise(MADV_DONTNEED) refused (errno %d)", errno);
	CHECK(count_maps_lines(W, W + ST_WIN) == 1 && try_read(A, &v) == 0 && v == 0xA1, "still one VMA, piece A intact");
	{
		const int mfd = open("/proc/self/mem", O_RDWR);
		uint8_t   buf[8] = {0};
		ssize_t   n = pread(mfd, buf, sizeof(buf), (off_t)A);
		CHECK(n == 8 && buf[0] == 0xA1, "/proc/self/mem reads a mapped piece (vm_ops->access): %zd bytes", n);
		buf[1] = 0xEE;
		n      = pwrite(mfd, buf, 2, (off_t)A);
		CHECK(n == 2 && ((volatile uint8_t*)A)[1] == 0xEE, "/proc/self/mem writes it: %zd bytes", n);
		n = pread(mfd, buf, sizeof(buf), (off_t)(W + 3 * MIB));
		CHECK(n == -1, "/proc/self/mem on an address with no piece fails (errno %d)", errno);
		close(mfd);
	}
	{
		/* a window mapped read-only: rw pieces are refused */
		const int fd2 = dev_open();
		pool_create(fd2, MIB);
		p = win_map(fd2, W + 4 * GIB, 16 * MIB, PROT_READ);
		CHECK(p != MAP_FAILED && map1(fd2, W + 4 * GIB, PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == -1 && errno == EACCES, "rw piece in a PROT_READ window: EACCES");
		CHECK(map1(fd2, W + 4 * GIB, PAGE, 0, AMMWIN_PROT_RO, mode, NULL) == 0 && try_read(W + 4 * GIB, NULL) == 0 && try_write(W + 4 * GIB, 1) != 0,
		      "ro piece in a PROT_READ window works, a write faults");
		/* the other file's window is not this file's */
		CHECK(map1(fd, W + 4 * GIB, PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == -1 && errno == ENXIO, "a batch on file 1 aimed at file 2's window: ENXIO");
		munmap((void*)(W + 4 * GIB), 16 * MIB);
		close(fd2);
	}

	/* --- fork ----------------------------------------------------------------------------------------------- */
	{
		fflush(stdout);
		const pid_t pid = fork();
		if (pid == 0) {
			int rc = 0;
			rc |= try_read(A, NULL) != 0 ? 0 : 1;                                                 /* the child has no window */
			rc |= (map1(fd, A, PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == -1 && errno == ENXIO) ? 0 : 2; /* and cannot make pieces */
			_exit(rc);
		}
		int status = -1;
		waitpid(pid, &status, 0);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "fork: the child has no window (touch faults, batch gives ENXIO); status 0x%x", status);
		CHECK(try_read(A, &v) == 0 && v == 0xA1 && map1(fd, A + MIB, PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == 0 && *(volatile uint8_t*)(A + MIB) == 0xA1,
		      "after the child's exit the parent's pieces are intact and batches work");
	}

	/* --- other CPUs' TLBs ----------------------------------------------------------------------------------- */
	{
		int       wrong = 0;
		const int stale = stale_check(fd, mode, W, 36 * MIB, 37 * MIB, 500, &wrong);
		CHECK(stale == 0 && wrong == 0, "cross-CPU check, 500 x (unmap, replace, rw->ro): %d stale accesses from the other CPU, %d other errors", stale, wrong);
	}

	/* --- several threads ------------------------------------------------------------------------------------ */
	{
		enum { NW = 4, NP = 2 };
		struct stress s[NW + NP];
		atomic_int    stop = 0;
		cpu_set_t     all;
		CPU_ZERO(&all);
		for (int c = 0; c < 16; c++) {
			CPU_SET(c, &all);
		}
		sched_setaffinity(0, sizeof(all), &all);
		memset(s, 0, sizeof(s));
		for (int i = 0; i < NW + NP; i++) {
			s[i].fd = fd, s[i].idx = i, s[i].mode = mode, s[i].W = W, s[i].stop = &stop;
			pthread_create(&s[i].th, NULL, i < NW ? stress_worker : stress_prober, &s[i]);
		}
		usleep(700 * 1000);
		atomic_store(&stop, 1);
		uint64_t iters = 0, errs = 0, ebusy = 0, derr = 0, probes = 0;
		int      le = 0;
		for (int i = 0; i < NW + NP; i++) {
			pthread_join(s[i].th, NULL);
			if (i < NW) {
				iters += s[i].iters, errs += s[i].errs, ebusy += s[i].ebusy, derr += s[i].data_errs;
				le = s[i].last_errno ? s[i].last_errno : le;
			} else {
				probes += s[i].iters;
			}
		}
		CHECK(errs == 0 && derr == 0, "4 mapping threads + 2 probing threads, 0.7 s: %" PRIu64 " rounds, %" PRIu64 " probes, %" PRIu64 " ioctl errors (last errno %d), %" PRIu64
		                              " data errors, %" PRIu64 " EBUSY",
		      iters, probes, errs, le, derr, ebusy);
		CHECK(unmap1(fd, W + ST_SHARED_VA, ST_SHARED_LEN, mode, NULL) == 0 && try_read(W + ST_SHARED_VA + 5 * PAGE, NULL) != 0, "shared region unmapped in one op of 32 MiB");
	}

	/* --- counters ------------------------------------------------------------------------------------------- */
	CHECK(ioctl(fd, AMMWIN_IOC_STATS, &st) == 0 && st.batch_calls > 0 && st.ops >= st.batch_calls / 2 && st.pages_installed > 0 && st.pages_cleared > 0 &&
	          st.pool_blocks_allocated == 3 && st.pool_bytes_allocated == ST_POOL && st.flushes == st.zap_calls + st.ipi_rounds,
	      "STATS: calls %" PRIu64 " ops %" PRIu64 " installed %" PRIu64 " cleared %" PRIu64 " replaced %" PRIu64 " zap_calls %" PRIu64 " ipi_rounds %" PRIu64 " (full %" PRIu64
	      ") ipi_cpus %" PRIu64 " pool %" PRIu64 " KiB in %" PRIu64 " blocks",
	      (uint64_t)st.batch_calls, (uint64_t)st.ops, (uint64_t)st.pages_installed, (uint64_t)st.pages_cleared, (uint64_t)st.pages_replaced, (uint64_t)st.zap_calls,
	      (uint64_t)st.ipi_rounds, (uint64_t)st.ipi_full, (uint64_t)st.ipi_cpus, (uint64_t)st.pool_bytes_allocated / 1024, (uint64_t)st.pool_blocks_allocated);
	CHECK(ipi ? st.zap_calls == 0 : st.ipi_rounds == 0, "only this mode's flush path ran");

	/* --- window and file life cycle ------------------------------------------------------------------------- */
	CHECK(munmap((void*)W, ST_WIN) == 0, "munmap of the whole window with pieces mapped");
	CHECK(try_read(A, NULL) != 0, "the window is gone");
	CHECK(ioctl(fd, AMMWIN_IOC_INFO, &info) == 0 && info.window_start == 0, "INFO: no window");
	p = win_map(fd, W + 2 * GIB, 64 * MIB, PROT_READ | PROT_WRITE);
	CHECK(p != MAP_FAILED, "a new window on the same file, other address and size");
	CHECK(map1(fd, W + 2 * GIB, PAGE, 0, AMMWIN_PROT_RW, mode, NULL) == 0 && try_read(W + 2 * GIB, &v) == 0 && v == 0xA1, "the pool kept its data across the window change");
	CHECK(close(fd) == 0, "close(fd) with the window and a piece still mapped");
	CHECK(try_read(W + 2 * GIB, &v) == 0 && v == 0xA1 && try_write(W + 2 * GIB, 0xA2) == 0, "the piece stays usable after close (the VMA holds the file)");
	CHECK(munmap((void*)(W + 2 * GIB), 64 * MIB) == 0, "munmap: last reference, the pool is freed");

	{
		fflush(stdout);
		pid_t pid = fork();
		if (pid == 0) { /* exit with everything mapped */
			const int cfd = dev_open();
			if (cfd < 0 || pool_create(cfd, 64 * MIB) != 0 || win_map(cfd, W, GIB, PROT_READ | PROT_WRITE) == MAP_FAILED) {
				_exit(1);
			}
			for (unsigned i = 0; i < 64; i++) {
				if (map1(cfd, W + i * 3 * MIB, MIB, i * MIB, AMMWIN_PROT_RW, mode, NULL) != 0) {
					_exit(2);
				}
				memset((void*)(W + i * 3 * MIB), (int)i, MIB);
			}
			_exit(0);
		}
		int status = -1;
		waitpid(pid, &status, 0);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "a process that exits with 64 MiB of pieces mapped: status 0x%x", status);

		int pfd[2];
		if (pipe(pfd) != 0) {
			pfd[0] = pfd[1] = -1;
		}
		pid = fork();
		if (pid == 0) { /* killed in the middle of batches */
			const int cfd = dev_open();
			if (cfd < 0 || pool_create(cfd, 64 * MIB) != 0 || win_map(cfd, W, GIB, PROT_READ | PROT_WRITE) == MAP_FAILED) {
				_exit(1);
			}
			struct ammwin_op ops[64];
			if (write(pfd[1], "r", 1) != 1) {
				_exit(3);
			}
			for (uint64_t it = 0;; it++) {
				for (unsigned i = 0; i < 64; i++) {
					ops[i] = (struct ammwin_op) {.va = W + ((it + i) % 256) * 3 * MIB, .len = MIB, .pool_offset = i * MIB,
					                             .op = (it & 1) ? AMMWIN_OP_UNMAP : AMMWIN_OP_MAP, .prot = (it & 1) ? 0 : AMMWIN_PROT_RW};
				}
				if (batch(cfd, ops, 64, mode, NULL) != 0) {
					_exit(2);
				}
			}
		}
		char c = 0;
		if (read(pfd[0], &c, 1) != 1) {
			c = 0;
		}
		usleep(100 * 1000);
		kill(pid, SIGKILL);
		status = -1;
		waitpid(pid, &status, 0);
		CHECK(c == 'r' && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "a process killed while it runs batches: status 0x%x", status);
		close(pfd[0]);
		close(pfd[1]);
	}
}

static int run_selftest(void) {
	struct ammwin_info info;
	const int          fd = dev_open();
	if (fd < 0) {
		perror("open /dev/ammwin");
		return 2;
	}
	if (ioctl(fd, AMMWIN_IOC_INFO, &info) != 0) {
		perror("AMMWIN_IOC_INFO");
		return 2;
	}
	close(fd);
	printf("ammwin uapi %u, caps 0x%x (ipi flush %s, noflush %s), max_ops %u, flush_ceiling %u pages, block %" PRIu64 " MiB\n", info.version, info.caps,
	       (info.caps & AMMWIN_CAP_IPI_FLUSH) ? "yes" : "no", (info.caps & AMMWIN_CAP_NOFLUSH) ? "yes" : "no", info.max_ops, info.flush_ceiling,
	       (uint64_t)(info.block_size / MIB));
	selftest_mode(AMMWIN_FLUSH_ZAP, &info);
	if (info.caps & AMMWIN_CAP_IPI_FLUSH) {
		selftest_mode(AMMWIN_FLUSH_IPI_OP, &info);
		selftest_mode(AMMWIN_FLUSH_IPI_BATCH, &info);
	} else {
		printf("IPI flush modes not offered by the module: not tested\n");
	}
	printf("self-test: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail != 0;
}

/* The control for the cross-CPU check: without any flush it must see stale accesses. */
static int run_stale_control(void) {
	struct ammwin_info info;
	const int          fd = dev_open();
	int                wrong = 0;
	if (fd < 0 || ioctl(fd, AMMWIN_IOC_INFO, &info) != 0) {
		perror("/dev/ammwin");
		return 2;
	}
	if (!(info.caps & AMMWIN_CAP_NOFLUSH)) {
		printf("stale-control: the module was not loaded with unsafe_noflush=1\n");
		return 2;
	}
	if (pool_create(fd, 40 * MIB) != 0 || win_map(fd, WIN_BASE, ST_WIN, PROT_READ | PROT_WRITE) == MAP_FAILED) {
		perror("setup");
		return 2;
	}
	const int stale = stale_check(fd, AMMWIN_FLUSH_NONE, WIN_BASE, 36 * MIB, 37 * MIB, 500, &wrong);
	printf("stale-control (no flush at all), 500 x (unmap, replace, rw->ro) = 1500 checks: %d stale accesses seen by the other CPU, %d other errors\n", stale, wrong);
	printf("%s\n", stale > 0 ? "control ok: the check detects a missing flush" : "control FAILED: the check cannot see a missing flush");
	munmap((void*)WIN_BASE, ST_WIN);
	close(fd);
	return stale > 0 ? 0 : 1;
}

/* ------------------------------------------------------------------------------------------------------------
 * Real sizes
 * ---------------------------------------------------------------------------------------------------------- */
#define REAL_WIN  (24986 * MIB) /* 24.4 GiB */
#define REAL_POOL (6236 * MIB)

static int run_real(unsigned mode) {
	const uint64_t W = WIN_BASE, avail = meminfo_kib("MemAvailable") / 1024;
	printf("== real sizes, flush mode %s: window %" PRIu64 " MiB, pool %" PRIu64 " MiB, MemAvailable %" PRIu64 " MiB ==\n", mode_name(mode), (uint64_t)(REAL_WIN / MIB),
	       (uint64_t)(REAL_POOL / MIB), avail);
	if (avail < REAL_POOL / MIB + 3072) {
		printf("not run: it would leave less than 3 GiB available\n");
		return 2;
	}
	const int fd = dev_open();
	if (fd < 0) {
		perror("open");
		return 2;
	}
	CHECK(pool_create(fd, REAL_POOL) == 0, "pool created (no pages yet)");
	CHECK(win_map(fd, W, REAL_WIN, PROT_READ | PROT_WRITE) == (void*)W, "window mapped");
	CHECK(count_maps_lines(W, W + REAL_WIN) == 1, "one VMA");

	const unsigned    n      = (unsigned)((REAL_POOL + AMMWIN_BLOCK_SIZE - 1) / AMMWIN_BLOCK_SIZE); /* 390 pieces of 16 MiB */
	const uint64_t    stride = 64 * MIB;                                                             /* 390 * 64 MiB = 24960 MiB */
	struct ammwin_op* ops    = calloc(2 * n, sizeof(*ops));
	struct ammwin_batch r;
	for (unsigned i = 0; i < n; i++) {
		const uint64_t off = (uint64_t)i * AMMWIN_BLOCK_SIZE, len = REAL_POOL - off < AMMWIN_BLOCK_SIZE ? REAL_POOL - off : AMMWIN_BLOCK_SIZE;
		ops[i] = (struct ammwin_op) {.va = W + i * stride, .len = len, .pool_offset = off, .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW};
	}
	uint64_t t0 = now_ns();
	int      rc = batch(fd, ops, n, mode, &r);
	uint64_t t1 = now_ns();
	CHECK(rc == 0 && r.ops_done == n && r.pages_installed == REAL_POOL / PAGE,
	      "%u MAPs of 16 MiB in one call, first use of every block: %.1f ms (%.2f ms per block, allocation and zeroing included), installed %" PRIu64 ", errno %d", n,
	      (double)(t1 - t0) / 1e6, (double)(t1 - t0) / 1e6 / n, (uint64_t)r.pages_installed, rc ? errno : 0);
	if (rc != 0) {
		munmap((void*)W, REAL_WIN);
		close(fd);
		free(ops);
		return 1;
	}
	printf("        MemAvailable now %" PRIu64 " MiB\n", meminfo_kib("MemAvailable") / 1024);
	uint64_t f0 = minflt();
	t0          = now_ns();
	for (unsigned i = 0; i < n; i++) {
		for (uint64_t o = 0; o < ops[i].len; o += PAGE) {
			*(volatile uint64_t*)(ops[i].va + o) = ops[i].pool_offset + o + 1;
		}
	}
	t1 = now_ns();
	CHECK(minflt() - f0 == 0, "one write to each of the %" PRIu64 " pages: %" PRIu64 " page faults, %.0f ms", (uint64_t)(REAL_POOL / PAGE), minflt() - f0, (double)(t1 - t0) / 1e6);

	/* every pool page a second time, 32 MiB further */
	for (unsigned i = 0; i < n; i++) {
		ops[n + i]    = ops[i];
		ops[n + i].va = ops[i].va + 32 * MIB;
		ops[n + i].prot = AMMWIN_PROT_RO;
	}
	t0 = now_ns();
	rc = batch(fd, ops + n, n, mode, &r);
	t1 = now_ns();
	CHECK(rc == 0 && r.pages_installed == REAL_POOL / PAGE, "the whole pool again as read-only aliases, blocks exist: %.1f ms for %" PRIu64 " PTEs (%.1f ns per PTE)",
	      (double)(t1 - t0) / 1e6, (uint64_t)r.pages_installed, (double)(t1 - t0) / (double)r.pages_installed);
	bool ok = true;
	f0      = minflt();
	for (unsigned i = 0; i < n; i++) {
		for (uint64_t o = 0; o < ops[i].len; o += PAGE) {
			ok = ok && *(volatile uint64_t*)(ops[n + i].va + o) == ops[i].pool_offset + o + 1;
		}
	}
	CHECK(ok && minflt() - f0 == 0, "every alias page shows its pool page's value, %" PRIu64 " page faults", minflt() - f0);
	CHECK(try_write(ops[n].va, 1) != 0, "the aliases are read-only");
	struct ammwin_stats st;
	ioctl(fd, AMMWIN_IOC_STATS, &st);
	CHECK(st.pool_bytes_allocated == REAL_POOL, "pool allocated: %" PRIu64 " MiB in %" PRIu64 " blocks", (uint64_t)(st.pool_bytes_allocated / MIB), (uint64_t)st.pool_blocks_allocated);

	for (unsigned i = 0; i < 2 * n; i++) {
		ops[i].op   = AMMWIN_OP_UNMAP;
		ops[i].prot = 0;
	}
	t0 = now_ns();
	rc = batch(fd, ops, 2 * n, mode, &r);
	t1 = now_ns();
	CHECK(rc == 0 && r.pages_cleared == 2 * (REAL_POOL / PAGE), "%u UNMAPs in one call: %.1f ms, cleared %" PRIu64 ", flushes %u", 2 * n, (double)(t1 - t0) / 1e6,
	      (uint64_t)r.pages_cleared, r.flushes);
	bool gone = true;
	for (unsigned i = 0; i < 2 * n; i += 7) {
		gone = gone && try_read(ops[i].va, NULL) != 0 && try_read(ops[i].va + ops[i].len - PAGE, NULL) != 0;
	}
	CHECK(gone, "everything faults again");
	/* one op that spans the whole window */
	t0 = now_ns();
	rc = unmap1(fd, W, REAL_WIN, mode, &r);
	t1 = now_ns();
	CHECK(rc == 0, "one UNMAP of the whole empty window: %.1f ms", (double)(t1 - t0) / 1e6);
	t0 = now_ns();
	munmap((void*)W, REAL_WIN);
	close(fd);
	t1 = now_ns();
	printf("        munmap + close (frees the pool): %.0f ms, MemAvailable %" PRIu64 " MiB\n", (double)(t1 - t0) / 1e6, meminfo_kib("MemAvailable") / 1024);
	free(ops);
	return g_fail != 0;
}

/* ------------------------------------------------------------------------------------------------------------
 * Micro-benchmark
 * ---------------------------------------------------------------------------------------------------------- */
#define WS_PAGES 64
#define NPROBE   64

struct spin {
	pthread_t      th;
	int            idx, cpu;
	_Atomic uint64_t iters, segv;
} __attribute__((aligned(64)));

static struct spin*      g_spin;
static int               g_nspin;
static atomic_int        g_stop;
static _Atomic uintptr_t g_probe[NPROBE];

static void* spinner(void* arg) {
	struct spin* s = arg;
	pin_cpu(s->cpu);
	uint8_t* ws = aligned_alloc(PAGE, WS_PAGES * PAGE);
	memset(ws, 1, WS_PAGES * PAGE);
	volatile uint64_t sum = 0;
	if (sigsetjmp(t_jmp, 0) != 0) {
		/* a read of a piece the mapper unmapped meanwhile: counted, the loop goes on */
		atomic_fetch_add_explicit(&s->segv, 1, memory_order_relaxed);
	}
	t_guard     = 1;
	uint64_t it = atomic_load_explicit(&s->iters, memory_order_relaxed);
	while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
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
	(void)sum;
	free(ws);
	return NULL;
}

static uint64_t spin_iters(void) {
	uint64_t n = 0;
	for (int i = 0; i < g_nspin; i++) {
		n += atomic_load_explicit(&g_spin[i].iters, memory_order_relaxed);
	}
	return n;
}

static uint64_t spin_segv(void) {
	uint64_t n = 0;
	for (int i = 0; i < g_nspin; i++) {
		n += atomic_load_explicit(&g_spin[i].segv, memory_order_relaxed);
	}
	return n;
}

static int cmp_u32(const void* a, const void* b) {
	const uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
	return x < y ? -1 : x > y;
}

enum { K_AMMWIN, K_MEMFD, K_MEMFD_POPULATE };

struct bcfg {
	const char* name;
	int         kind;
	unsigned    mode;
	unsigned    k;
	bool        mixed; /* K unmaps and K maps in one call */
};

struct bench {
	int      fd, memfd;
	uint64_t piece, nslot, npool, live;
	uint64_t va_base;   /* ammwin pieces */
	uint64_t mva_base;  /* memfd pieces */
	uint64_t cycles;
	double   calib_rate;
};

static inline uint64_t b_va(const struct bench* b, const struct bcfg* c, uint64_t id) {
	return (c->kind == K_AMMWIN ? b->va_base : b->mva_base) + (id % b->nslot) * b->piece;
}
static inline uint64_t b_off(const struct bench* b, uint64_t id) {
	return (id % b->npool) * b->piece;
}

/* Maps ids [first, first+n). Returns ns spent in the mapping syscalls. */
static uint64_t b_map(const struct bench* b, const struct bcfg* c, uint64_t first, unsigned n, struct ammwin_op* ops) {
	uint64_t t0, t1;
	if (c->kind == K_AMMWIN) {
		for (unsigned i = 0; i < n; i++) {
			ops[i] = (struct ammwin_op) {.va = b_va(b, c, first + i), .len = b->piece, .pool_offset = b_off(b, first + i), .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW};
		}
		t0 = now_ns();
		if (batch(b->fd, ops, n, c->mode, NULL) != 0) {
			perror("bench: MAP batch");
			exit(1);
		}
		t1 = now_ns();
		return t1 - t0;
	}
	t0 = now_ns();
	for (unsigned i = 0; i < n; i++) {
		if (mmap((void*)b_va(b, c, first + i), b->piece, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED | (c->kind == K_MEMFD_POPULATE ? MAP_POPULATE : 0), b->memfd,
		         (off_t)b_off(b, first + i)) == MAP_FAILED) {
			perror("bench: mmap");
			exit(1);
		}
	}
	t1 = now_ns();
	return t1 - t0;
}

static uint64_t b_unmap(const struct bench* b, const struct bcfg* c, uint64_t first, unsigned n, struct ammwin_op* ops) {
	uint64_t t0, t1;
	if (c->kind == K_AMMWIN) {
		for (unsigned i = 0; i < n; i++) {
			ops[i] = (struct ammwin_op) {.va = b_va(b, c, first + i), .len = b->piece, .op = AMMWIN_OP_UNMAP};
		}
		t0 = now_ns();
		if (batch(b->fd, ops, n, c->mode, NULL) != 0) {
			perror("bench: UNMAP batch");
			exit(1);
		}
		t1 = now_ns();
		return t1 - t0;
	}
	t0 = now_ns();
	for (unsigned i = 0; i < n; i++) {
		if (mmap((void*)b_va(b, c, first + i), b->piece, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
			perror("bench: placeholder mmap");
			exit(1);
		}
	}
	t1 = now_ns();
	return t1 - t0;
}

static void b_touch(const struct bench* b, const struct bcfg* c, uint64_t first, unsigned n) {
	for (unsigned i = 0; i < n; i++) {
		const volatile uint8_t* p   = (const volatile uint8_t*)b_va(b, c, first + i);
		uint8_t                 sum = 0;
		for (uint64_t o = 0; o < b->piece; o += PAGE) {
			sum += p[o];
		}
		(void)sum;
		atomic_store_explicit(&g_probe[(first + i) & (NPROBE - 1)], (uintptr_t)p, memory_order_relaxed);
	}
}

static void b_unprobe(const struct bench* b, const struct bcfg* c, uint64_t first, unsigned n) {
	for (unsigned i = 0; i < n; i++) {
		uintptr_t want = (uintptr_t)b_va(b, c, first + i);
		atomic_compare_exchange_strong(&g_probe[(first + i) & (NPROBE - 1)], &want, 0);
	}
}

static void bench_one(const struct bench* b, const struct bcfg* c, bool header) {
	const unsigned    K = c->k;
	struct ammwin_op* ops = calloc(2 * K > 512 ? 2 * K : 512, sizeof(*ops));
	const uint64_t    ncall = b->cycles / K;
	uint32_t*         lat_map = calloc(ncall, sizeof(uint32_t));
	uint32_t*         lat_unmap = calloc(ncall, sizeof(uint32_t));
	uint64_t          map_ns = 0, unmap_ns = 0, touch_ns = 0;
	uint64_t          head = 0; /* next id to map; live ids are [head - live, head) */

	/* fill the live set (not timed) */
	for (uint64_t i = 0; i < b->live; i += 64) {
		b_map(b, c, head, 64, ops);
		b_touch(b, c, head, 64);
		head += 64;
	}
	usleep(20 * 1000);

	struct ammwin_stats st0 = {0}, st1 = {0};
	if (c->kind == K_AMMWIN) {
		ioctl(b->fd, AMMWIN_IOC_STATS, &st0);
	}
	const uint64_t tlb0 = irq_line("TLB"), cal0 = irq_line("CAL"), flt0 = minflt(), it0 = spin_iters(), sg0 = spin_segv(), w0 = now_ns();

	for (uint64_t call = 0; call < ncall; call++) {
		const uint64_t oldest = head - b->live;
		uint64_t       t;
		if (c->mixed) {
			/* one call: the K oldest out, K new in */
			b_unprobe(b, c, oldest, K);
			for (unsigned i = 0; i < K; i++) {
				ops[i]     = (struct ammwin_op) {.va = b_va(b, c, oldest + i), .len = b->piece, .op = AMMWIN_OP_UNMAP};
				ops[K + i] = (struct ammwin_op) {.va = b_va(b, c, head + i), .len = b->piece, .pool_offset = b_off(b, head + i), .op = AMMWIN_OP_MAP, .prot = AMMWIN_PROT_RW};
			}
			const uint64_t t0 = now_ns();
			if (batch(b->fd, ops, 2 * K, c->mode, NULL) != 0) {
				perror("bench: mixed batch");
				exit(1);
			}
			t = now_ns() - t0;
			map_ns += t / 2;
			unmap_ns += t - t / 2;
			lat_map[call] = lat_unmap[call] = (uint32_t)(t / 2);
		} else {
			t = b_map(b, c, head, K, ops);
			map_ns += t;
			lat_map[call] = (uint32_t)t;
		}
		const uint64_t t0 = now_ns();
		b_touch(b, c, head, K);
		touch_ns += now_ns() - t0;
		head += K;
		if (!c->mixed) {
			b_unprobe(b, c, oldest, K);
			t = b_unmap(b, c, oldest, K, ops);
			unmap_ns += t;
			lat_unmap[call] = (uint32_t)t;
		}
	}

	const uint64_t w1 = now_ns(), tlb1 = irq_line("TLB"), cal1 = irq_line("CAL"), flt1 = minflt(), it1 = spin_iters(), sg1 = spin_segv();
	if (c->kind == K_AMMWIN) {
		ioctl(b->fd, AMMWIN_IOC_STATS, &st1);
	}
	/* drain */
	memset(g_probe, 0, sizeof(g_probe));
	for (uint64_t id = head - b->live; id < head; id += 64) {
		b_unmap(b, c, id, 64, ops);
	}

	const double n = (double)(ncall * K);
	qsort(lat_map, ncall, sizeof(uint32_t), cmp_u32);
	qsort(lat_unmap, ncall, sizeof(uint32_t), cmp_u32);
	const double rate = (double)(it1 - it0) / ((double)(w1 - w0) / 1e9);
	if (header) {
		printf("%-22s %4s | %8s %8s %8s | %8s %8s %8s | %8s | %7s %7s %7s | %7s %7s | %6s %6s\n", "config", "K", "map_us", "p50", "p99", "unmap_us", "p50", "p99", "pair_us",
		       "TLB/cyc", "CAL/cyc", "flt/cyc", "flush/c", "cpus/fl", "touch", "spin");
	}
	const double flushes = (double)(st1.flushes - st0.flushes);
	printf("%-22s %4u | %8.2f %8.2f %8.2f | %8.2f %8.2f %8.2f | %8.2f | %7.2f %7.2f %7.2f | %7.3f %7.1f | %6.2f %6.3f", c->name, K, (double)map_ns / n / 1e3,
	       (double)lat_map[ncall / 2] / K / 1e3, (double)lat_map[ncall * 99 / 100] / K / 1e3, (double)unmap_ns / n / 1e3, (double)lat_unmap[ncall / 2] / K / 1e3,
	       (double)lat_unmap[ncall * 99 / 100] / K / 1e3, (double)(map_ns + unmap_ns) / n / 1e3, (double)(tlb1 - tlb0) / n, (double)(cal1 - cal0) / n, (double)(flt1 - flt0) / n,
	       flushes / n, flushes > 0 ? (double)(st1.ipi_cpus - st0.ipi_cpus) / flushes : 0.0, (double)touch_ns / n / 1e3, b->calib_rate > 0 ? rate / b->calib_rate : 0.0);
	if (sg1 - sg0) {
		printf("  spin_faults=%" PRIu64, sg1 - sg0);
	}
	printf("\n");
	fflush(stdout);
	free(ops);
	free(lat_map);
	free(lat_unmap);
}

static int run_bench(uint64_t cycles, uint64_t piece, int threads, bool real_window) {
	struct bench       b = {.piece = piece, .cycles = cycles, .live = 256};
	struct ammwin_info info;
	const uint64_t     W = WIN_BASE;
	const long         ncpu = sysconf(_SC_NPROCESSORS_ONLN);
	const uint64_t     span = 2 * GIB, pool_used = GIB;

	b.nslot = span / piece;
	b.npool = pool_used / piece;
	if (b.live % 64 != 0 || b.live * 2 > b.npool) {
		fprintf(stderr, "bench: piece too large\n");
		return 2;
	}
	b.fd = dev_open();
	if (b.fd < 0 || ioctl(b.fd, AMMWIN_IOC_INFO, &info) != 0) {
		perror("/dev/ammwin");
		return 2;
	}
	const uint64_t win = real_window ? REAL_WIN : 4 * GIB, pool = real_window ? REAL_POOL : 2 * GIB;
	if (pool_create(b.fd, pool) != 0 || win_map(b.fd, W, win, PROT_READ | PROT_WRITE) == MAP_FAILED) {
		perror("bench: pool/window");
		return 2;
	}
	b.va_base  = W + GIB;
	b.mva_base = W + 40 * GIB;
	b.memfd    = memfd_create("ammwin-bench", MFD_CLOEXEC);
	if (b.memfd < 0 || ftruncate(b.memfd, (off_t)pool_used) != 0 ||
	    mmap((void*)b.mva_base, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
		perror("bench: memfd");
		return 2;
	}
	{ /* give the memfd its pages */
		uint8_t* m = mmap(NULL, pool_used, PROT_READ | PROT_WRITE, MAP_SHARED, b.memfd, 0);
		for (uint64_t o = 0; o < pool_used; o += PAGE) {
			m[o] = 1;
		}
		munmap(m, pool_used);
	}

	printf("== micro-benchmark ==\n");
	printf("piece %" PRIu64 " KiB (%" PRIu64 " pages), %" PRIu64 " map+unmap cycles per row, %" PRIu64 " pieces live, addresses cycle through %" PRIu64 " MiB of a %" PRIu64
	       " MiB window, pool offsets through %" PRIu64 " MiB of a %" PRIu64 " MiB pool\n",
	       (uint64_t)(piece / KIB), (uint64_t)(piece / PAGE), cycles, b.live, (uint64_t)(span / MIB), (uint64_t)(win / MIB), (uint64_t)(pool_used / MIB), (uint64_t)(pool / MIB));

	/* warm-up: every slot once, so that pool blocks and page tables exist (as in a game that has run for a while) */
	{
		struct ammwin_op* ops = calloc(512, sizeof(*ops));
		const struct bcfg wc  = {.kind = K_AMMWIN, .mode = AMMWIN_FLUSH_ZAP};
		uint64_t          t   = 0;
		for (uint64_t id = 0; id < b.nslot; id += 256) {
			t += b_map(&b, &wc, id, 256, ops);
			b_unmap(&b, &wc, id, 256, ops);
		}
		printf("warm-up: %" PRIu64 " pieces mapped once (first use of %" PRIu64 " pool blocks and of the page tables): %.1f us per map\n", b.nslot,
		       (uint64_t)(pool_used / AMMWIN_BLOCK_SIZE), (double)t / (double)b.nslot / 1e3);
		free(ops);
	}

	g_nspin = threads > ncpu - 1 ? (int)ncpu - 1 : threads;
	g_spin  = aligned_alloc(64, sizeof(struct spin) * (size_t)(g_nspin > 0 ? g_nspin : 1));
	memset(g_spin, 0, sizeof(struct spin) * (size_t)(g_nspin > 0 ? g_nspin : 1));
	pin_cpu((int)ncpu - 1);
	for (int i = 0; i < g_nspin; i++) {
		g_spin[i].idx = i;
		g_spin[i].cpu = i;
		pthread_create(&g_spin[i].th, NULL, spinner, &g_spin[i]);
	}
	{ /* calibration: the mapper computes, nothing is mapped */
		usleep(100 * 1000);
		const uint64_t    i0 = spin_iters(), t0 = now_ns(), tlb0 = irq_line("TLB"), cal0 = irq_line("CAL");
		volatile uint64_t x = 0;
		while (now_ns() - t0 < 500ull * 1000 * 1000) {
			x += now_ns();
		}
		(void)x;
		const double dt = (double)(now_ns() - t0) / 1e9;
		b.calib_rate    = (double)(spin_iters() - i0) / dt;
		printf("%d spinner threads pinned to CPUs 0..%d, mapper on CPU %ld; background: TLB irq %.0f/s, CAL irq %.0f/s; spinner rate %.2f M iterations/s\n", g_nspin,
		       g_nspin - 1, ncpu - 1, (double)(irq_line("TLB") - tlb0) / dt, (double)(irq_line("CAL") - cal0) / dt, b.calib_rate / 1e6);
	}
	printf("columns: map_us/unmap_us = time in the mapping syscalls per piece (mean, median, p99 of the per-call time divided by K); pair_us = map + unmap;\n"
	       "         TLB/cyc, CAL/cyc = /proc/interrupts deltas per cycle (whole machine, one count per CPU reached); flt/cyc = minor faults per cycle (process);\n"
	       "         flush/c = module flush events per cycle, cpus/fl = CPUs addressed per IPI round; touch = us to read one byte of every page of a new piece;\n"
	       "         spin = spinner throughput relative to calibration\n");

	static const struct bcfg cfgs[] = {
	    {"memfd mmap+placeholder", K_MEMFD, 0, 1, false},
	    {"memfd MAP_POPULATE", K_MEMFD_POPULATE, 0, 1, false},
	    {"zap (kernel flush)", K_AMMWIN, AMMWIN_FLUSH_ZAP, 1, false},
	    {"zap (kernel flush)", K_AMMWIN, AMMWIN_FLUSH_ZAP, 8, false},
	    {"zap (kernel flush)", K_AMMWIN, AMMWIN_FLUSH_ZAP, 32, false},
	    {"zap (kernel flush)", K_AMMWIN, AMMWIN_FLUSH_ZAP, 128, false},
	    {"ipi per op", K_AMMWIN, AMMWIN_FLUSH_IPI_OP, 1, false},
	    {"ipi per op", K_AMMWIN, AMMWIN_FLUSH_IPI_OP, 8, false},
	    {"ipi per op", K_AMMWIN, AMMWIN_FLUSH_IPI_OP, 32, false},
	    {"ipi per op", K_AMMWIN, AMMWIN_FLUSH_IPI_OP, 128, false},
	    {"ipi per batch", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 1, false},
	    {"ipi per batch", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 8, false},
	    {"ipi per batch", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 32, false},
	    {"ipi per batch", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 128, false},
	    {"ipi per batch, mixed", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 1, true},
	    {"ipi per batch, mixed", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 8, true},
	    {"ipi per batch, mixed", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 32, true},
	    {"ipi per batch, mixed", K_AMMWIN, AMMWIN_FLUSH_IPI_BATCH, 128, true},
	    {"noflush (unsafe)", K_AMMWIN, AMMWIN_FLUSH_NONE, 1, false},
	    {"noflush (unsafe)", K_AMMWIN, AMMWIN_FLUSH_NONE, 32, false},
	};
	bool first = true;
	for (size_t i = 0; i < sizeof(cfgs) / sizeof(cfgs[0]); i++) {
		const struct bcfg* c = &cfgs[i];
		if (c->kind == K_AMMWIN && (c->mode == AMMWIN_FLUSH_IPI_OP || c->mode == AMMWIN_FLUSH_IPI_BATCH) && !(info.caps & AMMWIN_CAP_IPI_FLUSH)) {
			continue;
		}
		if (c->kind == K_AMMWIN && c->mode == AMMWIN_FLUSH_NONE && !(info.caps & AMMWIN_CAP_NOFLUSH)) {
			continue;
		}
		bench_one(&b, c, first);
		first = false;
	}
	atomic_store(&g_stop, 1);
	for (int i = 0; i < g_nspin; i++) {
		pthread_join(g_spin[i].th, NULL);
	}
	struct ammwin_stats st;
	ioctl(b.fd, AMMWIN_IOC_STATS, &st);
	printf("module totals: calls %" PRIu64 " ops %" PRIu64 " installed %" PRIu64 " cleared %" PRIu64 " zap_calls %" PRIu64 " ipi_rounds %" PRIu64 " (full %" PRIu64 ") pool %" PRIu64
	       " MiB\n",
	       (uint64_t)st.batch_calls, (uint64_t)st.ops, (uint64_t)st.pages_installed, (uint64_t)st.pages_cleared, (uint64_t)st.zap_calls, (uint64_t)st.ipi_rounds,
	       (uint64_t)st.ipi_full, (uint64_t)(st.pool_bytes_allocated / MIB));
	munmap((void*)W, win);
	munmap((void*)b.mva_base, span);
	close(b.memfd);
	close(b.fd);
	return 0;
}

/* ------------------------------------------------------------------------------------------------------------ */
int main(int argc, char** argv) {
	bool     do_self = false, do_real = false, do_bench = false, do_control = false, small = false;
	uint64_t cycles = 20480, piece = 256 * KIB;
	int      threads = 15;
	unsigned real_mode = AMMWIN_FLUSH_ZAP;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--selftest") == 0) {
			do_self = true;
		} else if (strcmp(argv[i], "--real") == 0) {
			do_real = true;
		} else if (strcmp(argv[i], "--real-mode") == 0 && i + 1 < argc) {
			real_mode = (unsigned)atoi(argv[++i]);
		} else if (strcmp(argv[i], "--bench") == 0) {
			do_bench = true;
		} else if (strcmp(argv[i], "--small-window") == 0) {
			small = true;
		} else if (strcmp(argv[i], "--stale-control") == 0) {
			do_control = true;
		} else if (strcmp(argv[i], "--cycles") == 0 && i + 1 < argc) {
			cycles = strtoull(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--piece-kib") == 0 && i + 1 < argc) {
			piece = strtoull(argv[++i], NULL, 0) * KIB;
		} else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc) {
			threads = atoi(argv[++i]);
		} else if (strcmp(argv[i], "--quiet") == 0) {
			g_verbose = 0;
		} else {
			fprintf(stderr, "usage: %s [--selftest] [--real [--real-mode 0|1|2]] [--bench [--cycles N] [--piece-kib K] [--threads T] [--small-window]] [--stale-control] [--quiet]\n",
			        argv[0]);
			return 2;
		}
	}
	if (!do_self && !do_real && !do_bench && !do_control) {
		do_self = true;
	}
	if (piece == 0 || piece % PAGE != 0 || cycles < 1280 || cycles % 1280 != 0) {
		fprintf(stderr, "--piece-kib must be a multiple of 4, --cycles a multiple of 1280\n");
		return 2;
	}
	{ /* a shell started over SSH on this box is SCHED_IDLE: measure as a normal task */
		struct sched_param sp = {0};
		const int          before = sched_getscheduler(0);
		const int          rc = sched_setscheduler(0, SCHED_OTHER, &sp);
		printf("scheduling policy: was %d, now %d (0 = SCHED_OTHER)%s\n", before, sched_getscheduler(0), rc != 0 ? " [could not change]" : "");
	}
	install_fault_handler();
	int rc = 0;
	if (do_self) {
		rc |= run_selftest();
	}
	if (do_control) {
		rc |= run_stale_control();
	}
	if (do_real) {
		rc |= run_real(real_mode);
		printf("real sizes: %d passed, %d failed (totals)\n", g_pass, g_fail);
	}
	if (do_bench) {
		rc |= run_bench(cycles, piece, threads, !small);
	}
	return rc;
}
