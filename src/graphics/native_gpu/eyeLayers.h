#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_EYELAYERS_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_EYELAYERS_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// The layers over a headset's 3D picture as its two passes read them (eyeLayersSeen.s, eyeLayers.s), in memory of the title's address space. No
// GPU calls: tests/EyeLayersTests.cpp runs the shaders' code on it.
namespace Libs::Graphics::NativeGpu {

inline constexpr size_t   kEyeLayersMax     = 4;
inline constexpr uint32_t kEyeLayerMaxSize  = 8192; // of a texture

enum class EyeLayerBlend : uint32_t {
	Alpha         = 0, // colour x alpha over what is there
	Premultiplied = 1, // the colour is multiplied already
	Add           = 2, // added; the alpha says nothing
};

// A column or row of an eye's picture (Vr::EyePixel).
struct EyePixelPlace {
	float tangent = 0.0f, width = 0.0f, place = 0.0f, reserved = 0.0f;
};

struct NativeEyeLayer {
	struct Eye {
		std::array<uint32_t, 8> texture {}; // the title's descriptor
		std::array<uint32_t, 4> part {};    // x, y, width, height in it, in texels
		std::array<float, 9>    map {};     // from the pixel to the place in the texture (Vr::PanelMap)
	};
	std::array<Eye, 2> eyes;
	uint32_t           width  = 0; // of a texture
	uint32_t           height = 0;
	uint64_t           bytes  = 0; // and what its pixels take
	EyeLayerBlend      blend  = EyeLayerBlend::Premultiplied;
	bool               in_eye = false; // the map takes the pixel's places, not its tangents
};

struct EyeLayersMemory {
	// The texels of a layer that show anything, whole blocks of 16 x 16. Written by the first pass; before it nothing is in there.
	struct Seen {
		uint32_t x0 = 0xffffffffu, y0 = 0xffffffffu, x1 = 0, y1 = 0;
	};
	struct Scan {
		uint32_t texture[8] {};
		uint32_t sampler[4] {};
		uint32_t part[4] {}; // x, y, width, height
		float    texel[2] {};
		uint64_t seen        = 0; // the address of its Seen
		uint32_t colour_mask = 0;
		uint32_t alpha_mask  = 0;
		uint32_t reserved[10] {};
	};
	struct Layer {
		uint32_t texture[8] {};
		float    map[9] {};
		uint32_t flags = 0; // [1:0] EyeLayerBlend, [8] in_eye
		float    size[2] {};
		float    begin[2] {}; // the part, 0 to 1 over the texture
		float    end[2] {};
		uint64_t seen = 0;
		uint32_t reserved[6] {};
	};
	struct Eye {
		uint32_t picture[8] {};
		uint32_t sampler[4] {};
		uint64_t places = 0; // the address of its EyePixelPlace, the columns, then the rows
		uint32_t reserved0[2] {};
		uint32_t layers = 0;
		uint32_t height = 0; // of the picture
		uint32_t reserved1[14] {};
		Layer    layer[kEyeLayersMax];
	};

