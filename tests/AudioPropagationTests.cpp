#include "libs/audioPropagation.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// The path renderer with Saros' layouts: encoding against the game's own direct-path encoder formula, delay and gain
// of one reflection, fade-out of a path that goes away, adding into the bus, layouts it must leave alone.

namespace {

namespace Ap = Libs::Audio::Propagation;

constexpr uint32_t kFrames = 1024;
constexpr float    kNorm   = 0.70710678f;

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "AudioPropagationTests: failed: %s\n", text);
		std::abort();
	}
}

bool Near(float a, float b, float eps) {
	return std::fabs(a - b) <= eps;
}

Ap::Path MakePath(uint32_t num_points, const float* reflection) {
	Ap::Path p {};
	p.desc = {Ap::kDescPath, 0, sizeof(Ap::Path)};
	for (auto& pt: p.points) {
		pt.desc = {Ap::kDescPoint, 0, sizeof(Ap::PathPoint)};
		pt.gain = 1.0f;
	}
	p.num_points = num_points;
	if (reflection != nullptr) {
		std::memcpy(p.points[1].position, reflection, 3 * sizeof(float));
	}
	return p; // the last point stays at the origin: the listener
}

void Feed(uint64_t source, const float* position, const float* samples) {
	Ap::InputSamples in {samples, kFrames * 4, 0, 0, 0};
	float            pos[4] = {position[0], position[1], position[2], 0.0f};
	Ap::Attribute    attrs[2] {};
	attrs[0] = {Ap::kAttrPosition, 0, pos, sizeof(pos), 0, 0};
	attrs[1] = {Ap::kAttrInput, 0, &in, sizeof(in), 0, 0};
	Ap::SourceSetAttributes(source, attrs, 2);
}

void Render(uint64_t source, float* out, uint64_t channels = 4) {
	Ap::RenderInfo info {};
	info.desc         = {Ap::kDescRender, 0, sizeof(Ap::RenderInfo)};
	info.source       = source;
	info.output       = out;
	info.output_bytes = channels * kFrames * 4;
	Ap::SourceRender(&info, 1);
}

void TestEncoder() {
	float out[4];
	const float ahead[3] = {1.0f, 0.0f, 0.0f};
	Ap::EncodeFirstOrder(ahead, out);
	Check(Near(out[0], kNorm, 1e-6f) && Near(out[1], -kNorm, 1e-6f) && Near(out[2], 0.0f, 1e-6f) && Near(out[3], 0.0f, 1e-6f),
	      "x axis");
	const float side[3] = {0.0f, 3.0f, 0.0f};
	Ap::EncodeFirstOrder(side, out);
	Check(Near(out[1], 0.0f, 1e-6f) && Near(out[3], kNorm, 1e-6f), "y axis");
	const float up[3] = {0.0f, 0.0f, 2.0f};
	Ap::EncodeFirstOrder(up, out);
	Check(Near(out[2], kNorm, 1e-6f) && Near(out[1], 0.0f, 1e-6f) && Near(out[3], 0.0f, 1e-6f), "z axis");
	// Elevation is linear in z/|d| (the game's approximation), not asin: z/|d| = 0.5 gives pi/4.
	const float half[3] = {std::sqrt(0.75f), 0.0f, 0.5f};
	Ap::EncodeFirstOrder(half, out);
	Check(Near(out[2], kNorm * std::sin(0.78539816f), 1e-5f), "linear elevation");
}

// Source 10 m ahead, one reflection at (5, 5, 0): 14.142 m, 1979.0 frames at 48 kHz; gain 0.6 (one reflection) times
// 10 / 14.142; arrival from (5, 5, 0), azimuth 45 degrees.
void TestOneReflection() {
	Ap::ResetForTests();
	const uint64_t source        = 7;
	const float    position[3]   = {10.0f, 0.0f, 0.0f};
	const float    reflection[3] = {5.0f, 5.0f, 0.0f};
	std::vector<float> impulse(kFrames, 0.0f), silence(kFrames, 0.0f), out(4 * kFrames), all;
	impulse[0] = 1.0f;
	for (int block = 0; block < 3; block++) {
		const Ap::Path path = MakePath(3, reflection);
		Ap::SourceSetAudioPath(Ap::PathHandle(source, 5), &path, 1.0f);
		Feed(source, position, block == 0 ? impulse.data() : silence.data());
		std::fill(out.begin(), out.end(), 0.0f);
		Render(source, out.data());
		all.insert(all.end(), out.begin(), out.end());
	}
	// Channel c of block b at all[b * 4 * kFrames + c * kFrames + i].
	auto at = [&](int c, uint32_t frame) { return all[(frame / kFrames) * 4 * kFrames + c * kFrames + frame % kFrames]; };
	const float length = 2.0f * std::sqrt(50.0f);
	const float delay  = length / 343.0f * 48000.0f;
	const auto  d0     = static_cast<uint32_t>(delay);
	const float gain   = 0.6f * 10.0f / length;
	float       energy_elsewhere = 0.0f;
	for (uint32_t f = 0; f < 3 * kFrames; f++) {
		if (f != d0 && f != d0 + 1) {
			energy_elsewhere += std::fabs(at(0, f));
		}
	}
	std::printf("delay %.2f frames, W at %u/%u: %.4f %.4f, expected sum %.4f, elsewhere %.6f\n", delay, d0, d0 + 1,
	            at(0, d0), at(0, d0 + 1), gain * kNorm, energy_elsewhere);
	Check(Near(at(0, d0) + at(0, d0 + 1), gain * kNorm, 1e-4f), "W gain and delay");
	Check(energy_elsewhere < 1e-6f, "nothing outside the delayed impulse");
	const float w = at(0, d0) + at(0, d0 + 1);
	Check(Near(at(1, d0) + at(1, d0 + 1), -w * std::cos(0.78539816f), 1e-4f), "channel 1 for 45 degrees");
	Check(Near(at(3, d0) + at(3, d0 + 1), w * std::sin(0.78539816f), 1e-4f), "channel 3 for 45 degrees");
	Check(Near(at(2, d0) + at(2, d0 + 1), 0.0f, 1e-6f), "no elevation");
}

