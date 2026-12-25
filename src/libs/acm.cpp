#include "libs/acm.h"

#include "common/assert.h"
#include "common/deviceThread.h"
#include "common/liveFlags.h"
#include "common/soundStats.h"
#include "common/threads.h"
#include "libs/errno.h"
#include "libs/libs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <pthread.h>
#include <sys/mman.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#endif

namespace Libs::Audio {

namespace Acm {

LIB_NAME("Acm", "Acm");

struct AcmBatchInfo {
	void*  buffer;
	size_t offset;
	size_t buffer_size;
};

struct AcmBatchError {
	uint32_t reserved[8];
};

static std::atomic_uint32_t g_acm_next_context {1};
static std::atomic_uint32_t g_acm_next_batch {1};
static std::atomic_int32_t  g_acm_contexts {0}; // contexts made and not destroyed

static void acm_advance_batch(AcmBatchInfo* info, size_t bytes) {
	if (info == nullptr || info->buffer == nullptr || info->buffer_size == 0) {
		return;
	}

	info->offset = std::min(info->buffer_size, info->offset + bytes);
}

// ---- Convolution reverb ------------------------------------------------------------------------------------------
// The structures are the ones AnyPS5 (github.com/boykopovar/AnyPS5, GPL-2.0, core/libs/SceTypes.hpp and
// core/libs/prx/libSceAcm/Export.cpp) read out of libSceAcm.sprx, firmware 13.40. That library only encodes jobs for
// the console's audio DSP; what the DSP computes is not documented. Here a job runs when its batch starts, on that thread:
//   sceAcm_FFT (real, forward)       keeps each block's samples in the output slot (the slots are read back by this
//                                    library alone, so their content is ours to choose; a block fits every format);
//   sceAcm_ConvReverb_SharedInput    puts the new input block in the history ring at the block the real library
//                                    moves to, and writes to each output the last `blockSize` samples of the
//                                    uniformly partitioned convolution of the history with the filter's blocks.
// The open-world title sends the sound of phone calls and of boomboxes through it; with the jobs as no-ops both are silent.
struct AcmReverbBuffer {
	void*       samples;
	const void* block_metadata;
};
struct AcmReverbInput {
	uint32_t                      block_size;
	uint32_t                      block_count;
	uint32_t                      channel_count;
	uint32_t                      sample_format; // 0: 8 bytes a sample in a slot, 1: 4
	uint32_t                      current_block;
	uint32_t                      available_blocks;
	const AcmReverbBuffer* const* history;
	const void* const*            input_channels;
};
struct AcmReverbFilter {
	uint32_t                      block_size;
	uint32_t                      block_count;
	uint32_t                      channel_count;
	uint32_t                      sample_format;
	const void*                   block_metadata;
	const AcmReverbBuffer* const* channels;
};
// AnyPS5 names the two pointer arrays `samples` and `workspace`, in that order. The open-world title points them 1024 bytes apart into
// one 2048-byte buffer a channel and plays the second: with a test tone in each, only the one behind `workspace` was
// heard. The DSP presumably leaves its whole inverse transform there, the finished block in the upper half.
struct AcmReverbOutput {
	uint32_t     block_size;
	uint32_t     channel_count;
	void* const* transform; // (`samples` in AnyPS5)
	void* const* samples;   // (`workspace` in AnyPS5): what the title plays
};

static bool acm_pointer(const void* p) {
	const auto v = reinterpret_cast<uintptr_t>(p);
	return v >= 0x10000 && v < 0x800000000000ull && (v & 3u) == 0;
}

// Radix-2 complex FFT, in place, with each stage's twiddles in a row of their own (no strided table walk): stage
// len = 2, 4, ... n has its len / 2 twiddles at [len / 2, len). The swaps of the bit reversal are listed once; the
// stages of length 2 and 4 take no multiplies; with AVX2 and FMA the stage of length 8 runs 4 wide and the longer ones
// 8 wide (txjc, superkeka dev d6185979).
struct AcmComplexFft {
	uint32_t                                   n = 0;
	std::vector<std::pair<uint32_t, uint32_t>> swaps;
	std::vector<float>                         cosine, sine, neg_sine; // (neg_sine: the inverse's)
	explicit AcmComplexFft(uint32_t size): n(size), cosine(size, 0.0f), sine(size, 0.0f), neg_sine(size, 0.0f) {
		uint32_t bits = 0;
		while ((1u << bits) < n) {
			bits++;
		}
		swaps.reserve(n / 2);
		for (uint32_t i = 0; i < n; i++) {
			uint32_t r = 0;
			for (uint32_t b = 0; b < bits; b++) {
				r |= ((i >> b) & 1u) << (bits - 1 - b);
			}
			if (r > i) {
				swaps.emplace_back(i, r);
			}
		}
		for (uint32_t len = 2; len <= n; len <<= 1) {
			const uint32_t half = len / 2;
			for (uint32_t k = 0; k < half; k++) {
				const double a      = -2.0 * 3.14159265358979323846 * k / len;
				const float  s      = static_cast<float>(std::sin(a));
				cosine[half + k]    = static_cast<float>(std::cos(a));
				sine[half + k]      = s;
				neg_sine[half + k]  = -s;
			}
		}
	}
	void Run(float* __restrict re, float* __restrict im, bool inverse) const {
		for (const auto& [i, j]: swaps) {
			std::swap(re[i], re[j]);
			std::swap(im[i], im[j]);
		}
		uint32_t done = 0; // samples the wide form below has taken through the stages of length 2 and 4
#if defined(__AVX2__) && defined(__FMA__)
		// Both stages in registers, two groups of four at a time (intrinsics: the compiler leaves these strided loops scalar).
		// The same sums as the two loops below: a subtraction is the addition of the negated value, to the bit.
		{
			const float  s      = inverse ? -0.0f : 0.0f;
			const __m256 odd    = _mm256_setr_ps(0.0f, -0.0f, 0.0f, -0.0f, 0.0f, -0.0f, 0.0f, -0.0f);
			const __m256 re_neg = _mm256_xor_ps(_mm256_setr_ps(0.0f, 0.0f, -0.0f, -0.0f, 0.0f, 0.0f, -0.0f, -0.0f),
			                                    _mm256_setr_ps(0.0f, s, 0.0f, s, 0.0f, s, 0.0f, s));
			const __m256 im_neg = _mm256_xor_ps(_mm256_setr_ps(0.0f, -0.0f, -0.0f, 0.0f, 0.0f, -0.0f, -0.0f, 0.0f),
			                                    _mm256_setr_ps(0.0f, s, 0.0f, s, 0.0f, s, 0.0f, s));
			for (; done + 8 <= n; done += 8) {
				__m256 r = _mm256_loadu_ps(re + done);
				__m256 i = _mm256_loadu_ps(im + done);
				// [a + b, a - b] of each pair
				r = _mm256_add_ps(_mm256_moveldup_ps(r), _mm256_xor_ps(_mm256_movehdup_ps(r), odd));
				i = _mm256_add_ps(_mm256_moveldup_ps(i), _mm256_xor_ps(_mm256_movehdup_ps(i), odd));
				// [0 1 0 1] and what is added to it: of re [r2 i3 r2 i3], of im [i2 r3 i2 r3], with the signs above
				const __m256 r_hi = _mm256_permute_ps(_mm256_shuffle_ps(r, i, _MM_SHUFFLE(3, 3, 2, 2)), _MM_SHUFFLE(2, 0, 2, 0));
				const __m256 i_hi = _mm256_permute_ps(_mm256_shuffle_ps(i, r, _MM_SHUFFLE(3, 3, 2, 2)), _MM_SHUFFLE(2, 0, 2, 0));
				const __m256 r_lo = _mm256_permute_ps(r, _MM_SHUFFLE(1, 0, 1, 0));
				const __m256 i_lo = _mm256_permute_ps(i, _MM_SHUFFLE(1, 0, 1, 0));
				_mm256_storeu_ps(re + done, _mm256_add_ps(r_lo, _mm256_xor_ps(r_hi, re_neg)));
				_mm256_storeu_ps(im + done, _mm256_add_ps(i_lo, _mm256_xor_ps(i_hi, im_neg)));
			}
		}
#endif
		// Stage len = 2 (twiddle (1, 0)): adds and subtracts.
		for (uint32_t a = done; a + 1 < n; a += 2) {
			const float ar = re[a], ai = im[a];
			const float br = re[a + 1], bi = im[a + 1];
			re[a]     = ar + br;
			im[a]     = ai + bi;
			re[a + 1] = ar - br;
			im[a + 1] = ai - bi;
		}
		// Stage len = 4 (twiddles (1, 0) and (0, -1), the inverse's (0, +1)): no multiplies.
		if (n >= 4) {
			const float sign = inverse ? -1.0f : 1.0f;
			for (uint32_t a = done; a < n; a += 4) {
				const float ar0 = re[a], ai0 = im[a], br0 = re[a + 2], bi0 = im[a + 2];
				re[a]     = ar0 + br0;
				im[a]     = ai0 + bi0;
				re[a + 2] = ar0 - br0;
				im[a + 2] = ai0 - bi0;
				const float ar1 = re[a + 1], ai1 = im[a + 1], tr1 = sign * im[a + 3], ti1 = -sign * re[a + 3];
				re[a + 1] = ar1 + tr1;
				im[a + 1] = ai1 + ti1;
				re[a + 3] = ar1 - tr1;
				im[a + 3] = ai1 - ti1;
			}
		}
		const float* const cos_base = cosine.data();
		const float* const sin_base = inverse ? neg_sine.data() : sine.data();
#if defined(__AVX2__) && defined(__FMA__)
		// Stage len = 8: 4 wide.
		if (n >= 8) {
			const __m128 vc = _mm_loadu_ps(cos_base + 4);
			const __m128 vs = _mm_loadu_ps(sin_base + 4);
			for (uint32_t start = 0; start < n; start += 8) {
				const __m128 vra = _mm_loadu_ps(re + start);
				const __m128 via = _mm_loadu_ps(im + start);
				const __m128 vrb = _mm_loadu_ps(re + start + 4);
				const __m128 vib = _mm_loadu_ps(im + start + 4);
				const __m128 vtr = _mm_fmsub_ps(vrb, vc, _mm_mul_ps(vib, vs));
				const __m128 vti = _mm_fmadd_ps(vrb, vs, _mm_mul_ps(vib, vc));
				_mm_storeu_ps(re + start, _mm_add_ps(vra, vtr));
				_mm_storeu_ps(im + start, _mm_add_ps(via, vti));
				_mm_storeu_ps(re + start + 4, _mm_sub_ps(vra, vtr));
				_mm_storeu_ps(im + start + 4, _mm_sub_ps(via, vti));
			}
		}
		// Stages len >= 16: 8 wide.
		for (uint32_t len = 16; len <= n; len <<= 1) {
			const uint32_t     half = len / 2;
			const float* const tw_c = cos_base + half;
			const float* const tw_s = sin_base + half;
			for (uint32_t start = 0; start < n; start += len) {
				float* const ra = re + start;
				float* const ia = im + start;
				float* const rb = ra + half;
				float* const ib = ia + half;
				for (uint32_t k = 0; k < half; k += 8) {
					const __m256 vc  = _mm256_loadu_ps(tw_c + k);
					const __m256 vs  = _mm256_loadu_ps(tw_s + k);
					const __m256 vra = _mm256_loadu_ps(ra + k);
					const __m256 via = _mm256_loadu_ps(ia + k);
					const __m256 vrb = _mm256_loadu_ps(rb + k);
					const __m256 vib = _mm256_loadu_ps(ib + k);
					const __m256 vtr = _mm256_fmsub_ps(vrb, vc, _mm256_mul_ps(vib, vs));
					const __m256 vti = _mm256_fmadd_ps(vrb, vs, _mm256_mul_ps(vib, vc));
					_mm256_storeu_ps(ra + k, _mm256_add_ps(vra, vtr));
					_mm256_storeu_ps(ia + k, _mm256_add_ps(via, vti));
					_mm256_storeu_ps(rb + k, _mm256_sub_ps(vra, vtr));
					_mm256_storeu_ps(ib + k, _mm256_sub_ps(via, vti));
				}
			}
		}
#else
		for (uint32_t len = 8; len <= n; len <<= 1) {
			const uint32_t          half = len / 2;
			const float* __restrict tc   = cos_base + half;
			const float* __restrict ts   = sin_base + half;
			for (uint32_t start = 0; start < n; start += len) {
				float* __restrict ar = re + start;
				float* __restrict ai = im + start;
				float* __restrict br = re + start + half;
				float* __restrict bi = im + start + half;
				for (uint32_t k = 0; k < half; k++) {
					const float c = tc[k], s = ts[k];
					const float tr = br[k] * c - bi[k] * s, ti = br[k] * s + bi[k] * c;
					br[k] = ar[k] - tr;
					bi[k] = ai[k] - ti;
					ar[k] += tr;
					ai[k] += ti;
				}
			}
		}
#endif
	}
};
// The transform of a real signal of n samples (twice a block: 256 to 2048) through a complex one of n / 2: half the work
// of transforming it as complex. Forward gives bins 0..n/2; Inverse takes them (the rest mirror them) and gives the n
// samples, unnormalized like the complex inverse of n.
struct AcmFftPlan {
	uint32_t              n = 0, half = 0;
	AcmComplexFft         fft;
	std::vector<float>    wr, wi;
	mutable std::vector<float> zr, zi;
	explicit AcmFftPlan(uint32_t size): n(size), half(size / 2), fft(size / 2), wr(size / 2 + 1), wi(size / 2 + 1), zr(size / 2), zi(size / 2) {
		EXIT_IF(half == 0 || (half & (half - 1)) != 0); // Forward's masks need a power of two
		for (uint32_t k = 0; k <= half; k++) {
			const double a = -2.0 * 3.14159265358979323846 * k / n;
			wr[k]          = static_cast<float>(std::cos(a));
			wi[k]          = static_cast<float>(std::sin(a));
		}
	}
	// The loops below are plain ones that the compiler vectorizes: every array through a __restrict pointer of its own, the
	// bins that mirror each other read backwards instead of through a mask, the two bins that mirror themselves apart.
	void Forward(const float* __restrict x, float* __restrict re, float* __restrict im) const {
		float* __restrict zr_p = zr.data();
		float* __restrict zi_p = zi.data();
		for (uint32_t m = 0; m < half; m++) {
			zr_p[m] = x[2 * static_cast<size_t>(m)];
			zi_p[m] = x[2 * static_cast<size_t>(m) + 1];
		}
		fft.Run(zr_p, zi_p, false);
		// The split step: bin k from the values k and half - k (both modulo half), the same float expressions in the same
		// order for every bin (-ffp-contract=off).
		const float* __restrict wr_p = wr.data();
		const float* __restrict wi_p = wi.data();
		const auto bin = [&](size_t k, size_t a, size_t b) {
			const float er = 0.5f * (zr_p[a] + zr_p[b]), ei = 0.5f * (zi_p[a] - zi_p[b]);
			const float odd_r = 0.5f * (zi_p[a] + zi_p[b]), odd_i = -0.5f * (zr_p[a] - zr_p[b]);
			re[k] = er + wr_p[k] * odd_r - wi_p[k] * odd_i;
			im[k] = ei + wr_p[k] * odd_i + wi_p[k] * odd_r;
		};
		const size_t h = half;
		bin(0, 0, 0);
		for (size_t k = 1; k < h; k++) {
			bin(k, k, h - k);
		}
		bin(h, 0, 0);
	}
	void Inverse(const float* __restrict re, const float* __restrict im, float* __restrict x) const {
		float* __restrict       zr_p = zr.data();
		float* __restrict       zi_p = zi.data();
		const float* __restrict wr_p = wr.data();
		const float* __restrict wi_p = wi.data();
		const size_t            h    = half;
		for (size_t k = 0; k < h; k++) {
			const size_t j  = h - k;
			const float  er = re[k] + re[j], ei = im[k] - im[j];
			const float  dr = re[k] - re[j], di = im[k] + im[j];
			const float  odd_r = dr * wr_p[k] + di * wi_p[k], odd_i = di * wr_p[k] - dr * wi_p[k];
			zr_p[k] = er - odd_i;
			zi_p[k] = ei + odd_r;
		}
		fft.Run(zr_p, zi_p, true);
		for (size_t m = 0; m < h; m++) {
			x[2 * m]     = zr_p[m];
			x[2 * m + 1] = zi_p[m];
		}
	}
};
// Samples of the title's, an infinity or a NaN as 0. True: one of them is not 0.
static bool acm_take_samples(float* __restrict out, const float* __restrict in, size_t count) {
	uint32_t loud = 0; // (not a bool with ||: that is a branch a sample, which cannot be vectorized)
	for (size_t i = 0; i < count; i++) {
		const float v = std::fabs(in[i]) <= std::numeric_limits<float>::max() ? in[i] : 0.0f;
		out[i]        = v;
		loud |= static_cast<uint32_t>(v != 0.0f);
	}
	return loud != 0;
}
static const AcmFftPlan* acm_plan(uint32_t n) { // (under g_acm_conv_mutex)
	static std::unordered_map<uint32_t, AcmFftPlan> plans;
	if (n != 256 && n != 512 && n != 1024 && n != 2048 && n != 4096 && n != 8192) {
		return nullptr;
	}
	auto it = plans.find(n);
	if (it == plans.end()) {
		it = plans.emplace(n, AcmFftPlan(n)).first;
	}
	return &it->second;
}

// The large arrays of the tables below (acm_cache_sweep drops their entries) are pages of their own: freed through the
// C library, the 0.1-0.4 MiB blocks of a dropped entry stayed in the arenas of the threads that made them (a title an
// hour in: 890 MiB of arenas for 210 MiB in use). An array of 64 KiB or more is mapped, and unmapped when it goes.
template <class T>
struct AcmPages {
	using value_type = T;
	static constexpr size_t kMapped = 64u * 1024u;
	AcmPages() noexcept = default;
	template <class U>
	AcmPages(const AcmPages<U>& /*other*/) noexcept {} // NOLINT(google-explicit-constructor)
	T* allocate(size_t n) {
		const size_t bytes = n * sizeof(T);
		if (bytes < kMapped) {
			return static_cast<T*>(::operator new(bytes));
		}
		void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		EXIT_IF(p == MAP_FAILED);
		return static_cast<T*>(p);
	}
	void deallocate(T* p, size_t n) noexcept {
		const size_t bytes = n * sizeof(T);
		if (bytes < kMapped) {
			::operator delete(p);
		} else {
			munmap(p, bytes);
		}
	}
	template <class U>
	bool operator==(const AcmPages<U>& /*other*/) const noexcept {
		return true;
	}
	template <class U>
	bool operator!=(const AcmPages<U>& /*other*/) const noexcept {
		return false;
	}
};
template <class T>
using AcmArray = std::vector<T, AcmPages<T>>;

// The spectra of a ring of blocks (a history, or a filter's blocks): bins 0..blockSize of the 2 x blockSize transform.
// Each block's row is `stride` floats, bins 0..blockSize padded to a multiple of 8 (whole 8-wide loads, rows 32-byte
// apart).
struct AcmSpectra {
	uint32_t              block_size = 0, block_count = 0, stride = 0;
	AcmArray<float>       re, im;
	std::vector<uint64_t> tag;   // filters: what the block held when its spectrum was made
	std::vector<uint8_t>  state; // 0 not made, 1 made, 2 made and all zero
	uint32_t              check = 0; // filters: which eighth of the blocks this job re-reads (acm_conv_run)
	int64_t               used_ms = 0; // the last job that named it (acm_cache_sweep)
	void Shape(uint32_t size, uint32_t count) {
		if (size == block_size && count == block_count) {
			return;
		}
		block_size  = size;
		block_count = count;
		stride      = (size + 8u) & ~7u; // (size is 128..1024: size + 8)
		re.assign(static_cast<size_t>(count) * stride, 0.0f);
		im.assign(static_cast<size_t>(count) * stride, 0.0f);
		tag.assign(count, 0);
		state.assign(count, 0);
	}
};
static std::mutex                                g_acm_conv_mutex;
static std::unordered_map<uintptr_t, AcmSpectra> g_acm_histories, g_acm_filters;
static uint64_t g_acm_conv_jobs = 0, g_acm_conv_ns = 0, g_acm_conv_max_ns = 0, g_acm_conv_blocks = 0, g_acm_conv_loud = 0;
static int64_t  g_acm_conv_report_ms = 0;
static int64_t  g_acm_job_ms = 0; // when the job that runs now started: the stamp of every table entry it names

// A filter block's fingerprint: 24 of its words (12 pairs, spread over the block) and its last pair, hashed in 4 lanes
// (txjc, superkeka dev d6185979). Enough to see a block the title filled later. Never 0 (0: not read yet).
static uint64_t acm_block_tag(const float* block, uint32_t block_size) {
	const uint32_t stride = block_size / 12u; // (>= 10: blocks are 128..1024 samples)
	uint64_t       h0     = 0x9e3779b97f4a7c15ull ^ block_size;
	uint64_t       h1     = 0xbf58476d1ce4e5b9ull ^ block_size;
	uint64_t       h2     = 0x94d049bb133111ebull ^ block_size;
	uint64_t       h3     = 0x517cc1b727220a95ull ^ block_size;
	auto           load64 = [block](uint32_t idx) {
		uint64_t w = 0;
		std::memcpy(&w, block + idx, sizeof(w));
		return w;
	};
	for (uint32_t g = 0; g < 3u; g++) {
		const uint32_t base = g * 4u * stride;
		h0                  = (h0 ^ load64(base + 0u * stride)) * 0x100000001b3ull;
		h1                  = (h1 ^ load64(base + 1u * stride)) * 0x100000001b3ull;
		h2                  = (h2 ^ load64(base + 2u * stride)) * 0x100000001b3ull;
		h3                  = (h3 ^ load64(base + 3u * stride)) * 0x100000001b3ull;
	}
	const uint64_t tail = load64(block_size - 2u);
	const uint64_t h    = (h0 ^ (h1 << 1u) ^ (h2 >> 1u) ^ (h3 << 3u) ^ tail) * 0x100000001b3ull;
	return (h ^ (h >> 33u)) | 1u;
}

// The words acm_block_tag reads, asked for ahead: the blocks a job checks are cold, and asked for together their misses overlap.
static void acm_block_tag_prefetch(const float* block, uint32_t block_size) {
	const uint32_t stride = block_size / 12u;
	for (uint32_t i = 0; i < 12u; i++) {
		__builtin_prefetch(block + static_cast<size_t>(i) * stride);
	}
	__builtin_prefetch(block + block_size - 2u);
}

// The spectrum of [first | second] (each blockSize samples; null: zeros) into slot `index` of `spectra`.
static void acm_block_spectrum(AcmSpectra* spectra, uint32_t index, const float* first, const float* second, const AcmFftPlan& plan,
                               std::vector<float>* work_re, std::vector<float>* work_im) {
	const uint32_t b = spectra->block_size, n = 2 * b;
	(void)work_im;
	work_re->resize(n);
	float* const x    = work_re->data();
	bool         loud = false;
	if (first != nullptr) {
		loud = acm_take_samples(x, first, b);
	} else {
		std::memset(x, 0, static_cast<size_t>(b) * sizeof(float));
	}
	if (second != nullptr) {
		loud = acm_take_samples(x + b, second, b) || loud;
	} else {
		std::memset(x + b, 0, static_cast<size_t>(b) * sizeof(float));
	}
	float* const re = spectra->re.data() + static_cast<size_t>(index) * spectra->stride;
	float* const im = spectra->im.data() + static_cast<size_t>(index) * spectra->stride;
	if (!loud) {
		std::memset(re, 0, (b + 1) * sizeof(float));
		std::memset(im, 0, (b + 1) * sizeof(float));
		spectra->state[index] = 2;
		return;
	}
	plan.Forward(x, re, im);
	spectra->state[index] = 1;
}

// Two-level partitioning (KYTY_ACM_TWO_LEVEL=0 turns it off). A filter's first kAcmTailFactor blocks are convolved block by
// block as the library describes; the rest in partitions of kAcmTailFactor blocks (P = 4 x blockSize samples) through a 2P
// transform, once every kAcmTailFactor jobs of a history. The sum is the same (up to rounding) with a quarter of the
// spectrum products for the tail, which is where the time went: ~78-block filters, 86% of the reverb in the
// multiply-accumulate. The history's samples are kept here in P-sample segments (the guest ring is read only to seed them),
// so a tail partition m of group G (jobs G x F .. G x F + F - 1) uses the spectrum of [S(G-2-m) | S(G-1-m)], already complete
// when the group's first job runs. History older than the ring's count of held blocks is zero here, and filter blocks
// beyond the ring's length are left out, as in the block-by-block form.
constexpr uint32_t kAcmTailFactor = 4;
// Below this many blocks the tail's own work (its segments' transforms, a 2P inverse a group) costs more than it saves
// (standalone bench: 16 blocks 0.6-0.9x, 32 blocks 1.25x, 78 blocks 2x, 200 blocks 2.7x).
constexpr uint32_t kAcmTailMinBlocks = 24;
static bool        g_acm_two_level = [] {
    const char* v = std::getenv("KYTY_ACM_TWO_LEVEL");
    return v == nullptr || v[0] != '0';
}();
struct AcmTailInput {
	uint32_t             b = 0, depth = 0, ring_blocks = 0, last_current = 0, last_available = 0;
	bool                 seeded = false;
	uint64_t             seed = 0;     // which seeding (outputs made before it are stale)
	uint64_t             jobs = 0;     // blocks fed since the seeding
	uint64_t             segments = 0; // full segments since the seeding
	AcmArray<float>      seg, prev;    // the segment being filled, the last full one
	AcmArray<float>      re, im;       // [S(q-1) | S(q)] of the last `depth` full segments, P + 1 bins each
	std::vector<uint8_t> loud;
	int64_t              used_ms = 0;
};
struct AcmTailFilter {
	uint32_t             b = 0, blocks = 0, chunks = 0; // blocks: the filter's, capped at the ring's
	uint64_t             epoch = 1;                     // grows when a partition is made again
	AcmArray<float>      re, im;
	std::vector<uint8_t> state; // per partition: 0 to make, 1 made, 2 made and all zero
	std::vector<uint64_t> tag;  // per block: what it held when its partition was made (blocks 0..F-1 unused)
	int64_t              used_ms = 0;
};
struct AcmTailOut {
	uint64_t           group = ~0ull, seed = 0, epoch = 0;
	bool               loud = false;
	bool               ahead = false; // made ahead (KYTY_ACM_AHEAD), not taken yet
	AcmArray<float>    y; // the group's P samples, normalized, before the gain
	int64_t            used_ms = 0;
};
static uint64_t                                                           g_acm_tail_seeds = 0;
static std::unordered_map<uintptr_t, AcmTailInput>                        g_acm_tail_inputs;
static std::map<std::pair<uintptr_t, uint32_t>, AcmTailFilter>            g_acm_tail_filters;
static std::map<std::pair<uintptr_t, uintptr_t>, AcmTailOut>              g_acm_tail_outs;

static void acm_ahead_settle();
static void acm_tail_push(AcmTailInput& t, const float* x, const AcmFftPlan& big, std::vector<float>* work) {
	const uint32_t b = t.b, p = kAcmTailFactor * b;
	float*         dst = t.seg.data() + static_cast<size_t>(t.jobs % kAcmTailFactor) * b;
	if (x != nullptr) {
		acm_take_samples(dst, x, b);
	} else {
		std::memset(dst, 0, static_cast<size_t>(b) * sizeof(float));
	}
	t.jobs++;
	if (t.jobs % kAcmTailFactor != 0) {
		return;
	}
	work->resize(2 * p);
	std::memcpy(work->data(), t.prev.data(), p * sizeof(float));
	std::memcpy(work->data() + p, t.seg.data(), p * sizeof(float));
	const uint32_t slot = static_cast<uint32_t>(t.segments % t.depth);
	float*         re   = t.re.data() + static_cast<size_t>(slot) * (p + 1);
	float*         im   = t.im.data() + static_cast<size_t>(slot) * (p + 1);
	bool           loud = false;
	for (uint32_t i = 0; i < 2 * p && !loud; i++) {
		loud = (*work)[i] != 0.0f;
	}
	if (loud) {
		big.Forward(work->data(), re, im);
	}
	t.loud[slot] = loud ? 1 : 0;
	t.prev.swap(t.seg);
	t.segments++;
}

// The history's state for this job, kept in step with the guest ring: (re)seeded from the ring's held blocks when the ring
// did not move by exactly one block since the last job (a new ring, a reset, a job not seen), then fed the new block.
static AcmTailInput& acm_tail_input(uintptr_t ring, uint32_t b, uint32_t ring_blocks, uint32_t current, uint32_t available,
                                    const std::function<const float*(uint32_t)>& age, const AcmFftPlan& big, std::vector<float>* work) {
	AcmTailInput& t        = g_acm_tail_inputs[ring];
	t.used_ms              = g_acm_job_ms;
	const bool    in_step  = t.seeded && t.b == b && t.ring_blocks == ring_blocks &&
	                         current == (t.last_current + ring_blocks - 1) % ring_blocks &&
	                         available == std::min(t.last_available + 1, ring_blocks);
	if (!in_step) {
		acm_ahead_settle();
		const uint32_t p = kAcmTailFactor * b;
		t.b              = b;
		t.ring_blocks    = ring_blocks;
		t.depth          = (ring_blocks + kAcmTailFactor - 1) / kAcmTailFactor + 2;
		t.seg.assign(p, 0.0f);
		t.prev.assign(p, 0.0f);
		t.re.assign(static_cast<size_t>(t.depth) * (p + 1), 0.0f);
		t.im.assign(static_cast<size_t>(t.depth) * (p + 1), 0.0f);
		t.loud.assign(t.depth, 0);
		t.jobs = t.segments = 0;
		t.seed             = ++g_acm_tail_seeds;
		t.seeded           = true;
		for (uint32_t a = available - 1; a >= 1; a--) { // the held blocks before this one, oldest first
			acm_tail_push(t, age(a), big, work);
		}
	}
	acm_tail_push(t, age(0), big, work);
	t.last_current   = current;
	t.last_available = available;
	return t;
}

// The tail partitions of a filter (its blocks kAcmTailFactor..blocks-1), made again where `dirty` says a block changed.
static AcmTailFilter& acm_tail_filter(uintptr_t taps, uint32_t b, uint32_t blocks) {
	AcmTailFilter& f = g_acm_tail_filters[{taps, blocks}];
	f.used_ms        = g_acm_job_ms;
	if (f.b != b || f.blocks != blocks) {
		acm_ahead_settle();
		const uint32_t p = kAcmTailFactor * b;
		f.b              = b;
		f.blocks         = blocks;
		f.chunks         = (blocks - kAcmTailFactor + kAcmTailFactor - 1) / kAcmTailFactor;
		f.re.assign(static_cast<size_t>(f.chunks) * (p + 1), 0.0f);
		f.im.assign(static_cast<size_t>(f.chunks) * (p + 1), 0.0f);
		f.state.assign(f.chunks, 0);
		f.tag.assign(blocks, 0);
		f.epoch++;
	}
	return f;
}
static void acm_tail_filter_make(AcmTailFilter& f, const unsigned char* tap_base, size_t filter_slot, const AcmFftPlan& big,
                                 std::vector<float>* work) {
	const uint32_t b = f.b, p = kAcmTailFactor * b;
	for (uint32_t c = 0; c < f.chunks; c++) {
		if (f.state[c] != 0) {
			continue;
		}
		acm_ahead_settle();
		work->assign(2 * p, 0.0f);
		bool loud = false;
		for (uint32_t j = 0; j < kAcmTailFactor; j++) {
			const uint32_t k = kAcmTailFactor + c * kAcmTailFactor + j;
			if (k >= f.blocks) {
				break;
			}
			const auto* tap = reinterpret_cast<const float*>(tap_base + static_cast<size_t>(k) * filter_slot);
			loud = acm_take_samples(work->data() + static_cast<size_t>(j) * b, tap, b) || loud;
		}
		float* re = f.re.data() + static_cast<size_t>(c) * (p + 1);
		float* im = f.im.data() + static_cast<size_t>(c) * (p + 1);
		if (loud) {
			big.Forward(work->data(), re, im);
		}
		f.state[c] = loud ? 1 : 2;
		f.epoch++;
	}
}
// KYTY_ACM_AHEAD=1: the tail of a group of kAcmTailFactor jobs only needs what the history held when the group
// before it ended, so a thread of Kyty's own makes it ahead, between two batches, from the copies in these tables (never
// from the title's memory, which may be gone by then). The title's thread finds it made; when it is not (the thread was
// late, the filter changed, a new history), it makes it itself as without the option: the sound never waits. =2 (test):
// the title's thread makes every tail again and compares.
//
// The thread computes without g_acm_conv_mutex, into arrays of its own. While it does (g_acm_ahead_busy), whoever holds
// the mutex must not drop, reshape or remake what it reads: acm_ahead_settle() first. Feeding a history is fine: the
// segment being written is never one the group reads (AcmTailInput::depth has two to spare).
static const int g_acm_ahead = [] {
	const char* v = std::getenv("KYTY_ACM_AHEAD");
	return v != nullptr ? std::atoi(v) : 0;
}();
static std::atomic<bool> g_acm_ahead_busy {false};
static uint64_t          g_acm_ahead_hits = 0, g_acm_ahead_late = 0, g_acm_ahead_settled = 0, g_acm_ahead_differ = 0; // (under g_acm_conv_mutex)
static void              acm_ahead_settle() { // (under g_acm_conv_mutex)
	if (!g_acm_ahead_busy.load(std::memory_order_acquire)) {
		return;
	}
	g_acm_ahead_settled++;
	for (uint32_t n = 0; g_acm_ahead_busy.load(std::memory_order_acquire); n++) {
		if (n < 2000) {
			__builtin_ia32_pause();
		} else {
			std::this_thread::sleep_for(std::chrono::microseconds(20));
		}
	}
}

// The tail samples of `group` for one history (which has `segments` full ones) and one filter. False: silence.
static bool acm_tail_compute(const AcmTailInput& t, uint64_t segments, const AcmTailFilter& f, uint64_t group, const AcmFftPlan& big,
                             std::vector<float>* work, std::vector<float>* sum_re, std::vector<float>* sum_im, AcmArray<float>* y,
                             uint64_t* products) {
	const uint32_t b = t.b, p = kAcmTailFactor * b;
	sum_re->assign(p + 1, 0.0f);
	sum_im->assign(p + 1, 0.0f);
	bool loud = false;
	for (uint32_t m = 0; m < f.chunks && m + 1 <= group; m++) {
		const uint64_t q = group - 1 - m; // the segment whose [S(q-1) | S(q)] spectrum partition m takes
		if (segments - q > t.depth) {
			break; // (cannot happen: depth covers the ring)
		}
		const uint32_t slot = static_cast<uint32_t>(q % t.depth);
		if (t.loud[slot] == 0 || f.state[m] != 1) {
			continue;
		}
		const float* __restrict xr = t.re.data() + static_cast<size_t>(slot) * (p + 1);
		const float* __restrict xi = t.im.data() + static_cast<size_t>(slot) * (p + 1);
		const float* __restrict hr = f.re.data() + static_cast<size_t>(m) * (p + 1);
		const float* __restrict hi = f.im.data() + static_cast<size_t>(m) * (p + 1);
		float* __restrict       sr = sum_re->data();
		float* __restrict       si = sum_im->data();
		for (uint32_t bin = 0; bin <= p; bin++) {
			sr[bin] = std::fma(xr[bin], hr[bin], std::fma(-xi[bin], hi[bin], sr[bin]));
			si[bin] = std::fma(xr[bin], hi[bin], std::fma(xi[bin], hr[bin], si[bin]));
		}
		loud = true;
		(*products)++;
	}
	if (!loud) {
		return false;
	}
	work->resize(2 * p);
	big.Inverse(sum_re->data(), sum_im->data(), work->data());
	y->resize(p);
	const float scale = 1.0f / static_cast<float>(2 * p);
	for (uint32_t i = 0; i < p; i++) {
		(*y)[i] = (*work)[p + i] * scale;
	}
	return true;
}
// The group's tail samples for one history and one filter (made once per group, again if the filter changed).
static const AcmTailOut& acm_tail_output(uintptr_t ring, uintptr_t taps, const AcmTailInput& t, const AcmTailFilter& f,
                                         const AcmFftPlan& big, std::vector<float>* work, std::vector<float>* sum_re,
                                         std::vector<float>* sum_im, uint64_t* products) {
	AcmTailOut&    o     = g_acm_tail_outs[{ring, taps}];
	o.used_ms            = g_acm_job_ms;
	const uint64_t group = (t.jobs - 1) / kAcmTailFactor;
	if (o.group == group && o.seed == t.seed && o.epoch == f.epoch) {
		if (g_acm_ahead != 0 && o.ahead) {
			o.ahead = false;
			g_acm_ahead_hits++;
			if (g_acm_ahead == 2) {
				static AcmArray<float> again;
				const bool             loud = acm_tail_compute(t, t.segments, f, group, big, work, sum_re, sum_im, &again, products);
				if (loud != o.loud || (loud && std::memcmp(again.data(), o.y.data(), again.size() * sizeof(float)) != 0)) {
					g_acm_ahead_differ++;
				}
			}
		}
		return o;
	}
	g_acm_ahead_late += g_acm_ahead != 0 ? 1u : 0u;
	o.group = group;
	o.seed  = t.seed;
	o.epoch = f.epoch;
	o.ahead = false;
	o.loud  = acm_tail_compute(t, t.segments, f, group, big, work, sum_re, sum_im, &o.y, products);
	return o;
}

// The tails to make ahead: named by the job that ends a group, taken by the thread once the batch is through.
struct AcmAheadWork {
	uintptr_t ring = 0, taps = 0;
	uint32_t  blocks = 0; // (the filter's key, with taps)
};
static std::vector<AcmAheadWork> g_acm_ahead_work; // (under g_acm_conv_mutex)
static std::mutex&               g_acm_ahead_mutex = *new std::mutex; // (never destroyed: see g_acm_async_mutex)
static std::condition_variable&  g_acm_ahead_cv    = *new std::condition_variable;
static bool                      g_acm_ahead_go    = false;
static void acm_ahead_main() {
	pthread_setname_np(pthread_self(), "kyty-acm-ahead");
	Common::Thread::RunAsDevice("KYTY_AUDIO_RT");
	std::unordered_map<uint32_t, AcmFftPlan> plans; // (a plan has work arrays: its own)
	std::vector<float>                       work, sum_re, sum_im;
	AcmArray<float>                          y;
	for (;;) {
		{
			std::unique_lock lock(g_acm_ahead_mutex);
			g_acm_ahead_cv.wait(lock, [] { return g_acm_ahead_go; });
			g_acm_ahead_go = false;
		}
		for (;;) {
			const AcmTailInput*  t = nullptr;
			const AcmTailFilter* f = nullptr;
			AcmAheadWork         w;
			uint64_t             group = 0, segments = 0, seed = 0, epoch = 0, products = 0;
			{
				std::lock_guard lock(g_acm_conv_mutex);
				if (g_acm_ahead_work.empty()) {
					break;
				}
				w = g_acm_ahead_work.back();
				g_acm_ahead_work.pop_back();
				const auto ti = g_acm_tail_inputs.find(w.ring);
				const auto fi = g_acm_tail_filters.find({w.taps, w.blocks});
				const auto oi = g_acm_tail_outs.find({w.ring, w.taps});
				if (ti == g_acm_tail_inputs.end() || fi == g_acm_tail_filters.end() || oi == g_acm_tail_outs.end() || !ti->second.seeded ||
				    ti->second.b != fi->second.b || ti->second.jobs % kAcmTailFactor != 0) {
					continue; // (gone, or its next group has begun: the title's thread made it)
				}
				if (oi->second.ahead && oi->second.group == ti->second.jobs / kAcmTailFactor && oi->second.seed == ti->second.seed) {
					continue; // (named twice)
				}
				t        = &ti->second;
				f        = &fi->second;
				group    = t->jobs / kAcmTailFactor;
				segments = t->segments;
				seed     = t->seed;
				epoch    = f->epoch;
				g_acm_ahead_busy.store(true, std::memory_order_release);
			}
			const uint32_t n    = 2 * kAcmTailFactor * t->b;
			const auto     plan = plans.try_emplace(n, n).first;
			const bool     loud = acm_tail_compute(*t, segments, *f, group, plan->second, &work, &sum_re, &sum_im, &y, &products);
			g_acm_ahead_busy.store(false, std::memory_order_release);
			std::lock_guard lock(g_acm_conv_mutex);
			const auto      oi = g_acm_tail_outs.find({w.ring, w.taps});
			const auto      ti = g_acm_tail_inputs.find(w.ring);
			if (oi == g_acm_tail_outs.end() || ti == g_acm_tail_inputs.end() || ti->second.seed != seed ||
			    ti->second.jobs != group * kAcmTailFactor) {
				continue; // (too late for the group's first job)
			}
			AcmTailOut& o = oi->second;
			o.group       = group;
			o.seed        = seed;
			o.epoch       = epoch;
			o.loud        = loud;
			o.ahead       = true;
			if (loud) {
				o.y.swap(y);
			}
		}
	}
}
// After a batch's jobs (without g_acm_conv_mutex): the thread makes the tails they named.
static void acm_ahead_start() {
	if (g_acm_ahead == 0) {
		return;
	}
	{
		std::lock_guard lock(g_acm_conv_mutex);
		if (g_acm_ahead_work.empty()) {
			return;
		}
	}
	static const bool started = [] {
		std::thread(acm_ahead_main).detach();
		return true;
	}();
	(void)started;
	{
		std::lock_guard lock(g_acm_ahead_mutex);
		g_acm_ahead_go = true;
	}
	g_acm_ahead_cv.notify_one();
}

// The output slots sceAcm_FFT filled: they hold samples (see above). A filter whose first block is not one of them was
// made by the title itself and holds what the console's DSP takes, spectra (acm_title_filter). A slot is known by its
// address and by what it held when filled (acm_block_tag of its samples): memory the title freed and used again for a
// filter of its own spectra is not taken for samples (it was: a million times too loud). A slot that no longer holds
// what it was filled with is dropped when seen; past kAcmFftSlotsMax slots the least recently named quarter goes.
struct AcmFftSlot {
	uint32_t samples = 0; // size / 2
	uint64_t tag     = 0;
	uint64_t used    = 0;
};
constexpr size_t                                 kAcmFftSlotsMax = 65536;
static std::mutex                                g_acm_fft_slots_mutex;
static std::unordered_map<uintptr_t, AcmFftSlot> g_acm_fft_slots;
static uint64_t                                  g_acm_fft_slot_uses = 0;
static bool acm_fft_made(const void* slot) {
	std::lock_guard lock(g_acm_fft_slots_mutex);
	const auto      it = g_acm_fft_slots.find(reinterpret_cast<uintptr_t>(slot));
	if (it == g_acm_fft_slots.end()) {
		return false;
	}
	if (acm_block_tag(static_cast<const float*>(slot), it->second.samples) != it->second.tag) {
		g_acm_fft_slots.erase(it);
		return false;
	}
	it->second.used = ++g_acm_fft_slot_uses;
	return true;
}
static void acm_fft_slots_trim() { // (under g_acm_fft_slots_mutex)
	if (g_acm_fft_slots.size() <= kAcmFftSlotsMax) {
		return;
	}
	std::vector<uint64_t> used;
	used.reserve(g_acm_fft_slots.size());
	for (const auto& [address, entry]: g_acm_fft_slots) {
		used.push_back(entry.used);
	}
	const size_t drop = g_acm_fft_slots.size() - kAcmFftSlotsMax * 3 / 4;
	std::nth_element(used.begin(), used.begin() + static_cast<std::ptrdiff_t>(drop - 1), used.end());
	const uint64_t oldest = used[drop - 1];
	for (auto it = g_acm_fft_slots.begin(); it != g_acm_fft_slots.end();) {
		if (it->second.used <= oldest) {
			it = g_acm_fft_slots.erase(it);
		} else {
			++it;
		}
	}
}

static float acm_half(uint16_t h) {
#if defined(__F16C__)
	const float f = _cvtsh_ss(h); // (exact, as below; the compiler makes a loop of these 8 wide)
	return std::fabs(f) <= std::numeric_limits<float>::max() ? f : 0.0f;
#else
	const uint32_t e = (h >> 10u) & 31u, m = h & 1023u;
	if (e == 31) {
		return 0.0f; // (infinity, NaN: not a sample)
	}
	const float v = e == 0 ? std::ldexp(static_cast<float>(m), -24) : std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
	return (h & 0x8000u) != 0 ? -v : v;
#endif
}

// A filter a title prepared without sceAcm_FFT, as its sound engine ships them: each block is the spectrum of
// [the block's samples | zeros] (2 x blockSize points, forward, not scaled), bins 0 .. blockSize - 1 as (re, im) pairs
// of half floats (format 1) or of floats (format 0, by analogy: not seen yet). The blocks are packed one after the other;
// the buffer's metadata gives each block's length in bytes as two equal 16-bit words (the late blocks of an impulse
// response keep their low bins only; no metadata: every block is whole). Read as samples, such a filter is noise a
// million times too loud. Here its blocks are turned back into samples, in a buffer of ours the convolution then takes;
// a block the title changes is seen as acm_block_tag sees it for the others: at once when new, within 8 jobs otherwise.
struct AcmTitleFilter {
	uint32_t              b = 0, blocks = 0, check = 0;
	AcmArray<float>       samples;
	std::vector<uint64_t> tag;
	int64_t               used_ms = 0;
};
static std::unordered_map<uintptr_t, AcmTitleFilter> g_acm_title_filters; // (under g_acm_conv_mutex)

static const unsigned char* acm_title_filter(const unsigned char* base, const uint16_t* meta, uint32_t b, uint32_t blocks, uint32_t format,
                                             const AcmFftPlan& plan) {
	static std::vector<float> re, im, time;
	AcmTitleFilter&           f = g_acm_title_filters[reinterpret_cast<uintptr_t>(base)];
	f.used_ms                   = g_acm_job_ms;
	if (f.b != b || f.blocks != blocks) {
		f.b      = b;
		f.blocks = blocks;
		f.samples.assign(static_cast<size_t>(blocks) * b, 0.0f);
		f.tag.assign(blocks, 0);
	}
	const uint32_t bin_bytes = format == 0 ? 8 : 4, whole = b * bin_bytes;
	const uint32_t check = f.check++ & 7u;
	size_t         offset = 0;
	for (uint32_t k = 0; k < blocks; k++) {
		uint32_t bytes = whole;
		if (meta != nullptr) {
			uint16_t m = 0;
			std::memcpy(&m, meta + static_cast<size_t>(k) * 2, sizeof(m));
			bytes = std::min<uint32_t>(m, whole) & ~(bin_bytes - 1);
		}
		const unsigned char* src = base + offset;
		offset += bytes;
		if (f.tag[k] != 0 && (k & 7u) != check) {
			continue;
		}
		uint64_t       h    = 0x9e3779b97f4a7c15ull ^ bytes;
		const uint32_t step = std::max<uint32_t>(4, (bytes / 24) & ~3u);
		for (uint32_t i = 0; i + 4 <= bytes; i += step) {
			uint32_t w = 0;
			std::memcpy(&w, src + i, sizeof(w));
			h = (h ^ w) * 0x100000001b3ull;
		}
		h |= 1u;
		if (f.tag[k] == h) {
			continue;
		}
		f.tag[k]   = h;
		float* out = f.samples.data() + static_cast<size_t>(k) * b;
		const uint32_t bins = bytes / bin_bytes;
		if (bins == 0) {
			std::memset(out, 0, static_cast<size_t>(b) * sizeof(float));
			continue;
		}
		re.assign(b + 1, 0.0f);
		im.assign(b + 1, 0.0f);
		// (a loop a format, the values copied out first: the compiler vectorizes neither with the choice inside)
		float* __restrict re_p = re.data();
		float* __restrict im_p = im.data();
		if (format == 0) {
			for (uint32_t bin = 0; bin < bins; bin++) {
				float pair[2];
				std::memcpy(pair, src + static_cast<size_t>(bin) * 8, sizeof(pair));
				re_p[bin] = std::isfinite(pair[0]) ? pair[0] : 0.0f;
				im_p[bin] = std::isfinite(pair[1]) ? pair[1] : 0.0f;
			}
		} else {
			const auto* halves = reinterpret_cast<const uint16_t*>(src); // (bytes is a multiple of 4, base the title's buffer)
			for (uint32_t bin = 0; bin < bins; bin++) {
				re_p[bin] = acm_half(halves[2 * static_cast<size_t>(bin)]);
				im_p[bin] = acm_half(halves[2 * static_cast<size_t>(bin) + 1]);
			}
		}
		im[0] = 0.0f;
		time.resize(2 * static_cast<size_t>(b));
		plan.Inverse(re.data(), im.data(), time.data());
		const float scale = 1.0f / static_cast<float>(2 * b);
		for (uint32_t i = 0; i < b; i++) {
			out[i] = time[i] * scale;
		}
	}
	return reinterpret_cast<const unsigned char*>(f.samples.data());
}

// sceAcm_FFT, real and forward: each input block's samples are kept in its output slot (see above).
static void acm_fft_execute(int size, int count, int input_format, const void* const input[], int output_format, void* const output[],
                            uint32_t flags) {
	if ((flags & 1u) == 0 || input_format != 0 || count <= 0 || input == nullptr || output == nullptr ||
	    (size != 256 && size != 512 && size != 1024 && size != 2048)) {
		return;
	}
	(void)output_format; // (a slot is size x 2 or size x 4 bytes: size / 2 samples fit both)
	std::lock_guard lock(g_acm_fft_slots_mutex);
	for (int i = 0; i < count; i++) {
		if (acm_pointer(input[i]) && acm_pointer(output[i])) {
			std::memmove(output[i], input[i], static_cast<size_t>(size / 2) * sizeof(float));
			const auto samples = static_cast<uint32_t>(size / 2);
			g_acm_fft_slots[reinterpret_cast<uintptr_t>(output[i])] = {samples, acm_block_tag(static_cast<const float*>(output[i]), samples),
			                                                           ++g_acm_fft_slot_uses};
		}
	}
	acm_fft_slots_trim();
}

// A recorded job. The console's DSP runs it once its batch is started, so a title may fill the input or clear the
// output between the two calls, and may reuse or clear the descriptors themselves: the ring moves and the descriptors
// (sizes, channel counts, the buffers they point at) are read when the job is recorded, as the library does; the
// samples when a batch starts. The batch runs on the ACM thread, so nothing of the title's but the samples is read
// there.
struct AcmConvFilterJob {
	uint32_t             block_count = 0, channel_count = 0, format = 0; // channel_count 0: the pair is left out
	const unsigned char* taps[16] {};                                    // nullptr: the channel is left out
	const uint16_t*      meta[16] {};                                    // each block's bytes (nullptr: whole blocks)
};
struct AcmConvOutputJob {
	uint32_t channel_count = 0;
	float*   samples[16] {}; // nullptr: the channel is left out
};
struct AcmConvJob {
	uint32_t         b = 0, blocks = 0, channels = 0, format = 0, current = 0, available = 0, count = 0; // b 0: left out
	unsigned char*   history[16] {}; // each input channel's ring (nullptr: the channel is left out)
	const float*     fresh[16] {};
	AcmConvFilterJob filter[16];
	AcmConvOutputJob output[16];
	float            gain[16] {};
};
static std::mutex               g_acm_pending_mutex;
static std::vector<AcmConvJob>  g_acm_pending;

// The tables above are keyed by the title's buffers, and the library has no call that says a buffer is gone: a title
// that goes through many reverbs (an impulse response a room, each at an address of its own) left an entry behind for
// every one, 0.3-0.8 MiB of spectra each, for as long as it ran (one held 490 MiB of them after 20 minutes of play, and
// the host ran out of RAM). An entry is only a copy of what the title's memory holds, checked against it on every use
// (acm_block_tag), so dropping one costs its making again and nothing else. Dropped: an entry no job named for
// KYTY_ACM_CACHE_IDLE_S seconds (30: a reverb that plays is named by a job every block) and, while the tables hold more
// than KYTY_ACM_CACHE_MIB (256), the ones idle the longest, down to 2 s. A title filter's samples are the key of its
// spectra and of its tail: those go with it. Once a second, after a job (under g_acm_conv_mutex).
template <class T, class A>
static uint64_t acm_bytes(const std::vector<T, A>& v) {
	return static_cast<uint64_t>(v.capacity()) * sizeof(T);
}
static uint64_t acm_entry_bytes(const AcmSpectra& e) {
	return acm_bytes(e.re) + acm_bytes(e.im) + acm_bytes(e.tag) + acm_bytes(e.state);
}
static uint64_t acm_entry_bytes(const AcmTailInput& e) {
	return acm_bytes(e.seg) + acm_bytes(e.prev) + acm_bytes(e.re) + acm_bytes(e.im) + acm_bytes(e.loud);
}
static uint64_t acm_entry_bytes(const AcmTailFilter& e) {
	return acm_bytes(e.re) + acm_bytes(e.im) + acm_bytes(e.state) + acm_bytes(e.tag);
}
static uint64_t acm_entry_bytes(const AcmTailOut& e) {
	return acm_bytes(e.y);
}
static uint64_t acm_entry_bytes(const AcmTitleFilter& e) {
	return acm_bytes(e.samples) + acm_bytes(e.tag);
}
static uint64_t g_acm_cache_bytes = 0, g_acm_cache_entries = 0, g_acm_cache_dropped = 0, g_acm_cache_reported = 0;
static int64_t  g_acm_cache_sweep_ms = 0, g_acm_cache_report_ms = 0;

static int64_t acm_cache_setting(const char* name, int64_t value, int64_t least) {
	if (const char* v = std::getenv(name); v != nullptr && v[0] != '\0') {
		value = std::strtoll(v, nullptr, 10);
	}
	return std::max(value, least);
}

static void acm_cache_sweep(int64_t now_ms) {
	if (now_ms - g_acm_cache_sweep_ms < 1000) {
		return;
	}
	g_acm_cache_sweep_ms = now_ms;
	acm_ahead_settle();
	constexpr int64_t     least_ms = 2000;
	static const int64_t  limit_ms = acm_cache_setting("KYTY_ACM_CACHE_IDLE_S", 30, 2) * 1000;
	static const uint64_t cap      = static_cast<uint64_t>(acm_cache_setting("KYTY_ACM_CACHE_MIB", 256, 1)) << 20u;
	for (int64_t idle_ms = limit_ms;; idle_ms /= 2) {
		uint64_t                      bytes = 0, entries = 0;
		std::unordered_set<uintptr_t> gone; // the samples of the title filters this pass dropped
		for (auto it = g_acm_title_filters.begin(); it != g_acm_title_filters.end();) {
			if (now_ms - it->second.used_ms > idle_ms) {
				gone.insert(reinterpret_cast<uintptr_t>(it->second.samples.data()));
				it = g_acm_title_filters.erase(it);
				g_acm_cache_dropped++;
			} else {
				bytes += acm_entry_bytes(it->second);
				entries++;
				++it;
			}
		}
		const auto pass = [&](auto& table, const auto& orphan) {
			for (auto it = table.begin(); it != table.end();) {
				if (now_ms - it->second.used_ms > idle_ms || orphan(it->first)) {
					it = table.erase(it);
					g_acm_cache_dropped++;
				} else {
					bytes += acm_entry_bytes(it->second);
					entries++;
					++it;
				}
			}
		};
		pass(g_acm_histories, [](uintptr_t) { return false; });
		pass(g_acm_filters, [&](uintptr_t taps) { return gone.count(taps) != 0; });
		pass(g_acm_tail_inputs, [](uintptr_t) { return false; });
		pass(g_acm_tail_filters, [&](const std::pair<uintptr_t, uint32_t>& key) { return gone.count(key.first) != 0; });
		pass(g_acm_tail_outs, [&](const std::pair<uintptr_t, uintptr_t>& key) { return gone.count(key.second) != 0; });
		g_acm_cache_bytes   = bytes;
		g_acm_cache_entries = entries;
		if (bytes <= cap || idle_ms / 2 < least_ms) {
			break;
		}
	}
	// What the tables hold, when entries were dropped since the last line (at most a line a minute).
	if (g_acm_cache_dropped != g_acm_cache_reported && now_ms - g_acm_cache_report_ms >= 60000) {
		std::fprintf(stderr, "[acm] cache: %llu entries, %.1f MiB, %llu dropped so far\n", static_cast<unsigned long long>(g_acm_cache_entries),
		             static_cast<double>(g_acm_cache_bytes) / 1048576.0, static_cast<unsigned long long>(g_acm_cache_dropped));
		g_acm_cache_reported  = g_acm_cache_dropped;
		g_acm_cache_report_ms = now_ms;
	}
}

// Every table emptied (the last context is gone: nothing of the title's is left to convolve).
static void acm_cache_clear() {
	std::lock_guard lock(g_acm_conv_mutex);
	acm_ahead_settle();
	g_acm_ahead_work.clear();
	g_acm_cache_dropped += g_acm_histories.size() + g_acm_filters.size() + g_acm_tail_inputs.size() + g_acm_tail_filters.size() +
	                       g_acm_tail_outs.size() + g_acm_title_filters.size();
	g_acm_histories.clear();
	g_acm_filters.clear();
	g_acm_tail_inputs.clear();
	g_acm_tail_filters.clear();
	g_acm_tail_outs.clear();
	g_acm_title_filters.clear();
	g_acm_cache_bytes = g_acm_cache_entries = 0;
}

static void acm_conv_run(const AcmConvJob& job) {
	const uint32_t count = job.count;
	const uint32_t b = job.b, blocks = job.blocks, channels = job.channels;
	if (b == 0) {
		return;
	}
	const auto started = std::chrono::steady_clock::now();
	// The ring moves as in the library: one block down, wrapping to the last; the count of blocks held grows to the ring's.
	const uint32_t current = job.current, available = std::min(job.available, blocks);
	if (current >= blocks || available == 0) {
		return;
	}
	const size_t slot_bytes  = static_cast<size_t>(b) * (job.format == 0 ? 8 : 4);

	std::lock_guard    lock(g_acm_conv_mutex);
	g_acm_job_ms = std::chrono::duration_cast<std::chrono::milliseconds>(started.time_since_epoch()).count();
	const AcmFftPlan*  plan = acm_plan(2 * b);
	if (plan == nullptr) {
		return;
	}
	static std::vector<float>                     work_re, work_im, sum_re, sum_im, tail_re, tail_im;
	static std::vector<std::pair<size_t, size_t>> active; // (history row, filter row) of the head blocks with sound
	const AcmFftPlan*                             big = g_acm_two_level && blocks >= kAcmTailMinBlocks ? acm_plan(2 * kAcmTailFactor * b) : nullptr;
	uint64_t                                      used_blocks = 0;
	bool                                          any_loud    = false;

	for (uint32_t channel = 0; channel < channels; channel++) {
		unsigned char* ring  = job.history[channel];
		const float*   fresh = job.fresh[channel];
		if (ring == nullptr || fresh == nullptr) {
			continue;
		}
		auto  slot = [&](uint32_t age) { return reinterpret_cast<float*>(ring + static_cast<size_t>((current + age) % blocks) * slot_bytes); };
		std::memmove(slot(0), fresh, static_cast<size_t>(b) * sizeof(float));
		// KYTY_ACM_BYPASS=1 (test): the history ring is kept as the library keeps it, but no convolution runs and every
		// output is silent, to see what the reverb's CPU time costs the title's frames.
		static const bool bypass = [] {
			const char* v = std::getenv("KYTY_ACM_BYPASS");
			return (v != nullptr && v[0] == '1') || Common::Sound::Bypass();
		}();
		if (bypass) {
			for (uint32_t o = 0; o < count; o++) {
				const AcmConvOutputJob& output = job.output[o];
				for (uint32_t oc = 0; oc < output.channel_count; oc++) {
					if (output.samples[oc] != nullptr) {
						std::memset(output.samples[oc], 0, static_cast<size_t>(b) * sizeof(float));
					}
				}
			}
			continue;
		}

		// Fed only while a long filter takes this history: a job that skipped it is seen as a ring out of step, and the
		// next one seeds the history again from the ring.
		AcmTailInput* tail_in = nullptr;
		auto          tail    = [&]() -> AcmTailInput* {
			if (tail_in == nullptr) {
				tail_in = &acm_tail_input(reinterpret_cast<uintptr_t>(ring), b, blocks, current, available, [&](uint32_t a) {
					return static_cast<const float*>(slot(a));
				}, *big, &work_re);
			}
			return tail_in;
		};
		AcmSpectra& past = g_acm_histories[reinterpret_cast<uintptr_t>(ring)];
		past.used_ms = g_acm_job_ms;
		past.Shape(b, blocks);
		// The newest block's spectrum, over [the block before it | it]. Older ones were made when they were the newest;
		// one this table never saw (the table is younger than the ring) is made from the ring now.
		acm_block_spectrum(&past, current % blocks, available > 1 ? slot(1) : nullptr, slot(0), *plan, &work_re, &work_im);

		for (uint32_t o = 0; o < count; o++) {
			const AcmConvFilterJob& filter          = job.filter[o];
			const AcmConvOutputJob& output          = job.output[o];
			const uint32_t          filter_channels = filter.channel_count;
			if (filter_channels == 0 || (filter_channels != channels && channels != 1 && filter_channels != 1)) {
				continue;
			}
			const uint32_t first  = filter_channels == channels ? channel : 0;
			const uint32_t last   = filter_channels == channels ? channel + 1 : channels == 1 ? filter_channels : 1;
			const uint32_t length = std::min(available, filter.block_count);
			const float    scale  = job.gain[o] / static_cast<float>(2 * b);
			for (uint32_t fc = first; fc < last; fc++) {
				const uint32_t       oc       = channel - first + fc;
				const unsigned char* tap_base = filter.taps[fc];
				float*               target   = oc < output.channel_count ? output.samples[oc] : nullptr;
				if (tap_base == nullptr || target == nullptr) {
					continue;
				}
				size_t filter_slot = static_cast<size_t>(b) * (filter.format == 0 ? 8 : 4);
				if (!acm_fft_made(tap_base)) {
					tap_base    = acm_title_filter(tap_base, filter.meta[fc], b, filter.block_count, filter.format, *plan);
					filter_slot = static_cast<size_t>(b) * sizeof(float);
				}
				AcmSpectra&  response    = g_acm_filters[reinterpret_cast<uintptr_t>(tap_base)];
				response.used_ms = g_acm_job_ms;
				response.Shape(b, filter.block_count);
				active.clear();
				// A block's fingerprint reads 24 words spread over it: for all of a long filter on every job that was a
				// quarter of the reverb's time. Blocks never seen are read at once; the others an eighth at a time, so a
				// block the title fills later is seen within 8 of this filter's jobs.
				const uint32_t check = response.check++ & 7u;
				// Two-level: blocks 0..F-1 here, the rest as the tail's partitions (acm_tail_*).
				const uint32_t tail_blocks = std::min(filter.block_count, blocks);
				const bool     two         = big != nullptr && tail_blocks >= kAcmTailMinBlocks && tail() != nullptr;
				const uint32_t head        = two ? std::min(length, kAcmTailFactor) : length;
				const AcmTailOut* tail_out = nullptr;
				if (two) {
					AcmTailFilter& tf = acm_tail_filter(reinterpret_cast<uintptr_t>(tap_base), b, tail_blocks);
					for (uint32_t k = (kAcmTailFactor & ~7u) + check; k < tail_blocks; k += 8) {
						if (k >= kAcmTailFactor) {
							acm_block_tag_prefetch(reinterpret_cast<const float*>(tap_base + static_cast<size_t>(k) * filter_slot), b);
						}
					}
					for (uint32_t k = kAcmTailFactor; k < tail_blocks; k++) {
						if (tf.tag[k] == 0 || (k & 7u) == check) {
							const uint64_t tag = acm_block_tag(reinterpret_cast<const float*>(tap_base + static_cast<size_t>(k) * filter_slot), b);
							if (tf.tag[k] != tag) {
								acm_ahead_settle(); // (it reads the states)
								tf.tag[k]                                    = tag;
								tf.state[(k - kAcmTailFactor) / kAcmTailFactor] = 0;
							}
						}
					}
					acm_tail_filter_make(tf, tap_base, filter_slot, *big, &work_re);
					uint64_t products = 0;
					tail_out = &acm_tail_output(reinterpret_cast<uintptr_t>(ring), reinterpret_cast<uintptr_t>(tap_base), *tail_in, tf, *big,
					                            &work_re, &tail_re, &tail_im, &products);
					used_blocks += products * kAcmTailFactor;
					if (g_acm_ahead != 0 && tail_in->jobs % kAcmTailFactor == 0) { // the group ends with this job
						g_acm_ahead_work.push_back({reinterpret_cast<uintptr_t>(ring), reinterpret_cast<uintptr_t>(tap_base), tail_blocks});
					}
				}
				for (uint32_t k = 0; k < head; k++) {
					const uint32_t at = (current + k) % blocks;
					if (past.state[at] == 0) {
						acm_block_spectrum(&past, at, k + 1 < available ? slot(k + 1) : nullptr, slot(k), *plan, &work_re, &work_im);
					}
					if (past.state[at] != 1) {
						continue;
					}
					const auto*    tap = reinterpret_cast<const float*>(tap_base + static_cast<size_t>(k) * filter_slot);
					if (response.tag[k] == 0 || (k & 7u) == check) {
						const uint64_t tag = acm_block_tag(tap, b);
						if (response.tag[k] != tag) {
							acm_block_spectrum(&response, k, tap, nullptr, *plan, &work_re, &work_im);
							response.tag[k] = tag;
						}
					}
					if (response.state[k] != 1) {
						continue;
					}
					active.emplace_back(static_cast<size_t>(at) * past.stride, static_cast<size_t>(k) * response.stride);
				}
				// The products of the blocks with sound, summed one block after the other (the sums stay in L1; txjc,
				// superkeka dev d6185979): with AVX2 and FMA 8 bins at a time, the first block setting the sums.
				const bool loud = !active.empty();
				if (loud) {
					used_blocks += active.size();
					sum_re.resize(b + 1);
					sum_im.resize(b + 1);
					const float* const pre = past.re.data();
					const float* const pim = past.im.data();
					const float* const rre = response.re.data();
					const float* const rim = response.im.data();
					float* const       sr  = sum_re.data();
					float* const       si  = sum_im.data();
#if defined(__AVX2__) && defined(__FMA__)
					for (size_t idx = 0; idx < active.size(); idx++) {
						const auto [poff, roff] = active[idx];
						const float* const xr   = pre + poff;
						const float* const xi   = pim + poff;
						const float* const hr   = rre + roff;
						const float* const hi   = rim + roff;
						if (idx == 0) {
							for (uint32_t bin = 0; bin < b; bin += 8) {
								const __m256 vxr = _mm256_loadu_ps(xr + bin);
								const __m256 vxi = _mm256_loadu_ps(xi + bin);
								const __m256 vhr = _mm256_loadu_ps(hr + bin);
								const __m256 vhi = _mm256_loadu_ps(hi + bin);
								_mm256_storeu_ps(sr + bin, _mm256_fmsub_ps(vxr, vhr, _mm256_mul_ps(vxi, vhi)));
								_mm256_storeu_ps(si + bin, _mm256_fmadd_ps(vxr, vhi, _mm256_mul_ps(vxi, vhr)));
							}
							sr[b] = xr[b] * hr[b] - xi[b] * hi[b];
							si[b] = xr[b] * hi[b] + xi[b] * hr[b];
							continue;
						}
						for (uint32_t bin = 0; bin < b; bin += 8) {
							__m256       vsr = _mm256_loadu_ps(sr + bin);
							__m256       vsi = _mm256_loadu_ps(si + bin);
							const __m256 vxr = _mm256_loadu_ps(xr + bin);
							const __m256 vxi = _mm256_loadu_ps(xi + bin);
							const __m256 vhr = _mm256_loadu_ps(hr + bin);
							const __m256 vhi = _mm256_loadu_ps(hi + bin);
							vsr              = _mm256_fmadd_ps(vxr, vhr, vsr);
							vsr              = _mm256_fnmadd_ps(vxi, vhi, vsr);
							vsi              = _mm256_fmadd_ps(vxr, vhi, vsi);
							vsi              = _mm256_fmadd_ps(vxi, vhr, vsi);
							_mm256_storeu_ps(sr + bin, vsr);
							_mm256_storeu_ps(si + bin, vsi);
						}
						sr[b] += xr[b] * hr[b] - xi[b] * hi[b];
						si[b] += xr[b] * hi[b] + xi[b] * hr[b];
					}
#else
					std::memset(sr, 0, (b + 1) * sizeof(float));
					std::memset(si, 0, (b + 1) * sizeof(float));
					for (const auto& [poff, roff]: active) {
						const float* __restrict xr = pre + poff;
						const float* __restrict xi = pim + poff;
						const float* __restrict hr = rre + roff;
						const float* __restrict hi = rim + roff;
						for (uint32_t bin = 0; bin <= b; bin++) {
							sr[bin] = std::fma(xr[bin], hr[bin], std::fma(-xi[bin], hi[bin], sr[bin]));
							si[bin] = std::fma(xr[bin], hi[bin], std::fma(xi[bin], hr[bin], si[bin]));
						}
					}
#endif
				}
				const bool tail_loud = tail_out != nullptr && tail_out->loud;
				if (!loud && !tail_loud) {
					std::memset(target, 0, static_cast<size_t>(b) * sizeof(float));
					continue;
				}
				if (loud) {
					work_re.resize(2 * b);
					plan->Inverse(sum_re.data(), sum_im.data(), work_re.data()); // (a real signal: the upper bins mirror these)
					for (uint32_t i = 0; i < b; i++) {
						target[i] = work_re[b + i] * scale;
					}
				} else {
					std::memset(target, 0, static_cast<size_t>(b) * sizeof(float));
				}
				if (tail_loud) {
					const float  g = job.gain[o];
					const float* y = tail_out->y.data() + static_cast<size_t>((tail_in->jobs - 1) % kAcmTailFactor) * b;
					for (uint32_t i = 0; i < b; i++) {
						target[i] += g * y[i];
					}
				}
				any_loud = true;
			}
		}
	}

	// KYTY_ACM_STATS=1: the jobs, their cost and how many carried sound, every 10 s.
	static const bool stats = [] {
		const char* v = std::getenv("KYTY_ACM_STATS");
		return v != nullptr && v[0] == '1';
	}();
	const auto     now = std::chrono::steady_clock::now();
	const uint64_t ns  = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - started).count());
	g_acm_conv_jobs++;
	g_acm_conv_ns += ns;
	g_acm_conv_max_ns = std::max(g_acm_conv_max_ns, ns);
	g_acm_conv_blocks += used_blocks;
	g_acm_conv_loud += any_loud ? 1u : 0u;
	const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
	if (g_acm_conv_report_ms == 0) {
		g_acm_conv_report_ms = now_ms;
	}
	acm_cache_sweep(g_acm_job_ms); // (no entry of this job is named after this line)
	if (stats && now_ms - g_acm_conv_report_ms >= 10000) {
		std::fprintf(stderr, "[acm] conv in %.1f s: %llu jobs (%llu with sound), %.1f us each (max %.1f), %.1f blocks a job, %.1f%% of a core; cache %llu entries, %.1f MiB, %llu dropped\n",
		             static_cast<double>(now_ms - g_acm_conv_report_ms) / 1000.0, static_cast<unsigned long long>(g_acm_conv_jobs),
		             static_cast<unsigned long long>(g_acm_conv_loud), static_cast<double>(g_acm_conv_ns) / 1000.0 / g_acm_conv_jobs,
		             static_cast<double>(g_acm_conv_max_ns) / 1000.0, static_cast<double>(g_acm_conv_blocks) / g_acm_conv_jobs,
		             static_cast<double>(g_acm_conv_ns) / 1e4 / static_cast<double>(now_ms - g_acm_conv_report_ms),
		             static_cast<unsigned long long>(g_acm_cache_entries), static_cast<double>(g_acm_cache_bytes) / 1048576.0,
		             static_cast<unsigned long long>(g_acm_cache_dropped));
		g_acm_conv_jobs = g_acm_conv_ns = g_acm_conv_max_ns = g_acm_conv_blocks = g_acm_conv_loud = 0;
		if (g_acm_ahead != 0) {
			std::fprintf(stderr, "[acm] ahead: %llu tails found made, %llu made by the title's thread, %llu waits for the thread, %llu differ\n",
			             static_cast<unsigned long long>(g_acm_ahead_hits), static_cast<unsigned long long>(g_acm_ahead_late),
			             static_cast<unsigned long long>(g_acm_ahead_settled), static_cast<unsigned long long>(g_acm_ahead_differ));
			g_acm_ahead_hits = g_acm_ahead_late = g_acm_ahead_settled = g_acm_ahead_differ = 0;
		}
		g_acm_conv_report_ms = now_ms;
	}
}

