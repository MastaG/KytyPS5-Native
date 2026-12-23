#include "graphics/picture/adapters/taa/numbers.h"

#include <cmath>

#include "graphics/picture/adapters/calibration/constants.h"
#include "graphics/picture/adapters/temporalChecks.h"

namespace Picture::Adapters::Taa {
namespace {
constexpr float kMostScale = 1e6f;

bool ReadPair(const UserData& ud, const Gpu::Path& path, float (&to)[2]) {
	uint64_t at = 0;
	return ud.Find(path, &at) && Gpu::TryRead(at, to, sizeof(to)) == sizeof(to) && std::isfinite(to[0]) && std::isfinite(to[1]);
}
bool IsScale(float v) {
	return std::isfinite(v) && v > 0.0f && v < kMostScale;
}
} // namespace

Size ReadSize(const TaaNumbers& facts, const UserData& ud, const Gpu::Path& path, Size image) {
	constexpr uint32_t kLeast = 64;
	if (facts.whole_sizes) {
		uint64_t at      = 0;
		uint32_t size[2] = {};
		const bool fits  = ud.Find(path, &at) && Gpu::TryRead(at, size, sizeof(size)) == sizeof(size) && size[0] >= kLeast && size[1] >= kLeast &&
		                  size[0] <= image.w && size[1] <= image.h;
		return fits ? Size {size[0], size[1]} : image;
	}
	float      size[2] = {};
	const bool fits    = ReadPair(ud, path, size) && size[0] >= kLeast && size[1] >= kLeast && size[0] <= static_cast<float>(image.w) &&
	                  size[1] <= static_cast<float>(image.h);
	return fits ? Size {static_cast<uint32_t>(size[0] + 0.5f), static_cast<uint32_t>(size[1] + 0.5f)} : image;
}

float ReadOutputScale(const TaaNumbers& facts, const UserData& ud) {
	uint64_t at   = 0;
	uint32_t v[4] = {};
	float    f    = 0;
	if (!ud.Find(facts.output_scale, &at) || Gpu::TryRead(at, v, sizeof(v)) != sizeof(v)) return 1.0f;
	const uint64_t buffer = static_cast<uint64_t>(v[0]) | (static_cast<uint64_t>(v[1] & 0xffffu) << 32u);
	return Gpu::TryRead(buffer + facts.output_scale_at, &f, sizeof(f)) == sizeof(f) && IsScale(f) ? f : 1.0f;
}
float ReadOutputScale(const Calibration::Findings& found, const UserData& ud) {
	float f = 0;
	return found.exposure && Calibration::ReadConstant(ud.registers.data(), ud.have, found.exposure->block, found.exposure->dword, &f) && IsScale(f) ? f : 1.0f;
}

std::optional<Jitter> ReadJitter(const TaaNumbers& facts, const UserData& ud) {
	float v[2] = {};
	if (!facts.jitter.Valid()) return Jitter {};
	return ReadPair(ud, facts.jitter, v) ? std::optional(Jitter {v[0], v[1]}) : std::nullopt;
}
std::optional<Jitter> ReadJitter(const Calibration::Findings& found, const UserData& ud) {
	Jitter     j;
	const auto read = [&](uint32_t dword, float* to) { return Calibration::ReadConstant(ud.registers.data(), ud.have, found.jitter, dword, to); };
	return read(found.jitter_x, &j.x) && read(found.jitter_y, &j.y) ? std::optional(j) : std::nullopt;
}

Jitter InPixels(const TaaNumbers& facts, Jitter j, Size render) {
	return {j.x * (facts.jitter_in_uv ? static_cast<float>(render.w) : 1.0f) * facts.jitter_sign[0],
	        j.y * (facts.jitter_in_uv ? static_cast<float>(render.h) : 1.0f) * facts.jitter_sign[1]};
}
Jitter InPixels(const Calibration::Findings& found, Jitter j, Size render, Size measured_at) {
	using Calibration::Units;
	if (found.jitter_kx != 0 && found.jitter_ky != 0) {
		return {static_cast<float>(j.x * found.jitter_kx * render.w / measured_at.w), static_cast<float>(j.y * found.jitter_ky * render.h / measured_at.h)};
	}
	const float w = static_cast<float>(render.w), h = static_cast<float>(render.h);
	switch (found.jitter_units) {
		case Units::Uv: return {j.x * w, j.y * h};
		case Units::Ndc: return {j.x * (0.5f * w), j.y * (0.5f * h)};
		case Units::Pixels: break;
	}
	return j;
}

bool JitterIsInMatrix(const Calibration::Findings& found) {
	const auto inside = [](uint32_t dword) { return dword >= kMatrixAt && dword < kMatrixAt + 16u; };
	return !found.jitter.buffer && found.jitter.path.offs.size() == 2 && inside(found.jitter_x) && inside(found.jitter_y);
}
std::optional<Upscale::CameraPlanes> ReadCamera(const Calibration::Findings& found, const UserData& ud, Size render) {
	uint64_t              at         = 0;
	float                 matrix[16] = {};
	Upscale::CameraPlanes camera;
	const bool            read = JitterIsInMatrix(found) && ud.Find(found.jitter.path, &at) &&
	                  Gpu::TryRead(at + kMatrixAt * 4u, matrix, sizeof(matrix)) == sizeof(matrix);
	return read && ExtractReversedZCamera(matrix, render.w, render.h, &camera) ? std::optional(camera) : std::nullopt;
}

} // namespace Picture::Adapters::Taa