// A path that goes away fades out over one block and is silent after; the renderer adds into what is in the bus.
void TestFadeAndAdd() {
	Ap::ResetForTests();
	const uint64_t     source        = 9;
	const float        position[3]   = {3.0f, 0.0f, 0.0f};
	const float        reflection[3] = {1.0f, 2.0f, 0.0f};
	std::vector<float> ones(kFrames, 1.0f), out(4 * kFrames);
	for (int block = 0; block < 4; block++) {
		const Ap::Path path = MakePath(3, reflection);
		Ap::SourceSetAudioPath(Ap::PathHandle(source, 0), &path, 1.0f);
		Feed(source, position, ones.data());
		std::fill(out.begin(), out.end(), 0.0f);
		Render(source, out.data());
	}
	const float steady = out[kFrames - 1];
	Check(steady > 0.01f, "steady signal on W");
	// Path off: Saros sends 0 points.
	const Ap::Path off = MakePath(0, nullptr);
	Ap::SourceSetAudioPath(Ap::PathHandle(source, 0), &off, 1.0f);
	Feed(source, position, ones.data());
	std::fill(out.begin(), out.end(), 0.0f);
	Render(source, out.data());
	Check(Near(out[0], steady, steady * 0.01f) && Near(out[kFrames - 1], 0.0f, steady * 0.01f), "fade over one block");
	Ap::SourceSetAudioPath(Ap::PathHandle(source, 0), &off, 1.0f);
	Feed(source, position, ones.data());
	std::fill(out.begin(), out.end(), 0.5f);
	Render(source, out.data());
	for (float v: out) {
		Check(v == 0.5f, "silent path leaves the bus as it was");
	}
	// Adding: a live path on top of a non-zero bus.
	for (int block = 0; block < 3; block++) {
		const Ap::Path path = MakePath(3, reflection);
		Ap::SourceSetAudioPath(Ap::PathHandle(source, 0), &path, 1.0f);
		Feed(source, position, ones.data());
		std::fill(out.begin(), out.end(), 0.5f);
		Render(source, out.data());
	}
	Check(Near(out[kFrames - 1], 0.5f + steady, 1e-4f), "adds into the bus");
}

// Layouts it must not touch: a 16-channel bus (third order, Astro Bot), unknown sources, wrong descriptors.
void TestLeavesOthersAlone() {
	Ap::ResetForTests();
	const uint64_t     source        = 11;
	const float        position[3]   = {3.0f, 0.0f, 0.0f};
	const float        reflection[3] = {1.0f, 2.0f, 0.0f};
	std::vector<float> ones(kFrames, 1.0f), out(16 * kFrames, 0.25f);
	for (int block = 0; block < 3; block++) {
		const Ap::Path path = MakePath(3, reflection);
		Ap::SourceSetAudioPath(Ap::PathHandle(source, 0), &path, 1.0f);
		Feed(source, position, ones.data());
		Render(source, out.data(), 16);
	}
	for (float v: out) {
		Check(v == 0.25f, "16-channel bus untouched");
	}
	Render(12345, out.data());
	for (float v: out) {
		Check(v == 0.25f, "unknown source untouched");
	}
	Ap::Path bad = MakePath(3, reflection);
	bad.desc.id  = 0x1234;
	Ap::SourceSetAudioPath(Ap::PathHandle(source, 1), &bad, 1.0f);
	Ap::SourceSetAudioPath(0x55, &bad, 1.0f); // not a handle PathHandle gave out
	Ap::SourceDestroy(source);
	Render(source, out.data());
	for (float v: out) {
		Check(v == 0.25f, "destroyed source untouched");
	}
}