// The job as the title records it: the ring moves now, as in the library (one block down, wrapping to the last; the
// count of blocks held grows to the ring's), the descriptors are read, and the job waits for its batch to start.
static void acm_conv_record(void* in, uint32_t count, const void* const ir[], const float* gain, void* const out[]) {
	auto* input = static_cast<AcmReverbInput*>(in);
	if (!acm_pointer(input) || ir == nullptr || out == nullptr || count == 0 || count > 16) {
		return;
	}
	const uint32_t blocks = input->block_count;
	if (blocks == 0 || blocks > 4096) {
		return;
	}
	AcmConvJob job;
	job.current =
	    (input->available_blocks == 0 || input->current_block == 0 || input->current_block > blocks ? blocks : input->current_block) - 1;
	job.available           = std::min(input->available_blocks + 1, blocks);
	input->current_block    = job.current;
	input->available_blocks = job.available;

	const uint32_t                b = input->block_size, channels = input->channel_count, format = input->sample_format;
	const AcmReverbBuffer* const* history = input->history;
	const void* const*            fresh   = input->input_channels;
	if ((b != 128 && b != 256 && b != 512 && b != 1024) || channels == 0 || channels > 16 || format > 1 || !acm_pointer(history) ||
	    !acm_pointer(fresh)) {
		return;
	}
	job.b = b, job.blocks = blocks, job.channels = channels, job.format = format, job.count = count;
	for (uint32_t c = 0; c < channels; c++) {
		const AcmReverbBuffer* ring = history[c];
		void*                  data = acm_pointer(ring) ? ring->samples : nullptr;
		const void*            in_c = fresh[c];
		if (acm_pointer(data) && acm_pointer(in_c)) {
			job.history[c] = static_cast<unsigned char*>(data);
			job.fresh[c]   = static_cast<const float*>(in_c);
		}
	}
	for (uint32_t o = 0; o < count; o++) {
		job.gain[o]        = gain != nullptr ? gain[o] : 1.0f;
		const auto* filter = static_cast<const AcmReverbFilter*>(ir[o]);
		const auto* output = static_cast<const AcmReverbOutput*>(out[o]);
		if (!acm_pointer(filter) || !acm_pointer(output)) {
			continue;
		}
		const uint32_t                filter_blocks = filter->block_count, filter_channels = filter->channel_count;
		const AcmReverbBuffer* const* taps          = filter->channels;
		void* const*                  samples       = output->samples;
		if (filter->block_size != b || output->block_size != b || filter_blocks == 0 || filter_blocks > 4096 || filter_channels == 0 ||
		    filter_channels > 16 || !acm_pointer(taps) || !acm_pointer(samples)) {
			continue;
		}
		AcmConvFilterJob& f = job.filter[o];
		AcmConvOutputJob& w = job.output[o];
		f.block_count       = filter_blocks;
		f.channel_count     = filter_channels;
		f.format            = filter->sample_format;
		w.channel_count     = std::min<uint32_t>(output->channel_count, 16);
		for (uint32_t fc = 0; fc < filter_channels; fc++) {
			const AcmReverbBuffer* t = taps[fc];
			const void*            d = acm_pointer(t) ? t->samples : nullptr;
			f.taps[fc]               = acm_pointer(d) ? static_cast<const unsigned char*>(d) : nullptr;
			const auto md            = reinterpret_cast<uintptr_t>(acm_pointer(t) ? t->block_metadata : nullptr);
			f.meta[fc]               = md >= 0x10000 && md < 0x800000000000ull && (md & 1u) == 0 ? reinterpret_cast<const uint16_t*>(md) : nullptr;
		}
		for (uint32_t oc = 0; oc < w.channel_count; oc++) {
			void* d       = samples[oc];
			w.samples[oc] = acm_pointer(d) ? static_cast<float*>(d) : nullptr;
		}
	}
	std::lock_guard lock(g_acm_pending_mutex);
	g_acm_pending.push_back(job);
}

