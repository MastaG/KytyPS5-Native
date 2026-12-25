#include "libs/acm.h"
#include "libs/errno.h"

#include <cmath>
#include <cstdint>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <random>
#include <thread>
#include <vector>

// The convolution reverb against a direct sum: a title's objects as libSceAcm takes them (the layouts AnyPS5 read out
// of libSceAcm.sprx), blocks fed one at a time, each job run when its batch starts.

namespace {

namespace Acm = Libs::Audio::Acm;

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "AcmConvReverbTests: failed: %s\n", text);
		std::abort();
	}
}

struct ReverbBuffer {
	void*       samples;
	const void* block_metadata;
};
struct ReverbInput {
	uint32_t                   block_size;
	uint32_t                   block_count;
	uint32_t                   channel_count;
	uint32_t                   sample_format;
	uint32_t                   current_block;
	uint32_t                   available_blocks;
	const ReverbBuffer* const* history;
	const void* const*         input_channels;
};
struct ReverbFilter {
	uint32_t                   block_size;
	uint32_t                   block_count;
	uint32_t                   channel_count;
	uint32_t                   sample_format;
	const void*                block_metadata;
	const ReverbBuffer* const* channels;
};
struct ReverbOutput {
	uint32_t     block_size;
	uint32_t     channel_count;
	void* const* transform;
	void* const* samples;
};

float* Blocks(size_t samples) {
	auto* p = static_cast<float*>(std::aligned_alloc(128, samples * sizeof(float)));
	Check(p != nullptr, "allocation");
	std::memset(p, 0, samples * sizeof(float));
	return p;
}

// `filter_blocks` blocks of impulse response over a ring of `ring_blocks`, `steps` blocks of input; a job is recorded
// and its batch started for each. The output must be the convolution, block for block, times the gain. `reuse`: the
// title clears its descriptors' pointers once a job is recorded, before the batch starts, and sets them again after it.
void Convolves(uint32_t block, uint32_t ring_blocks, uint32_t filter_blocks, uint32_t steps, float gain, bool reuse = false) {
	std::mt19937                          rng(block * 31u + filter_blocks);
	std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
	std::vector<float>                    h(static_cast<size_t>(filter_blocks) * block), x(static_cast<size_t>(steps) * block);
	for (auto& v: h) v = dist(rng) * 0.1f;
	for (auto& v: x) v = dist(rng);
	for (uint32_t i = 3 * block; i < 5 * block && i < x.size(); i++) x[i] = 0.0f; // (a silent stretch)

	float* ring      = Blocks(static_cast<size_t>(ring_blocks) * block);
	float* taps      = Blocks(static_cast<size_t>(filter_blocks) * block);
	float* fresh     = Blocks(block);
	float* transform = Blocks(2 * static_cast<size_t>(block));
	float* played    = transform + block; // (as the open-world title lays the two out: one buffer, the played block in its upper half)
	float* time_taps = Blocks(static_cast<size_t>(filter_blocks) * block);
	std::memcpy(time_taps, h.data(), h.size() * sizeof(float));

	// The impulse response goes through sceAcm_FFT block by block, as a title prepares it.
	std::vector<const void*> fft_in(filter_blocks);
	std::vector<void*>       fft_out(filter_blocks);
	for (uint32_t k = 0; k < filter_blocks; k++) {
		fft_in[k]  = time_taps + static_cast<size_t>(k) * block;
		fft_out[k] = taps + static_cast<size_t>(k) * block;
	}
	Check(Acm::AcmFft(nullptr, static_cast<int>(2 * block), static_cast<int>(filter_blocks), 0, fft_in.data(), 1, fft_out.data(), 1) == 0,
	      "AcmFft");

	ReverbBuffer        history {ring, nullptr};
	const ReverbBuffer* history_p = &history;
	const void*         fresh_p   = fresh;
	ReverbInput         input {block, ring_blocks, 1, 1, 0, 0, &history_p, &fresh_p};
	ReverbBuffer        tap_buffer {taps, nullptr};
	const ReverbBuffer* tap_p = &tap_buffer;
	ReverbFilter        filter {block, filter_blocks, 1, 1, nullptr, &tap_p};
	void*               transform_p = transform;
	void*               played_p    = played;
	ReverbOutput        output {block, 1, &transform_p, &played_p};
	const void*         filters[1] = {&filter};
	void*               outputs[1] = {&output};

	double worst = 0.0, peak = 0.0;
	for (uint32_t n = 0; n < steps; n++) {
		std::memcpy(fresh, x.data() + static_cast<size_t>(n) * block, block * sizeof(float));
		Check(Acm::AcmConvReverbSharedInput(nullptr, 1, &input, 1, filters, &gain, outputs) == 0, "AcmConvReverbSharedInput");
		if (reuse) {
			history.samples    = nullptr;
			tap_buffer.samples = nullptr;
			played_p           = nullptr;
			fresh_p            = nullptr;
		}
		// Nothing is computed before the batch starts: a title may still prepare its buffers.
		Acm::AcmBatchId batch = 0;
		Check(Acm::AcmBatchStartBuffers(1, 0, nullptr, nullptr, &batch) == 0, "AcmBatchStartBuffers");
		Check(Acm::AcmBatchWait(1, batch, 0) == 0, "AcmBatchWait"); // (KYTY_ACM_ASYNC=1: the job runs on the ACM thread)
		if (reuse) {
			history.samples    = ring;
			tap_buffer.samples = taps;
			played_p           = played;
			fresh_p            = fresh;
		}
		for (uint32_t i = 0; i < block; i++) {
			const size_t t      = static_cast<size_t>(n) * block + i;
			double       expect = 0.0;
			for (size_t m = 0; m < h.size() && m <= t; m++) expect += static_cast<double>(h[m]) * x[t - m];
			expect *= gain;
			worst = std::max(worst, std::fabs(expect - played[i]));
			peak  = std::max(peak, std::fabs(expect));
		}
	}
	std::printf("block %u, ring %u, filter %u blocks, %u steps: peak %.3f, worst error %.3g\n", block, ring_blocks, filter_blocks, steps, peak,
	            worst);
	Check(peak > 0.1, "the reference is not silent");
	Check(worst < 1e-4 * peak, "the output is the convolution");
	// The ring walks one block down a call, wrapping to the last, and holds at most its own length.
	Check(input.available_blocks == std::min(steps, ring_blocks), "available blocks");
	Check(input.current_block == (ring_blocks - (steps % ring_blocks)) % ring_blocks, "current block");

	std::free(ring);
	std::free(taps);
	std::free(fresh);
	std::free(transform);
	std::free(time_taps);
}