	std::array<Seen, 2 * kEyeLayersMax> seen;
	uint32_t                            reserved[32] {}; // (not in a cache line with what the CPU wrote)
	std::array<Scan, 2 * kEyeLayersMax> scans;
	std::array<Eye, 2>                  eyes;
	// The pixels' places follow.
};
static_assert(sizeof(EyeLayersMemory::Scan) == 128 && offsetof(EyeLayersMemory::Scan, texel) == 64 && offsetof(EyeLayersMemory::Scan, seen) == 72 &&
              offsetof(EyeLayersMemory::Scan, colour_mask) == 80);
static_assert(sizeof(EyeLayersMemory::Layer) == 128 && offsetof(EyeLayersMemory::Layer, flags) == 68 && offsetof(EyeLayersMemory::Layer, begin) == 80 &&
              offsetof(EyeLayersMemory::Layer, seen) == 96);
static_assert(offsetof(EyeLayersMemory::Eye, places) == 48 && offsetof(EyeLayersMemory::Eye, layers) == 64 && offsetof(EyeLayersMemory::Eye, height) == 68 && offsetof(EyeLayersMemory::Eye, layer) == 128);
static_assert(offsetof(EyeLayersMemory, scans) == 256 && sizeof(EyeLayersMemory) == 2560);

// The memory for eyes of this size; it starts at a multiple of 256.
[[nodiscard]] constexpr uint64_t EyeLayersRoom(uint32_t eye_width, uint32_t eye_height) {
	return sizeof(EyeLayersMemory) + 2ull * sizeof(EyePixelPlace) * (uint64_t {eye_width} + eye_height);
}

// What the first pass has to be started for: one Scan each, so many groups.
struct EyeLayerScans {
	uint32_t                                                  count = 0;
	std::array<std::array<uint32_t, 2>, 2 * kEyeLayersMax> groups {};
};

// False for layers that do not fit their textures: nothing may be started then.
[[nodiscard]] inline bool ValidEyeLayers(std::span<const NativeEyeLayer> layers) {
	return layers.size() <= kEyeLayersMax && std::all_of(layers.begin(), layers.end(), [](const NativeEyeLayer& l) {
		       const auto within = [](uint32_t at, uint32_t extent, uint32_t all) { return extent != 0 && at < all && extent <= all - at; };
		       return l.width <= kEyeLayerMaxSize && l.height <= kEyeLayerMaxSize && static_cast<uint32_t>(l.blend) <= 2 &&
		              std::all_of(l.eyes.begin(), l.eyes.end(), [&](const auto& e) { return within(e.part[0], e.part[2], l.width) && within(e.part[1], e.part[3], l.height); });
	       });
}

// Everything but the places, for memory at `at`. `picture`: the descriptor of the picture they go over; `layers` are valid.
inline EyeLayerScans FillEyeLayers(std::span<const NativeEyeLayer> layers, const uint32_t (&picture)[8], const uint32_t (&sampler)[4], uint32_t eye_width, uint32_t eye_height,
                                   uint64_t at, EyeLayersMemory& out) {
	out = {};
	EyeLayerScans scans;
	for (size_t eye = 0; eye < 2; eye++) {
		auto& e = out.eyes[eye];
		std::copy_n(picture, 8, e.picture);
		std::copy_n(sampler, 4, e.sampler);
		e.places = at + sizeof(EyeLayersMemory) + sizeof(EyePixelPlace) * (uint64_t {eye_width} + eye_height) * eye;
		e.layers = static_cast<uint32_t>(layers.size());
		e.height = eye_height;
	}
	for (size_t i = 0; i < layers.size(); i++) {
		const auto& from = layers[i];
		uint32_t    scan = 0;
		for (size_t eye = 0; eye < 2; eye++) {
			const auto& in = from.eyes[eye];
			if (eye == 0 || in.texture != from.eyes[0].texture || in.part != from.eyes[0].part) { // (a panel is the same for both)
				scan    = scans.count++;
				auto& s = out.scans[scan];
				std::copy(in.texture.begin(), in.texture.end(), s.texture);
				std::copy_n(sampler, 4, s.sampler);
				std::copy(in.part.begin(), in.part.end(), s.part);
				s.texel[0]         = 1.0f / static_cast<float>(from.width);
				s.texel[1]         = 1.0f / static_cast<float>(from.height);
				s.seen             = at + offsetof(EyeLayersMemory, seen) + sizeof(EyeLayersMemory::Seen) * scan;
				s.colour_mask      = from.blend == EyeLayerBlend::Alpha ? 0u : ~0u;
				s.alpha_mask       = from.blend == EyeLayerBlend::Add ? 0u : ~0u;
				scans.groups[scan] = {(in.part[2] + 15u) / 16u, (in.part[3] + 15u) / 16u};
			}
			auto& l = out.eyes[eye].layer[i];
			std::copy(in.texture.begin(), in.texture.end(), l.texture);
			std::copy(in.map.begin(), in.map.end(), l.map);
			l.flags = static_cast<uint32_t>(from.blend) | (from.in_eye ? 0x100u : 0u);
			l.seen  = out.scans[scan].seen;
			for (size_t way = 0; way < 2; way++) {
				const auto all = static_cast<float>(way == 0 ? from.width : from.height);
				l.size[way]    = all;
				l.begin[way]   = static_cast<float>(in.part[way]) / all;
				l.end[way]     = static_cast<float>(in.part[way] + in.part[2 + way]) / all;
			}
		}
	}
	return scans;
}

} // namespace Libs::Graphics::NativeGpu

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_EYELAYERS_H_