// KYTY_ACM_BYPASS=2 (test): every convolution runs, then its outputs are silenced. With 1 (no convolution, silence), it tells
// what the reverb's work costs the title from what the title does with an audible reverb.
static void acm_conv_run_job(const AcmConvJob& job) {
	acm_conv_run(job);
	static const bool mute = [] {
		const char* v = std::getenv("KYTY_ACM_BYPASS");
		return v != nullptr && v[0] == '2';
	}();
	if (!mute) {
		return;
	}
	for (const auto& output: job.output) {
		for (uint32_t oc = 0; oc < output.channel_count; oc++) {
			if (output.samples[oc] != nullptr) {
				std::memset(output.samples[oc], 0, static_cast<size_t>(job.b) * sizeof(float));
			}
		}
	}
}

// KYTY_ACM_ASYNC=1: a started batch's jobs run on a thread of their own, as the console's DSP runs them beside the title,
// and AcmBatchWait waits for them (the title reads the outputs only after its wait). Off: they run when the batch starts.
static bool acm_async() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_ACM_ASYNC");
		return v != nullptr && v[0] == '1';
	}();
	return on;
}
// Never destroyed (as superkeka's AcmWorkState, ad07b31b): the thread waits on them for good, and a condition variable
// destroyed at exit while a thread waits on it blocks the exit.
static std::mutex&                                              g_acm_async_mutex   = *new std::mutex;
static std::condition_variable&                                 g_acm_async_cv      = *new std::condition_variable;
static std::condition_variable&                                 g_acm_async_done_cv = *new std::condition_variable;
static std::deque<std::pair<uint32_t, std::vector<AcmConvJob>>>& g_acm_async_queue  = *new std::deque<std::pair<uint32_t, std::vector<AcmConvJob>>>;
static uint32_t                                                g_acm_async_done = 0; // the last batch the thread finished
static uint64_t g_acm_async_waits = 0, g_acm_async_blocked = 0, g_acm_async_blocked_ns = 0, g_acm_async_expired = 0;
static void acm_async_start(uint32_t batch, std::vector<AcmConvJob>&& jobs) {
	static const bool started = [] {
		std::thread([] {
			pthread_setname_np(pthread_self(), "kyty-acm");
			// The console's DSP: real time as the audio decoders are, or the title's workers starve it (57 ms for
			// a 40 us job measured on CPUs 0-11) and the title waits for its reverb.
			// Real-time only with an explicit KYTY_AUDIO_RT=1 (#76; RunAsDevice alone is on unless =0, which would make the
			// KYTY_ACM_ASYNC worker real-time for everyone who already has that switch set). New behaviour stays opt-in.
			if (const char* rt = std::getenv("KYTY_AUDIO_RT"); rt != nullptr && std::strcmp(rt, "1") == 0) {
				Common::Thread::RunAsDevice("KYTY_AUDIO_RT");
			}
			for (;;) {
				std::pair<uint32_t, std::vector<AcmConvJob>> work;
				{
					std::unique_lock lock(g_acm_async_mutex);
					g_acm_async_cv.wait(lock, [] { return !g_acm_async_queue.empty(); });
					work = std::move(g_acm_async_queue.front());
					g_acm_async_queue.pop_front();
				}
				const auto t0 = Common::Sound::NowNs();
				for (const auto& job: work.second) {
					acm_conv_run_job(job);
				}
				Common::Sound::g_other_conv_ns.fetch_add(Common::Sound::NowNs() - t0, std::memory_order_relaxed);
				Common::Sound::g_conv_jobs.fetch_add(work.second.size(), std::memory_order_relaxed);
				acm_ahead_start();
				{
					std::lock_guard lock(g_acm_async_mutex);
					g_acm_async_done = work.first;
				}
				g_acm_async_done_cv.notify_all();
			}
		}).detach();
		return true;
	}();
	(void)started;
	{
		std::lock_guard lock(g_acm_async_mutex);
		g_acm_async_queue.emplace_back(batch, std::move(jobs));
	}
	g_acm_async_cv.notify_one();
}
// Until the thread has finished `batch` and everything started before it (batch ids grow by one; at most 100 ms).
static void acm_async_wait(uint32_t batch) {
	const auto t0      = std::chrono::steady_clock::now();
	const bool on_main = Common::Sound::OnMainThread();
	bool       blocked = false;
	{
		std::unique_lock lock(g_acm_async_mutex);
		const auto done = [&] { return static_cast<int32_t>(g_acm_async_done - batch) >= 0; };
		if (!done()) {
			blocked = true;
			if (!g_acm_async_done_cv.wait_for(lock, std::chrono::milliseconds(100), done)) {
				g_acm_async_expired++;
			}
		}
		g_acm_async_waits++;
		if (blocked && on_main) {
			Common::Sound::g_main_wait_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
			                                            std::chrono::steady_clock::now() - t0).count()), std::memory_order_relaxed);
		}
		if (blocked) {
			g_acm_async_blocked++;
			g_acm_async_blocked_ns += static_cast<uint64_t>(
			    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
		}
		if (g_acm_async_waits % 20000 == 0) {
			std::fprintf(stderr, "[acm] async: %llu waits, %llu blocked (%.1f us each), %llu expired\n", static_cast<unsigned long long>(g_acm_async_waits),
			             static_cast<unsigned long long>(g_acm_async_blocked),
			             g_acm_async_blocked != 0 ? static_cast<double>(g_acm_async_blocked_ns) / 1000.0 / g_acm_async_blocked : 0.0,
			             static_cast<unsigned long long>(g_acm_async_expired));
		}
	}
}