uint16_t Half(double v) {
	if (v == 0.0) {
		return 0;
	}
	int          e    = 0;
	const double m    = std::frexp(std::fabs(v), &e); // [0.5, 1)
	int          exp  = e - 1 + 15;
	auto         mant = static_cast<uint32_t>(std::lround((m * 2.0 - 1.0) * 1024.0));
	if (mant == 1024) {
		mant = 0;
		exp++;
	}
	if (exp <= 0) {
		return 0;
	}
	Check(exp < 31, "half range");
	return static_cast<uint16_t>((v < 0.0 ? 0x8000u : 0u) | (static_cast<uint32_t>(exp) << 10u) | mant);
}
double FromHalf(uint16_t h) {
	const double v = std::ldexp(static_cast<double>((h & 1023u) | 1024u), static_cast<int>((h >> 10u) & 31u) - 25);
	return (h & 0x7fffu) == 0 ? 0.0 : (h & 0x8000u) != 0 ? -v : v;
}

// A filter the title made itself: packed blocks of half-float spectra, the last ones short (their length in the
// buffer's metadata), never through sceAcm_FFT. The output must be the convolution with the samples those spectra hold.
void ConvolvesTitleSpectra(uint32_t block, uint32_t ring_blocks, uint32_t filter_blocks, uint32_t steps, float gain,
                           bool reused_slot = false) {
	std::mt19937                          rng(block * 17u + filter_blocks);
	std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
	std::vector<double>                   h(static_cast<size_t>(filter_blocks) * block);
	std::vector<float>                    x(static_cast<size_t>(steps) * block);
	for (auto& v: h) v = dist(rng) * 0.1;
	for (auto& v: x) v = dist(rng);
	const uint32_t n  = 2 * block;
	const double   pi = 3.14159265358979323846;

	std::vector<uint16_t> meta(static_cast<size_t>(filter_blocks) * 2);
	std::vector<uint16_t> packed;
	std::vector<double>   held(h.size(), 0.0); // (the samples the packed spectra hold)
	for (uint32_t k = 0; k < filter_blocks; k++) {
		const uint32_t bins = k + 2 >= filter_blocks ? block / (k + 1 == filter_blocks ? 4 : 2) : block;
		meta[2 * k] = meta[2 * k + 1] = static_cast<uint16_t>(bins * 4);
		std::vector<double> re(block, 0.0), im(block, 0.0);
		for (uint32_t bin = 0; bin < bins; bin++) {
			double sr = 0.0, si = 0.0;
			for (uint32_t i = 0; i < block; i++) {
				const double a = -2.0 * pi * bin * i / n;
				sr += h[static_cast<size_t>(k) * block + i] * std::cos(a);
				si += h[static_cast<size_t>(k) * block + i] * std::sin(a);
			}
			const uint16_t hr = Half(sr), hi = bin == 0 ? 0 : Half(si);
			packed.push_back(hr);
			packed.push_back(hi);
			re[bin] = FromHalf(hr);
			im[bin] = FromHalf(hi);
		}
		for (uint32_t i = 0; i < block; i++) {
			double v = re[0];
			for (uint32_t bin = 1; bin < block; bin++) {
				const double a = 2.0 * pi * bin * i / n;
				v += 2.0 * (re[bin] * std::cos(a) - im[bin] * std::sin(a));
			}
			held[static_cast<size_t>(k) * block + i] = v / n;
		}
	}
	// (noise behind the packed blocks, where blocks of a fixed size would be read)
	const size_t used = packed.size();
	packed.resize(static_cast<size_t>(filter_blocks) * block * 2 + 64, 0x7c00);
	for (size_t i = used; i < packed.size(); i++) packed[i] = static_cast<uint16_t>(0x5000u + (i * 7919u) % 0x2000u);
	if (reused_slot) {
		// The memory was an sceAcm_FFT output slot before the title freed it and wrote its own spectra there.
		const std::vector<uint16_t> written = packed;
		std::vector<float>          samples(2 * static_cast<size_t>(block), 0.25f);
		const void*                 fft_in[1]  = {samples.data()};
		void*                       fft_out[1] = {packed.data()};
		Check(Acm::AcmFft(nullptr, static_cast<int>(2 * block), 1, 0, fft_in, 1, fft_out, 1) == 0, "AcmFft");
		std::memcpy(packed.data(), written.data(), written.size() * sizeof(uint16_t));
	}

	float* ring      = Blocks(static_cast<size_t>(ring_blocks) * block);
	float* fresh     = Blocks(block);
	float* transform = Blocks(2 * static_cast<size_t>(block));
	float* played    = transform + block;

	ReverbBuffer        history {ring, nullptr};
	const ReverbBuffer* history_p = &history;
	const void*         fresh_p   = fresh;
	ReverbInput         input {block, ring_blocks, 1, 1, 0, 0, &history_p, &fresh_p};
	ReverbBuffer        tap_buffer {packed.data(), meta.data()};
	const ReverbBuffer* tap_p = &tap_buffer;
	ReverbFilter        filter {block, filter_blocks, 1, 1, nullptr, &tap_p};
	void*               transform_p = transform;
	void*               played_p    = played;
	ReverbOutput        output {block, 1, &transform_p, &played_p};
	const void*         filters[1] = {&filter};
	void*               outputs[1] = {&output};

	double worst = 0.0, peak = 0.0;
	for (uint32_t s = 0; s < steps; s++) {
		std::memcpy(fresh, x.data() + static_cast<size_t>(s) * block, block * sizeof(float));
		Check(Acm::AcmConvReverbSharedInput(nullptr, 1, &input, 1, filters, &gain, outputs) == 0, "AcmConvReverbSharedInput");
		Acm::AcmBatchId batch = 0;
		Check(Acm::AcmBatchStartBuffers(1, 0, nullptr, nullptr, &batch) == 0, "AcmBatchStartBuffers");
		Check(Acm::AcmBatchWait(1, batch, 0) == 0, "AcmBatchWait");
		for (uint32_t i = 0; i < block; i++) {
			const size_t t      = static_cast<size_t>(s) * block + i;
			double       expect = 0.0;
			for (size_t m = 0; m < held.size() && m <= t; m++) expect += held[m] * x[t - m];
			expect *= gain;
			worst = std::max(worst, std::fabs(expect - played[i]));
			peak  = std::max(peak, std::fabs(expect));
		}
	}
	std::printf("title spectra: block %u, ring %u, filter %u blocks, %u steps: peak %.3f, worst error %.3g\n", block, ring_blocks,
	            filter_blocks, steps, peak, worst);
	Check(peak > 0.1 && peak < 100.0, "the reference is sound");
	Check(worst < 1e-3 * peak, "the output is the convolution with the spectra's samples");
	std::free(ring);
	std::free(fresh);
	std::free(transform);
}