// 18 paths moving at different speeds (one jumps by more than a block per block, so its read position runs backwards),
// input with silent stretches longer than the ring; 80 blocks. Returns every block's bus.
std::vector<float> Scenario(bool simd, bool skip_quiet) {
	Ap::ResetForTests();
	Ap::SetFastPathsForTests(simd, skip_quiet);
	const uint64_t     source = 21;
	std::vector<float> in(kFrames), out(4 * kFrames), all;
	uint32_t           seed = 12345;
	for (int block = 0; block < 80; block++) {
		const bool silent = (block >= 20 && block < 60);
		for (auto& v: in) {
			seed = seed * 1664525u + 1013904223u;
			v    = silent ? 0.0f : static_cast<float>(static_cast<int32_t>(seed >> 8) - (1 << 23)) / (1 << 23);
		}
		for (uint32_t k = 0; k < 18; k++) {
			const float speed = k == 17 ? 40.0f : 0.05f * k; // meters per block
			const float m     = speed * static_cast<float>(block % 5);
			const float r1[3] = {3.0f + k + m, 2.0f * k - 10.0f, 0.5f * k};
			Ap::Path    p     = MakePath(k % 3 == 0 ? 4 : 3, r1);
			const float r2[3] = {-4.0f + k, 5.0f - m, 1.0f};
			std::memcpy(p.points[2].position, p.num_points == 4 ? r2 : r1 + 0, 3 * sizeof(float));
			if (p.num_points == 3) {
				std::memset(p.points[2].position, 0, sizeof(p.points[2].position));
			}
			if (block == 40 + static_cast<int>(k)) {
				p.num_points = 0; // a path that goes away while the input is silent
			}
			Ap::SourceSetAudioPath(Ap::PathHandle(source, k), &p, 1.0f);
		}
		const float position[3] = {8.0f, 1.0f, 0.0f};
		Feed(source, position, in.data());
		std::fill(out.begin(), out.end(), 0.0f);
		Render(source, out.data());
		all.insert(all.end(), out.begin(), out.end());
	}
	Ap::SetFastPathsForTests(true, true);
	return all;
}

void TestFastPathsMatch() {
	const auto reference = Scenario(false, false);
	const auto no_skip   = Scenario(true, false);
	const auto fast      = Scenario(true, true);
	float      max_diff = 0.0f, peak = 0.0f;
	for (size_t k = 0; k < reference.size(); k++) {
		max_diff = std::max(max_diff, std::fabs(reference[k] - no_skip[k]));
		peak     = std::max(peak, std::fabs(reference[k]));
	}
	std::printf("simd %s: max difference to the plain loop %.3g (bus peak %.3f)\n", Ap::HasSimdForTests() ? "on" : "not built",
	            max_diff, peak);
	Check(peak > 0.1f, "scenario makes sound");
	Check(max_diff <= 1e-5f * peak, "AVX2 loop matches the plain one");
	Check(std::memcmp(no_skip.data(), fast.data(), fast.size() * sizeof(float)) == 0, "skipping quiet sources changes nothing");
	size_t zero_blocks = 0;
	for (size_t b = 0; b < 80; b++) {
		bool zero = true;
		for (size_t k = 0; k < 4 * kFrames; k++) {
			zero = zero && fast[b * 4 * kFrames + k] == 0.0f;
		}
		zero_blocks += zero ? 1 : 0;
	}
	std::printf("blocks of zero output: %zu of 80\n", zero_blocks);
	Check(zero_blocks >= 10, "the silent stretch reaches the quiet state");
}

} // namespace

// The Home menu's row: untouched it follows the switches; a level holds at once and gives its menu file lines.
void TestMenuRow() {
	Check(Ap::MenuLevel() == 100 && !Ap::MenuSaveLines(), "untouched row follows KYTY_AUDIO_PROPAGATION");
	Ap::SetMenuLevel(0);
	Check(!Ap::Enabled() && Ap::MenuLevel() == 0 && Ap::MenuSaveLines() == std::string(), "row off: off, no line");
	Ap::SetMenuLevel(150);
	Check(Ap::Enabled() && Ap::MenuSaveLines() == std::string("KYTY_AUDIO_PROPAGATION=1\nKYTY_AUDIO_PROPAGATION_GAIN=150\n"),
	      "row 150%: on, two lines");
	Ap::SetMenuLevel(100);
	Check(Ap::MenuSaveLines() == std::string("KYTY_AUDIO_PROPAGATION=1\n"), "row 100%: one line");
	Check(Ap::Used(), "library seen in use");
	Ap::ResetMenuForTests();
	Check(Ap::Enabled() && !Ap::MenuSaveLines(), "row back to untouched");
}

int main() {
	setenv("KYTY_AUDIO_PROPAGATION", "1", 1);
	Check(Ap::Enabled(), "switch on");
	TestEncoder();
	TestOneReflection();
	TestFadeAndAdd();
	TestLeavesOthersAlone();
	TestFastPathsMatch();
	Ap::SetFastPathsForTests(false, false);
	TestOneReflection();
	TestFadeAndAdd();
	Ap::SetFastPathsForTests(true, true);
	TestMenuRow();
	std::printf("AudioPropagationTests: ok\n");
	return 0;
}