// A batch starts (or is waited for): the jobs recorded so far run, in order.
static void acm_conv_flush() {
	std::vector<AcmConvJob> jobs;
	{
		std::lock_guard lock(g_acm_pending_mutex);
		jobs.swap(g_acm_pending);
	}
	if (jobs.empty()) {
		return;
	}
	const auto t0 = Common::Sound::NowNs();
	for (const auto& job: jobs) {
		acm_conv_run_job(job);
	}
	(Common::Sound::OnMainThread() ? Common::Sound::g_main_conv_ns : Common::Sound::g_other_conv_ns)
	    .fetch_add(Common::Sound::NowNs() - t0, std::memory_order_relaxed);
	Common::Sound::g_conv_jobs.fetch_add(jobs.size(), std::memory_order_relaxed);
	acm_ahead_start();
}

int KYTY_SYSV_ABI AcmContextCreate(AcmContextId* context) {
	PRINT_NAME();

	EXIT_NOT_IMPLEMENTED(context == nullptr);

	*context = g_acm_next_context.fetch_add(1, std::memory_order_relaxed);
	g_acm_contexts.fetch_add(1, std::memory_order_relaxed);

	LOGF("\t context = %" PRIu32 "\n", *context);

	return OK;
}

int KYTY_SYSV_ABI AcmContextDestroy(AcmContextId context) {
	PRINT_NAME();
	LOGF("\t context = %" PRIu32 "\n", context);
	if (g_acm_contexts.fetch_sub(1, std::memory_order_relaxed) <= 1) {
		g_acm_contexts.store(0, std::memory_order_relaxed);
		acm_cache_clear();
	}
	return OK;
}