// Many reverbs, each at buffers of its own (txjc, superkeka dev d6185979): every one convolves exactly, and again after
// the tables dropped the entries no job named for KYTY_ACM_CACHE_IDLE_S (2 s here, set in main) and made them anew.
void EvictionKeepsConvolutionExact() {
	constexpr uint32_t block   = 128;
	constexpr uint32_t blocks  = 2;
	constexpr uint32_t reverbs = 300;
	float*             fresh   = Blocks(block);
	float*             out_buf = Blocks(2 * block);
	float*             played  = out_buf + block;
	fresh[0]                   = 1.0f;
	std::vector<float*> rings, taps_list, time_list;
	for (uint32_t n = 0; n < reverbs; ++n) {
		float* ring = Blocks(static_cast<size_t>(blocks) * block);
		float* taps = Blocks(static_cast<size_t>(blocks) * block);
		float* time = Blocks(static_cast<size_t>(blocks) * block);
		time[0]     = 0.5f;
		// (through sceAcm_FFT, as a title prepares it: a filter that did not go through it holds spectra)
		const void* fft_in[blocks]  = {time, time + block};
		void*       fft_out[blocks] = {taps, taps + block};
		Check(Acm::AcmFft(nullptr, static_cast<int>(2 * block), static_cast<int>(blocks), 0, fft_in, 1, fft_out, 1) == 0, "eviction AcmFft");
		rings.push_back(ring);
		taps_list.push_back(taps);
		time_list.push_back(time);
	}
	for (int pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			std::this_thread::sleep_for(std::chrono::milliseconds(2500)); // (every entry idle for longer than the limit)
		}
		for (uint32_t n = 0; n < reverbs; ++n) {
			ReverbBuffer        history {rings[n], nullptr};
			const ReverbBuffer* history_p = &history;
			const void*         fresh_p   = fresh;
			ReverbInput         input {block, blocks, 1, 1, 0, 0, &history_p, &fresh_p};
			ReverbBuffer        tap_buffer {taps_list[n], nullptr};
			const ReverbBuffer* tap_p = &tap_buffer;
			ReverbFilter        filter {block, blocks, 1, 1, nullptr, &tap_p};
			void*               transform_p = out_buf;
			void*               played_p    = played;
			ReverbOutput        output {block, 1, &transform_p, &played_p};
			const void*         filters[1] = {&filter};
			void*               outputs[1] = {&output};
			const float         gain       = 1.0f;
			played[0]                      = 0.0f;
			Check(Acm::AcmConvReverbSharedInput(nullptr, 1, &input, 1, filters, &gain, outputs) == 0, "eviction AcmConvReverbSharedInput");
			Acm::AcmBatchId batch = 0;
			Check(Acm::AcmBatchStartBuffers(1, 0, nullptr, nullptr, &batch) == 0, "eviction AcmBatchStartBuffers");
			const auto wait_from = std::chrono::steady_clock::now();
			Check(Acm::AcmBatchWait(1, batch, 0) == 0, "eviction AcmBatchWait");
			if (!(std::fabs(played[0] - 0.5f) < 1e-4f)) {
				// (what went wrong: 0 after a wait of 100 ms is a job that had not run when the wait gave up)
				std::fprintf(stderr, "eviction: pass %d, reverb %u: %g where 0.5 is expected, after a wait of %.1f ms\n", pass, n,
				             static_cast<double>(played[0]),
				             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wait_from).count());
				Check(false, "eviction impulse response mismatch");
			}
		}
	}
	std::printf("eviction: %u reverbs, twice, exact\n", reverbs);
	for (float* p: rings) std::free(p);
	for (float* p: taps_list) std::free(p);
	for (float* p: time_list) std::free(p);
	std::free(fresh);
	std::free(out_buf);
}

