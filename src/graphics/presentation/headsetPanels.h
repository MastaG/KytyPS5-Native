#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETPANELS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETPANELS_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

// Where the pixels of an eye's picture look, and where a flat panel in front of the eyes is hit by that. Pure arithmetic, no graphics types.
// All of it in the head's space: metres from the middle between the eyes, x to the right, y up, -z ahead.
namespace Libs::Vr {

// One column or row of an eye's picture.
struct EyePixel {
	float tangent = 0.0f; // of the direction its middle looks in: to the right for a column, up for a row
	float width   = 0.0f; // and how much of that it covers
	float place   = 0.0f; // its middle in the eye's part of the title's texture, 0 to 1
};

// The columns of an eye's picture (`from` and `to` the tangents at its left and right edge) or its rows (at its upper and lower one). `table`:
// the title's foveation, for each pixel of an evenly spaced picture its place in the drawn one, never backwards; empty without. `squeezed`: the
// picture is as it was drawn; else it is spread out evenly already.
inline void EyePixels(std::span<const float> table, bool squeezed, float from, float to, std::span<EyePixel> out) {
	const auto count = static_cast<double>(out.size());
	const auto n     = static_cast<double>(table.size());
	const auto drawn = [&](double even) { // the table's value between its entries, which stand for the middles of their pixels
		const double at = std::clamp(even * n - 0.5, 0.0, n - 1.0);
		const auto   k  = std::min(static_cast<size_t>(at), table.size() - 2);
		return table[k] + (table[k + 1] - static_cast<double>(table[k])) * (at - static_cast<double>(k));
	};
	size_t     k    = 0; // (what is asked only grows)
	const auto even = [&](double place) { // and the other way
		while (k + 2 < table.size() && table[k + 1] <= place) {
			k++;
		}
		const double step = static_cast<double>(table[k + 1]) - table[k];
		const double part = step > 0.0 ? (place - table[k]) / step : place < table[k] ? 0.0 : 1.0;
		return std::clamp((static_cast<double>(k) + 0.5 + part) / n, 0.0, 1.0);
	};
	const bool   foveated = table.size() >= 2;
	const double all      = static_cast<double>(to) - from;
	const auto   look     = [&](double at) { return foveated && squeezed ? even(at) : at; };
	double       start    = look(0.0);
	for (size_t i = 0; i < out.size(); i++) {
		const double middle = (static_cast<double>(i) + 0.5) / count;
		const double here   = look(middle);
		const double end    = look((static_cast<double>(i) + 1.0) / count);
		out[i].tangent      = static_cast<float>(from + all * here);
		out[i].width        = static_cast<float>(std::abs(all) * (end - start));
		out[i].place        = static_cast<float>(foveated && !squeezed ? drawn(middle) : middle);
		start               = end;
	}
}

// Which part of a texture is meant, 0 to 1 over all of it.
struct TexturePart {
	float x = 0.0f, y = 0.0f, width = 1.0f, height = 1.0f;
};

// A projective map: with t the direction (to the right, up) and m the result, x = (m0 tx + m1 ty + m2) / d, y = (m3 tx + m4 ty + m5) / d and
// d = m6 tx + m7 ty + m8, the place in the texture. d is not positive where the panel is not in front of the eye.
using PanelMap = std::array<float, 9>;

// That of a panel for the eye at (`eye_x`, 0, 0). `size` is its width and height, `position` its middle; unturned it faces the eyes: `orientation`
// (x, y, z, w, of length 1) turns it from there. All zero, which hits nothing, when the eye sees its back.
[[nodiscard]] inline PanelMap MapPanel(const float (&size)[2], const float (&position)[3], const float (&orientation)[4], float eye_x, const TexturePart& part) {
	const double x = orientation[0], y = orientation[1], z = orientation[2], w = orientation[3];
	// The panel's own axes: to its right, up, and out of its face.
	const std::array<double, 3> right {1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y + w * z), 2.0 * (x * z - w * y)};
	const std::array<double, 3> up {2.0 * (x * y - w * z), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z + w * x)};
	const std::array<double, 3> out {2.0 * (x * z + w * y), 2.0 * (y * z - w * x), 1.0 - 2.0 * (x * x + y * y)};
	const std::array<double, 3> from {static_cast<double>(eye_x) - position[0], -static_cast<double>(position[1]), -static_cast<double>(position[2])};
	const auto                  dot  = [](const std::array<double, 3>& a, const std::array<double, 3>& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
	const double                away = dot(from, out);
	if (!(away > 0.0)) {
		return {};
	}
	// The ray from + s d with d = (tx, ty, -1) meets the panel's plane at s = -away / d.out; there it is at from.right + s d.right, so both, times
	// -d.out, are linear in tx and ty.
	const std::array<double, 3> divisor {-out[0], -out[1], out[2]};
	const auto                  line = [&](const std::array<double, 3>& axis, double metres, double start, double extent) {
        const double                off = dot(from, axis);
        const std::array<double, 3> along {axis[0], axis[1], -axis[2]};
        std::array<double, 3>       m {};
        for (size_t i = 0; i < 3; i++) {
            m[i] = (start + 0.5 * std::abs(extent) + off * extent / metres) * divisor[i] + away * along[i] * extent / metres;
        }
        return m;
	};
	const auto u = line(right, size[0], part.x, part.width);
	const auto v = line(up, size[1], part.y, -static_cast<double>(part.height)); // (rows go down)
	PanelMap   map {};
	for (size_t i = 0; i < 3; i++) {
		map[i]     = static_cast<float>(u[i]);
		map[3 + i] = static_cast<float>(v[i]);
		map[6 + i] = static_cast<float>(divisor[i]);
	}
	return map;
}

// The same for a picture that lies in the eye as the title's 3D picture does: its places (EyePixel) come in.
[[nodiscard]] inline PanelMap MapInEye(const TexturePart& part) {
	return {part.width, 0.0f, part.x, 0.0f, part.height, part.y, 0.0f, 0.0f, 1.0f};
}

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETPANELS_H_