int KYTY_SYSV_ABI AcmBatchStartBuffer(AcmContextId context, const void* batch_commands,
                                      size_t batch_size, AcmBatchError* batch_error,
                                      AcmBatchId* batch) {
	PRINT_NAME();
	const bool async = acm_async();
	if (!async) {
		acm_conv_flush();
	}

	EXIT_NOT_IMPLEMENTED(batch == nullptr);

	if (batch_error != nullptr) {
		std::memset(batch_error, 0, sizeof(AcmBatchError));
	}

	*batch = g_acm_next_batch.fetch_add(1, std::memory_order_relaxed);
	if (async) {
		std::vector<AcmConvJob> jobs;
		{
			std::lock_guard lock(g_acm_pending_mutex);
			jobs.swap(g_acm_pending);
		}
		acm_async_start(*batch, std::move(jobs));
	}

	return OK;
}

int KYTY_SYSV_ABI AcmBatchStartBuffers(AcmContextId context, uint32_t batch_info_count,
                                       const AcmBatchInfo* const batch_info[],
                                       AcmBatchError* batch_error, AcmBatchId* batch) {
	PRINT_NAME();
	const bool async = acm_async();
	if (!async) {
		acm_conv_flush();
	}

	EXIT_NOT_IMPLEMENTED(batch_info_count != 0 && batch_info == nullptr);
	EXIT_NOT_IMPLEMENTED(batch == nullptr);

	if (batch_error != nullptr) {
		std::memset(batch_error, 0, sizeof(AcmBatchError));
	}

	*batch = g_acm_next_batch.fetch_add(1, std::memory_order_relaxed);
	if (async) {
		std::vector<AcmConvJob> jobs;
		{
			std::lock_guard lock(g_acm_pending_mutex);
			jobs.swap(g_acm_pending);
		}
		acm_async_start(*batch, std::move(jobs));
	}

	return OK;
}