// sceAcm_Panner against the sums written out in double: filters with one state over four blocks, the output in the first source's
// memory (as PPSA07631 has it); gains moving in a line over the blocks without filters; more sources than are worked on at once.
void PannerMixes(uint32_t source_count, uint32_t channel_count, bool filtered, bool aliased) {
	constexpr uint32_t BLOCKS = 4, N = 256;
	std::vector<std::vector<float>> source(source_count, std::vector<float>(BLOCKS * N)), output(channel_count, std::vector<float>(BLOCKS * N, 7.0f));
	std::vector<std::array<float, 64>> parameter(source_count), state(source_count);
	std::vector<double>                expected(static_cast<size_t>(channel_count) * BLOCKS * N, 0.0);
	uint32_t                           seed   = 1;
	const auto                         random = [&] { return static_cast<float>(static_cast<int32_t>(seed = seed * 1664525u + 1013904223u) >> 8) / 8388608.0f; };
	const uint32_t                     head = filtered ? 6 : 1, reached = filtered ? 2 : 0;
	std::vector<std::vector<std::array<float, 64>>> blocks(BLOCKS, std::vector<std::array<float, 64>>(source_count));
	for (uint32_t s = 0; s < source_count; s++) {
		for (auto& v: source[s]) v = random();
		parameter[s] = {}, state[s] = {};
		const double k = std::tan(3.14159265358979 * 125.0 * (1u << (s % 6)) / 48000.0), n = 1.0 / (1.0 + k / 0.5 + k * k);
		const double b0 = n * k / 0.5, b2 = -b0, a1 = 2.0 * n * (k * k - 1.0), a2 = n * (1.0 - k / 0.5 + k * k);
		if (filtered) parameter[s][1] = float(b0), parameter[s][3] = float(b2), parameter[s][4] = float(a1), parameter[s][5] = float(a2);
		for (uint32_t c = 0; c < channel_count; c++) state[s][reached + c] = 0.25f * random();
		for (uint32_t b = 0; b < BLOCKS; b++) {
			blocks[b][s] = parameter[s];
			for (uint32_t c = 0; c < channel_count; c++) blocks[b][s][head + c] = b == 2 ? blocks[1][s][head + c] : 0.5f * random();
		}
		double z1 = 0, z2 = 0;
		std::vector<double> at(channel_count);
		for (uint32_t c = 0; c < channel_count; c++) at[c] = state[s][reached + c];
		for (uint32_t b = 0; b < BLOCKS; b++) {
			for (uint32_t i = 0; i < N; i++) {
				const double x = source[s][b * N + i];
				double       y = x;
				if (filtered) y = float(b0) * x + z1, z1 = -double(float(a1)) * y + z2, z2 = float(b2) * x - double(float(a2)) * y;
				for (uint32_t c = 0; c < channel_count; c++) {
					expected[(static_cast<size_t>(c) * BLOCKS + b) * N + i] += y * (at[c] + (blocks[b][s][head + c] - at[c]) * (i + 1) / N);
				}
			}
			for (uint32_t c = 0; c < channel_count; c++) at[c] = blocks[b][s][head + c];
		}
	}
	for (uint32_t b = 0; b < BLOCKS; b++) {
		std::vector<const float*> in;
		std::vector<const void*>  gains;
		std::vector<void*>        states;
		std::vector<float*>       out;
		for (uint32_t s = 0; s < source_count; s++) in.push_back(&source[s][b * N]), gains.push_back(blocks[b][s].data()), states.push_back(state[s].data());
		for (uint32_t c = 0; c < channel_count; c++) out.push_back(aliased ? &source[c][b * N] : &output[c][b * N]);
		Check(Acm::AcmPanner(nullptr, source_count, in.data(), filtered ? 1 : 0, 0, channel_count, gains.data(), states.data(), nullptr, out.data()) == OK,
		      "panner job");
	}
	double worst = 0;
	for (uint32_t c = 0; c < channel_count; c++) {
		for (uint32_t i = 0; i < BLOCKS * N; i++) {
			worst = std::max(worst, std::abs((aliased ? source[c][i] : output[c][i]) - expected[static_cast<size_t>(c) * BLOCKS * N + i]));
		}
	}
	std::printf("panner %u sources, %u outputs%s%s: largest difference %.2g\n", source_count, channel_count, filtered ? ", filtered" : "",
	            aliased ? ", in place" : "", worst);
	Check(worst < 2e-4 * std::sqrt(source_count), "panner output differs from the sums");
	for (uint32_t s = 0; s < source_count; s++) {
		for (uint32_t c = 0; c < channel_count; c++) Check(state[s][reached + c] == blocks[BLOCKS - 1][s][head + c], "the gains reached are kept");
	}
}

