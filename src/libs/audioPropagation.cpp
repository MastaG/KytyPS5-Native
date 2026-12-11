#include "libs/audioPropagation.h"

#include "common/liveFlags.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#if defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#define KYTY_AUDIO_PROPAGATION_AVX2 1
#endif

namespace Libs::Audio::Propagation {

namespace {

Common::Live::Int g_enabled("KYTY_AUDIO_PROPAGATION", 0);
Common::Live::Int g_gain_percent("KYTY_AUDIO_PROPAGATION_GAIN", 100);
// The Home menu's level once the player has touched the row (-1: not touched, the switches above apply).
std::atomic<int>  g_menu_level {-1};
std::atomic<bool> g_used {false};

int GainPercent() {
	const int menu = g_menu_level.load(std::memory_order_relaxed);
	return menu > 0 ? menu : g_gain_percent.Get();
}
Common::Live::Int g_reflect_percent("KYTY_AUDIO_PROPAGATION_REFLECT", 60);
Common::Live::Int g_log("KYTY_AUDIO_PROPAGATION_LOG", 0);

constexpr uint32_t kMaxPaths      = 32;  // Saros sends 18 per source
constexpr uint32_t kMaxSources    = 128; // each holds a 128 KiB input ring: at most 16 MiB
constexpr uint32_t kMaxFrames     = 8192;
constexpr uint32_t kRingFrames    = 1u << 15; // 0.68 s at 48 kHz
constexpr uint32_t kRingMask      = kRingFrames - 1;
constexpr uint32_t kRingMirror    = 16; // the ring's first frames again after its end: 9 frames read in one piece
constexpr uint32_t kMaxDelayFrames = kRingFrames - kMaxFrames - 4; // paths up to ~200 m
constexpr float    kMaxDelay      = static_cast<float>(kMaxDelayFrames);
constexpr float    kSampleRate    = 48000.0f;
constexpr float    kSpeedOfSound  = 343.0f;
constexpr uint64_t kPathTag       = uint64_t {1} << 63;
constexpr uint32_t kStatsInterval = 480; // renders, ~10 s of one source

struct PathState {
	Path                 latest {};
	float                latest_gain = 0.0f;
	bool                 pending     = false; // set since the last render
	bool                 active      = false; // gains not all zero at the end of the last render
	float                delay       = 0.0f;  // frames
	std::array<float, 4> gains {};
};

struct Source {
	std::array<float, 3>             position {};
	bool                             has_position = false;
	std::vector<float>               ring; // mono input history, kRingFrames + kRingMirror once input arrived
	uint32_t                         write        = 0; // ring index after the newest frame
	uint32_t                         block_frames = 0; // frames of the newest block not rendered yet
	uint64_t                         total        = 0; // frames taken since the source appeared
	uint64_t                         loud_end     = 0; // `total` just after the newest non-zero frame (0: none)
	std::array<PathState, kMaxPaths> paths {};
};

struct Stats {
	uint64_t renders = 0, paths = 0, frames = 0, quiet = 0;
	float    peak    = 0.0f;
};

// Tests: the plain loop instead of AVX2, and rendering quiet sources anyway.
bool g_test_scalar  = false;
bool g_test_no_skip = false;

std::mutex                                        g_mutex;
std::unordered_map<uint64_t, std::unique_ptr<Source>> g_sources;
std::atomic_bool                                  g_was_enabled {false};
Stats                                             g_stats;

void LogOnce(const char* key, const char* line) {
	if (g_log.Get() != 0) {
		Common::Live::StatOnce(key, line);
	}
}

// Under g_mutex. A switch from off to on starts from nothing: no stale input or paths from before.
void SyncEnabledLocked() {
	if (!g_was_enabled.exchange(true)) {
		g_sources.clear();
		g_stats = {};
	}
}

Source* FindLocked(uint64_t handle, bool create) {
	if (const auto it = g_sources.find(handle); it != g_sources.end()) {
		return it->second.get();
	}
	if (!create) {
		return nullptr;
	}
	if (g_sources.size() >= kMaxSources) {
		LogOnce("audio-propagation-source-cap", "audio-propagation: more than 128 sources, the rest are not rendered");
		return nullptr;
	}
	return g_sources.emplace(handle, std::make_unique<Source>()).first->second.get();
}

float Distance(const float* a, const float* b) {
	const float x = a[0] - b[0];
	const float y = a[1] - b[1];
	const float z = a[2] - b[2];
	return std::sqrt(x * x + y * y + z * z);
}

// The delay (frames) and per-channel gains a path asks for now; false if it carries nothing.
bool PathTarget(const Source& s, const PathState& p, float* delay, std::array<float, 4>* gains) {
	const Path&    path = p.latest;
	const uint32_t n    = path.num_points;
	if (path.desc.id != kDescPath || n < 3 || n > 4 || !s.has_position) {
		// Two points would be the direct path, which Saros renders itself into the same bus.
		if (path.desc.id == kDescPath && n == 2) {
			LogOnce("audio-propagation-two-points", "audio-propagation: a path with 2 points (direct?) is not rendered");
		}
		return false;
	}
	const float* points[4] = {s.position.data(), path.points[1].position, path.points[2].position,
	                          path.points[3].position};
	float        length    = 0.0f;
	for (uint32_t k = 0; k + 1 < n; k++) {
		length += Distance(points[k], points[k + 1]);
	}
	const float* listener  = points[n - 1];
	const float* last_hit  = points[n - 2];
	const float  direction[3] = {last_hit[0] - listener[0], last_hit[1] - listener[1], last_hit[2] - listener[2]};
	const float  direct       = Distance(points[0], listener);

	// Relative to the direct path: the input is taken to carry the direct path's own distance attenuation already.
	float gain = static_cast<float>(GainPercent()) / 100.0f * p.latest_gain *
	             std::min(1.0f, std::max(direct, 1.0f) / std::max(length, 1.0f));
	const float reflect = static_cast<float>(g_reflect_percent.Get()) / 100.0f;
	for (uint32_t k = 1; k + 1 < n; k++) {
		gain *= reflect * path.points[k].gain;
	}
	if (!std::isfinite(length) || !std::isfinite(gain) || !(gain > 0.0f)) {
		return false;
	}
	*delay = std::min(length / kSpeedOfSound * kSampleRate, kMaxDelay);
	float encoded[4];
	EncodeFirstOrder(direction, encoded);
	for (int c = 0; c < 4; c++) {
		(*gains)[c] = gain * encoded[c];
	}
	return true;
}

// Adds one path into `out`: frame i reads the input at ring position start + i * advance (linear interpolation) and is
// weighted by gains + gain_step * i per channel. Positions are kept in double and split into a whole frame and a
// fraction per frame (scalar) or per 8 frames (AVX2), so the fraction keeps ~20 bits wherever in the ring it falls.
void MixPathScalar(const float* ring, float* out, uint32_t frames, uint32_t from, double start, double advance,
                   const std::array<float, 4>& gains, const std::array<float, 4>& gain_step) {
	for (uint32_t i = from; i < frames; i++) {
		const double pos  = start + advance * static_cast<double>(i);
		const double fl   = std::floor(pos);
		const float  frac = static_cast<float>(pos - fl);
		const float* r    = ring + (static_cast<uint32_t>(static_cast<int64_t>(fl)) & kRingMask);
		const float  x    = r[0] + (r[1] - r[0]) * frac;
		const auto   fi   = static_cast<float>(i);
		for (int c = 0; c < 4; c++) {
			out[c * frames + i] += x * (gains[c] + gain_step[c] * fi);
		}
	}
}

void MixPath(const float* ring, float* out, uint32_t frames, double start, double advance,
             const std::array<float, 4>& gains, const std::array<float, 4>& gain_step) {
	uint32_t i = 0;
#ifdef KYTY_AUDIO_PROPAGATION_AVX2
	if (!g_test_scalar) {
		const __m256 lanes = _mm256_setr_ps(0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f);
		const __m256 adv   = _mm256_set1_ps(static_cast<float>(advance));
		__m256       g[4], gs[4];
		for (int c = 0; c < 4; c++) {
			g[c]  = _mm256_set1_ps(gains[c]);
			gs[c] = _mm256_set1_ps(gain_step[c]);
		}
		for (; i + 8 <= frames; i += 8) {
			const double   pos   = start + advance * static_cast<double>(i);
			const double   whole = std::floor(pos);
			const auto     base  = static_cast<uint32_t>(static_cast<int64_t>(whole));
			const __m256   rel   = _mm256_fmadd_ps(lanes, adv, _mm256_set1_ps(static_cast<float>(pos - whole)));
			const __m256   fl    = _mm256_floor_ps(rel);
			const __m256   frac  = _mm256_sub_ps(rel, fl);
			__m256         x;
			if (_mm256_movemask_ps(_mm256_cmp_ps(fl, lanes, _CMP_EQ_OQ)) == 0xff) {
				// Eight consecutive frames (a still path always, a moving one mostly): two loads.
				const float* r = ring + (base & kRingMask);
				const __m256 a = _mm256_loadu_ps(r);
				x              = _mm256_fmadd_ps(_mm256_sub_ps(_mm256_loadu_ps(r + 1), a), frac, a);
			} else {
				alignas(32) float fls[8], fracs[8], xs[8];
				_mm256_store_ps(fls, fl);
				_mm256_store_ps(fracs, frac);
				for (int l = 0; l < 8; l++) {
					const float* r = ring + ((base + static_cast<uint32_t>(static_cast<int32_t>(fls[l]))) & kRingMask);
					xs[l]          = r[0] + (r[1] - r[0]) * fracs[l];
				}
				x = _mm256_load_ps(xs);
			}
			const __m256 fi = _mm256_add_ps(_mm256_set1_ps(static_cast<float>(i)), lanes);
			for (int c = 0; c < 4; c++) {
				float* o = out + c * frames + i;
				_mm256_storeu_ps(o, _mm256_fmadd_ps(x, _mm256_fmadd_ps(gs[c], fi, g[c]), _mm256_loadu_ps(o)));
			}
		}
	}
#endif
	MixPathScalar(ring, out, frames, i, start, advance, gains, gain_step);
}

// Adds every path of `s` for its newest block into `out` (4 planar channels of `frames`). Delay and gains move linearly
// from the last block's values to this block's, so moving paths glide (and a new or vanished path fades in or out over
// one block) instead of clicking. A source whose input has been all zero for longer than any delay adds exactly zero,
// so only its path state is moved on (`quiet`).
uint32_t RenderSourceLocked(Source* s, float* out, uint32_t frames, bool* quiet_out) {
	const float  inv_frames = 1.0f / static_cast<float>(frames);
	const double base       = static_cast<double>((s->write - frames) & kRingMask) + kRingFrames;
	const float* ring       = s->ring.data();
	const bool   quiet      = !g_test_no_skip && s->total - s->loud_end >= uint64_t {frames} + kMaxDelayFrames + 2;
	uint32_t     rendered   = 0;
	*quiet_out              = quiet;
	for (auto& p: s->paths) {
		float                target_delay = p.delay;
		std::array<float, 4> target_gains {};
		const bool           has          = p.pending && PathTarget(*s, p, &target_delay, &target_gains);
		p.pending                         = false;
		if (!has) {
			target_delay = p.delay;
			target_gains = {};
		}
		if (!p.active) {
			if (!has) {
				continue;
			}
			p.active = true;
			p.delay  = target_delay;
			p.gains  = {};
		}
		std::array<float, 4> gain_step {};
		for (int c = 0; c < 4; c++) {
			gain_step[c] = (target_gains[c] - p.gains[c]) * inv_frames;
		}
		if (!quiet) {
			// Frame i: delay p.delay + delay_step * i, so ring position base + i - delay.
			const double delay_step = (static_cast<double>(target_delay) - p.delay) / frames;
			MixPath(ring, out, frames, base - p.delay, 1.0 - delay_step, p.gains, gain_step);
		}
		p.delay = target_delay;
		p.gains = target_gains;
		p.active = has;
		rendered++;
	}
	return rendered;
}

} // namespace

bool Enabled() {
	if (!g_used.load(std::memory_order_relaxed)) {
		g_used.store(true, std::memory_order_relaxed);
	}
	const int  menu = g_menu_level.load(std::memory_order_relaxed);
	const bool on   = menu >= 0 ? menu > 0 : g_enabled.Get() != 0;
	if (!on) {
		g_was_enabled.store(false);
	}
	return on;
}

int MenuLevel() {
	const int menu = g_menu_level.load(std::memory_order_relaxed);
	if (menu >= 0) {
		return menu;
	}
	return g_enabled.Get() != 0 ? std::max(GainPercent(), 1) : 0;
}

void SetMenuLevel(int percent) {
	g_menu_level.store(std::clamp(percent, 0, 400), std::memory_order_relaxed);
}

std::optional<std::string> MenuSaveLines() {
	const int menu = g_menu_level.load(std::memory_order_relaxed);
	if (menu < 0) {
		return std::nullopt;
	}
	if (menu == 0) {
		return std::string();
	}
	std::string out = "KYTY_AUDIO_PROPAGATION=1\n";
	if (menu != 100) {
		out += "KYTY_AUDIO_PROPAGATION_GAIN=" + std::to_string(menu) + "\n";
	}
	return out;
}

bool Used() {
	return g_used.load(std::memory_order_relaxed);
}

uint64_t PathHandle(uint64_t source, uint32_t index) {
	return kPathTag | (source << 8u) | (index & 0xffu);
}

void SourceDestroy(uint64_t source) {
	std::lock_guard lock(g_mutex);
	g_sources.erase(source);
}

void SourceSetAttributes(uint64_t source, const Attribute* attributes, uint32_t num) {
	if (attributes == nullptr) {
		return;
	}
	std::lock_guard lock(g_mutex);
	SyncEnabledLocked();
	Source* s = FindLocked(source, true);
	if (s == nullptr) {
		return;
	}
	for (uint32_t i = 0; i < num; i++) {
		const Attribute& a = attributes[i];
		if (a.data == nullptr) {
			continue;
		}
		if (a.id == kAttrPosition && a.size >= 3 * sizeof(float)) {
			std::memcpy(s->position.data(), a.data, 3 * sizeof(float));
			s->has_position = std::isfinite(s->position[0]) && std::isfinite(s->position[1]) && std::isfinite(s->position[2]);
		} else if (a.id == kAttrInput && a.size >= sizeof(InputSamples)) {
			InputSamples in {};
			std::memcpy(&in, a.data, sizeof(in));
			const uint32_t frames = in.bytes / 4;
			if (in.samples == nullptr || frames == 0 || frames > kMaxFrames) {
				LogOnce("audio-propagation-input", "audio-propagation: input block not taken (null, empty or over 8192 frames)");
				continue;
			}
			if (s->ring.empty()) {
				s->ring.assign(kRingFrames + kRingMirror, 0.0f);
			}
			uint64_t loud_end = 0;
			for (uint32_t k = 0; k < frames; k++) {
				const float    v   = std::isfinite(in.samples[k]) ? in.samples[k] : 0.0f;
				const uint32_t idx = (s->write + k) & kRingMask;
				s->ring[idx]       = v;
				if (idx < kRingMirror) {
					s->ring[kRingFrames + idx] = v;
				}
				if (v != 0.0f) {
					loud_end = s->total + k + 1;
				}
			}
			s->write        = (s->write + frames) & kRingMask;
			s->total += frames;
			s->block_frames = frames;
			if (loud_end != 0) {
				s->loud_end = loud_end;
			}
		}
	}
	if (g_log.Get() != 0) {
		char line[192];
		std::snprintf(line, sizeof(line), "audio-propagation: first source %#llx position (%.2f, %.2f, %.2f) block %u frames",
		              static_cast<unsigned long long>(source), s->position[0], s->position[1], s->position[2], s->block_frames);
		Common::Live::StatOnce("audio-propagation-first-source", line);
	}
}

void SourceSetAudioPath(uint64_t path_handle, const Path* path, float gain) {
	if (path == nullptr || (path_handle & kPathTag) == 0) {
		return;
	}
	const uint64_t source = (path_handle & ~kPathTag) >> 8u;
	const uint32_t index  = static_cast<uint32_t>(path_handle & 0xffu);
	if (index >= kMaxPaths) {
		LogOnce("audio-propagation-path-index", "audio-propagation: path index over 31, not rendered");
		return;
	}
	std::lock_guard lock(g_mutex);
	SyncEnabledLocked();
	Source* s = FindLocked(source, true);
	if (s == nullptr) {
		return;
	}
	PathState& p = s->paths[index];
	std::memcpy(&p.latest, path, sizeof(Path));
	p.latest_gain = gain;
	p.pending     = true;
	if (g_log.Get() != 0 && path->num_points >= 3 && path->num_points <= 4) {
		const PathPoint& r = path->points[1];
		char             line[256];
		std::snprintf(line, sizeof(line),
		              "audio-propagation: first path %u: %u points, gain %.3f, reflection (%.2f, %.2f, %.2f) material %#llx",
		              index, path->num_points, gain, r.position[0], r.position[1], r.position[2],
		              static_cast<unsigned long long>(r.material));
		Common::Live::StatOnce("audio-propagation-first-path", line);
	}
}

void SourceRender(const RenderInfo* infos, uint32_t num) {
	if (infos == nullptr) {
		return;
	}
	std::lock_guard lock(g_mutex);
	SyncEnabledLocked();
	for (uint32_t i = 0; i < num; i++) {
		const RenderInfo& info = infos[i];
		if (info.desc.id != kDescRender || info.output == nullptr) {
			continue;
		}
		Source* s = FindLocked(info.source, false);
		if (s == nullptr || s->ring.empty() || s->block_frames == 0) {
			continue;
		}
		const uint32_t frames = s->block_frames;
		if (info.output_bytes != uint64_t {4} * 4 * frames) {
			char line[160];
			std::snprintf(line, sizeof(line),
			              "audio-propagation: output of %llu bytes for %u frames is not first order (4 channels); not rendered",
			              static_cast<unsigned long long>(info.output_bytes), frames);
			LogOnce("audio-propagation-layout", line);
			continue;
		}
		bool           quiet = false;
		const uint32_t paths = RenderSourceLocked(s, info.output, frames, &quiet);
		s->block_frames      = 0;
		if (g_log.Get() == 0) {
			continue;
		}
		g_stats.renders++;
		g_stats.quiet += quiet ? 1 : 0;
		g_stats.paths += paths;
		g_stats.frames += frames;
		for (uint32_t k = 0; k < 4 * frames; k++) {
			g_stats.peak = std::max(g_stats.peak, std::fabs(info.output[k]));
		}
		if (g_stats.renders % kStatsInterval == 0) {
			char line[192];
			std::snprintf(line, sizeof(line),
			              "audio-propagation: %llu renders (%llu of the last %u quiet), %zu sources, %.1f paths per render, "
			              "%.0f frames per render, bus peak %.3f",
			              static_cast<unsigned long long>(g_stats.renders), static_cast<unsigned long long>(g_stats.quiet),
			              kStatsInterval, g_sources.size(), static_cast<double>(g_stats.paths) / kStatsInterval,
			              static_cast<double>(g_stats.frames) / kStatsInterval, g_stats.peak);
			Common::Live::Stat(line);
			g_stats.quiet  = 0;
			g_stats.paths  = 0;
			g_stats.frames = 0;
			g_stats.peak   = 0.0f;
		}
	}
}

void EncodeFirstOrder(const float direction[3], float out[4]) {
	constexpr float kHalfPi = 1.57079632679f;
	constexpr float kNorm   = 0.70710678f;
	const float     length  = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
	float           x = 0.0f, y = 0.0f, z = 0.0f;
	if (length > 0.0f) {
		x = direction[0] / length;
		y = direction[1] / length;
		z = direction[2] / length;
	}
	const float elevation = std::clamp(z * kHalfPi, -kHalfPi, kHalfPi);
	const float azimuth   = std::atan2(y, x);
	const float ce        = std::cos(elevation);
	out[0]                = kNorm;
	out[1]                = -kNorm * std::cos(azimuth) * ce;
	out[2]                = kNorm * std::sin(elevation);
	out[3]                = kNorm * std::sin(azimuth) * ce;
}

void ResetMenuForTests() {
	g_menu_level.store(-1, std::memory_order_relaxed);
}

void ResetForTests() {
	std::lock_guard lock(g_mutex);
	g_sources.clear();
	g_stats = {};
}

void SetFastPathsForTests(bool simd, bool skip_quiet) {
	std::lock_guard lock(g_mutex);
	g_test_scalar  = !simd;
	g_test_no_skip = !skip_quiet;
}

bool HasSimdForTests() {
#ifdef KYTY_AUDIO_PROPAGATION_AVX2
	return true;
#else
	return false;
#endif
}

} // namespace Libs::Audio::Propagation