int KYTY_SYSV_ABI AcmBatchWait(AcmContextId context, AcmBatchId batch, uint32_t timeout) {
	if (acm_async()) {
		acm_async_wait(batch);
		bool pending = false;
		{
			std::lock_guard lock(g_acm_pending_mutex);
			pending = !g_acm_pending.empty();
		}
		if (pending) { // they run now, as before, but after every batch started before them
			acm_async_wait(g_acm_next_batch.load(std::memory_order_relaxed) - 1);
		}
	}
	acm_conv_flush(); // jobs recorded but not started yet run now, as before
	return OK;
}

int KYTY_SYSV_ABI AcmBatchJobNotification(AcmBatchInfo* batch_info) {
	PRINT_NAME();
	acm_advance_batch(batch_info, 2 * 16);
	return OK;
}

int KYTY_SYSV_ABI AcmBatchJobPriority(AcmBatchInfo* batch_info, uint32_t priority) {
	PRINT_NAME();
	(void)batch_info;
	(void)priority;
	return OK;
}

int KYTY_SYSV_ABI AcmConvReverbSharedInput(AcmBatchInfo* batch_info, uint32_t block_count, void* in,
                                           uint32_t count, const void* const ir[],
                                           const float* gain, void* const out[]) {
	PRINT_NAME();
	if (block_count == 1) {
		acm_conv_record(in, count, ir, gain, out);
	}
	acm_advance_batch(batch_info, 1024);
	return OK;
}