void PannerForms() {
	PannerMixes(6, 1, true, true);
	PannerMixes(6, 2, true, false);
	PannerMixes(1, 12, false, false);
	PannerMixes(21, 8, false, false);
	// Forms nobody knows leave the outputs alone.
	std::array<float, 256> in {}, out {};
	in.fill(1.0f), out.fill(5.0f);
	alignas(128) std::array<float, 32> gain {}, state {};
	const float*                       sources[] {in.data()};
	const void*                        gains[] {gain.data()};
	void*                              states[] {state.data()};
	float*                             outputs[] {out.data()};
	Check(Acm::AcmPanner(nullptr, 1, sources, 2, 0, 1, gains, states, nullptr, outputs) == OK && out[0] == 5.0f, "source mode 2 is not computed");
	Check(Acm::AcmPanner(nullptr, 1, sources, 0, 1, 1, gains, states, nullptr, outputs) == OK && out[0] == 5.0f, "output mode 1 is not computed");
	Check(Acm::AcmPanner(nullptr, 1, nullptr, 0, 0, 1, gains, states, nullptr, outputs) == OK && out[0] == 5.0f, "no sources");
	// The cost of PPSA07631's form.
	std::vector<std::array<float, 256>> bands(6, in);
	std::vector<std::array<float, 32>>  p(6), z(6);
	std::vector<const float*>           bp;
	std::vector<const void*>            pp;
	std::vector<void*>                  zp;
	for (int s = 0; s < 6; s++) p[s] = {0.0f, 0.1f, 0.0f, -0.1f, -1.8f, 0.81f, 1.0f}, bp.push_back(bands[s].data()), pp.push_back(p[s].data()), zp.push_back(z[s].data());
	const auto start = std::chrono::steady_clock::now();
	for (int n = 0; n < 20000; n++) Acm::AcmPanner(nullptr, 6, bp.data(), 1, 0, 1, pp.data(), zp.data(), nullptr, outputs);
	std::printf("panner, 6 filtered sources: %.2f us a job\n", std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 20000);
}

} // namespace

int main() {
	PannerForms();
	setenv("KYTY_ACM_CACHE_IDLE_S", "2", 0); // (EvictionKeepsConvolutionExact; read once, at the first job)
	Convolves(256, 8, 5, 40, 0.5f);   // (the ring longer than the filter)
	Convolves(256, 6, 6, 30, 1.0f);   // (as long)
	Convolves(128, 16, 3, 50, 0.25f); // (another block size)
	Convolves(512, 4, 4, 12, 1.0f);
	Convolves(256, 80, 78, 100, 1.0f); // (long enough for the two-level path, KYTY_ACM_TWO_LEVEL)
	Convolves(256, 8, 5, 40, 0.5f, true); // (the descriptors cleared between the job and its batch)
	ConvolvesTitleSpectra(128, 12, 6, 30, 0.5f);
	ConvolvesTitleSpectra(256, 80, 70, 90, 1.0f); // (long enough for the two-level path)
	ConvolvesTitleSpectra(128, 12, 6, 30, 0.5f, true); // (in memory that was an sceAcm_FFT output slot)
	EvictionKeepsConvolutionExact();
	std::printf("AcmConvReverbTests: ok\n");
	return 0;
}