int KYTY_SYSV_ABI AcmConvReverbSharedIr(AcmBatchInfo* batch_info, uint32_t block_count,
                                        const void* ir, uint32_t count, void* const in[],
                                        const float* gain, void* const out[]) {
	PRINT_NAME();
	(void)block_count;
	(void)ir;
	(void)count;
	(void)in;
	(void)gain;
	(void)out;
	acm_advance_batch(batch_info, 1024);
	return OK;
}

int KYTY_SYSV_ABI AcmFft(AcmBatchInfo* batch_info, int size, int count, int input_format,
                         const void* const input[], int output_format, void* const output[],
                         uint32_t flags) {
	PRINT_NAME();
	acm_fft_execute(size, count, input_format, input, output_format, output, flags);
	acm_advance_batch(batch_info, 256);
	return OK;
}

int KYTY_SYSV_ABI AcmIfft(AcmBatchInfo* batch_info, int size, int count, int input_format,
                          const void* const input[], int output_format, void* const output[],
                          uint32_t flags) {
	PRINT_NAME();
	(void)size;
	(void)count;
	(void)input_format;
	(void)input;
	(void)output_format;
	(void)output;
	(void)flags;
	acm_advance_batch(batch_info, 256);
	return OK;
}

// sceAcm_Panner: 256 samples of every source, each through a filter of its own (source mode 1) or none (mode 0), times a gain per output
// that moves in a line from where the last job left it to the record's target, summed into the outputs.
//   parameter record: u32 0; mode 1: b0 b1 b2 a1 a2; then the target gains, one an output
//   state record:     mode 1: the filter's two values; then the gains reached, one an output; jobs of a batch share it
// What is known and how: the interface from firmware 13.40's argument checks (AnyPS5, read in Project Ariel's notes); the records, the
// filter's form and signs, the aliasing and the overwriting from the two titles that call it (PPSA07631's reverb of traced sound, whose own
// CPU version has the same filters; both titles' bus mixer). Inferred: that the state is written back (consecutive blocks are given one
// state) and the line's points, (i + 1) / 256 (those of the bus mixer's CPU version). Not known, so not computed: source mode 2, output mode
// 1, a first word of 1. No console was measured.
constexpr uint32_t kPannerSamples = 256;
constexpr uint32_t kPannerLanes   = 8; // sources worked on together
constexpr uint32_t kPannerOutputs = 36;

// The filters ring out into silence: denormals are flushed while a job runs, and the title's own setting is put back.
class PannerFloatMode {
public:
	PannerFloatMode() {
#if defined(__AVX2__) && defined(__FMA__)
		m_saved = _mm_getcsr();
		_mm_setcsr(m_saved | 0x8040u); // FTZ, DAZ
#endif
	}
	~PannerFloatMode() {
#if defined(__AVX2__) && defined(__FMA__)
		_mm_setcsr(m_saved);
#endif
	}
	PannerFloatMode(const PannerFloatMode&)            = delete;
	PannerFloatMode& operator=(const PannerFloatMode&) = delete;

private:
	[[maybe_unused]] unsigned m_saved = 0;
};

static void acm_panner_run(uint32_t source_count, const float* const sources[], bool filtered, uint32_t channel_count, const void* const parameters[],
                           void* const states[], const float* const inputs[], float* const outputs[]) {
	using Lanes = std::array<float, kPannerLanes>;
	const PannerFloatMode mode;
	// An output may be the memory of a source (PPSA07631): nothing is written before every source has been read.
	alignas(32) static thread_local std::array<std::array<float, kPannerSamples>, kPannerOutputs> sum;
	alignas(32) std::array<Lanes, kPannerSamples>                                               block;
	for (uint32_t c = 0; c < channel_count; c++) {
		if (inputs != nullptr && inputs[c] != nullptr) { // what the outputs start from (by the argument's place; no title passes it)
			std::copy_n(inputs[c], kPannerSamples, sum[c].begin());
		} else {
			sum[c].fill(0.0f);
		}
	}
	const uint32_t target_at = filtered ? 6 : 1, reached_at = filtered ? 2 : 0; // in floats
	for (uint32_t first = 0; first < source_count; first += kPannerLanes) {
		const uint32_t lanes = std::min(kPannerLanes, source_count - first);
		if (lanes < kPannerLanes) {
			block = {};
		}
		for (uint32_t l = 0; l < lanes; l++) {
			const float* in = sources[first + l];
			for (uint32_t i = 0; i < kPannerSamples; i++) {
				block[i][l] = in[i];
			}
		}
		if (filtered) {
			alignas(32) Lanes b0 {}, b1 {}, b2 {}, a1 {}, a2 {}, z1 {}, z2 {};
			for (uint32_t l = 0; l < lanes; l++) {
				const auto* p = static_cast<const float*>(parameters[first + l]);
				const auto* z = static_cast<const float*>(states[first + l]);
				b0[l] = p[1], b1[l] = p[2], b2[l] = p[3], a1[l] = p[4], a2[l] = p[5], z1[l] = z[0], z2[l] = z[1];
			}
			for (auto& x: block) {
				for (uint32_t l = 0; l < kPannerLanes; l++) {
					const float y = b0[l] * x[l] + z1[l];
					z1[l]         = b1[l] * x[l] - a1[l] * y + z2[l];
					z2[l]         = b2[l] * x[l] - a2[l] * y;
					x[l]          = y;
				}
			}
			for (uint32_t l = 0; l < lanes; l++) {
				auto* z = static_cast<float*>(states[first + l]);
				z[0] = z1[l], z[1] = z2[l];
			}
		}
		for (uint32_t c = 0; c < channel_count; c++) {
			alignas(32) Lanes from {}, step {};
			for (uint32_t l = 0; l < lanes; l++) {
				auto*       reached = static_cast<float*>(states[first + l]) + reached_at + c;
				const float target  = static_cast<const float*>(parameters[first + l])[target_at + c];
				from[l]             = *reached;
				step[l]             = (target - *reached) / static_cast<float>(kPannerSamples);
				*reached            = target;
			}
			for (uint32_t i = 0; i < kPannerSamples; i++) {
				const float at = static_cast<float>(i + 1);
				float       v  = 0.0f;
				for (uint32_t l = 0; l < kPannerLanes; l++) {
					v += block[i][l] * (from[l] + at * step[l]);
				}
				sum[c][i] += v;
			}
		}
	}
	for (uint32_t c = 0; c < channel_count; c++) {
		std::copy_n(sum[c].begin(), kPannerSamples, outputs[c]);
	}
}

static bool acm_panner_sound(uint32_t count, const float* const buffers[]) {
	for (uint32_t n = 0; n < count; n++) {
		if (std::any_of(buffers[n], buffers[n] + kPannerSamples, [](float v) { return v != 0.0f; })) {
			return true;
		}
	}
	return false;
}

int KYTY_SYSV_ABI AcmPanner(AcmBatchInfo* batch_info, uint32_t source_count, const float* const sources[],
                            uint32_t source_mode, uint32_t output_mode, uint32_t channel_count,
                            const void* const parameters[], void* const matrices[],
                            const float* const inputs[], float* const outputs[]) {
	PRINT_NAME();
	// KYTY_ACM_PANNER=0: the outputs are left as they are, as before 2026-12-25.
	static const bool on = [] {
		const char* v = std::getenv("KYTY_ACM_PANNER");
		return v == nullptr || v[0] != '0';
	}();
	const auto all = [](uint32_t count, const auto* list) {
		return acm_pointer(list) && std::all_of(list, list + count, [](const void* p) { return acm_pointer(p); });
	};
	const bool valid = source_count != 0 && source_count <= 0xffff && channel_count != 0 && channel_count <= kPannerOutputs &&
	                   all(source_count, sources) && all(source_count, parameters) && all(source_count, matrices) && all(channel_count, outputs);
	bool       known = valid && source_mode <= 1 && output_mode == 0;
	for (uint32_t n = 0; known && n < source_count; n++) {
		known = *static_cast<const uint32_t*>(parameters[n]) == 0;
	}

	// live.log: the 1st, 10th, 100th ... call of each kind, with whether there is sound in it.
	static std::array<std::atomic<uint64_t>, 16> calls {};
	const size_t   kind = std::min(source_mode, 3u) * 4u + (output_mode != 0 ? 2u : 0u) + (inputs != nullptr ? 1u : 0u);
	const uint64_t call = calls[kind].fetch_add(1, std::memory_order_relaxed) + 1;
	uint64_t       step = 1;
	while (step < call) {
		step *= 10;
	}
	if (step == call) {
		char line[256];
		std::snprintf(line, sizeof(line), "[acm] sceAcm_Panner, source mode %u, output mode %u%s, call %llu: %u sources (%s) into %u outputs (%s before): %s",
		              source_mode, output_mode, inputs != nullptr ? ", with inputs" : "", static_cast<unsigned long long>(call), source_count,
		              !valid ? "?" : acm_panner_sound(source_count, sources) ? "sound" : "silent", channel_count,
		              !valid ? "?" : acm_panner_sound(channel_count, outputs) ? "sound" : "silent",
		              !on ? "left out (KYTY_ACM_PANNER=0)" : known ? "mixed" : "not computed, a form that is not known");
		Common::Live::Stat(line);
	}
	// At the call, as AcmFft: the title has written every record by then, and reads the outputs only after its wait.
	if (on && known) {
		acm_panner_run(source_count, sources, source_mode == 1, channel_count, parameters, matrices, inputs, outputs);
	}
	acm_advance_batch(batch_info, 512);
	return OK;
}

} // namespace Acm

} // namespace Libs::Audio
