#ifndef EMULATOR_SRC_LIBS_HMD2PICTURE_H_
#define EMULATOR_SRC_LIBS_HMD2PICTURE_H_

#include "graphics/host_gpu/renderer/image/imageInfo.h"
#include "graphics/shader/shaderBindings.h"

#include "graphics/presentation/headsetLink.h"
#include "graphics/presentation/vrInput.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

// What a title gives the headset's reprojection to show, read from its structures.
namespace Libs::Hmd2 {

constexpr uint32_t REPROJECTION_LAYER_TYPE_VR3D  = 0x10; // a texture per eye
constexpr uint32_t REPROJECTION_LAYER_TYPE_VR2D  = 0x12; // one flat texture for both eyes
constexpr uint32_t REPROJECTION_MAX_SOURCE_COUNT = 5;

// One layer of a registered SceHmd2ReprojectionBuffer.
struct SceHmd2ReprojectionSource {
	uint32_t    layerType;
	uint32_t    data[73]; // VR3D: srcL texture, srcR texture, ...; VR2D: src texture, ...
	const void* option;
};
static_assert(sizeof(SceHmd2ReprojectionSource) == 304);
static_assert(offsetof(SceHmd2ReprojectionSource, option) == 296);

// The tables of one foveated eye (SceHmd2ReprojectionSettingVr3d says what for).
struct SceHmd2ReprojectionSpread {
	uint32_t textures[2][8]; // columns, rows
	uint32_t reserved[8];
};

// A registered VR3D layer with foveation, as PPSA01556 fills it.
struct SceHmd2ReprojectionSourceVr3d {
	uint32_t                  layerType;
	uint32_t                  textures[2][8]; // left, right
	uint8_t                   foveated;       // 1 with `spread`
	uint8_t                   reserved[3];
	SceHmd2ReprojectionSpread spread[2]; // left, right
};
static_assert(offsetof(SceHmd2ReprojectionSourceVr3d, foveated) == 0x44);
static_assert(offsetof(SceHmd2ReprojectionSourceVr3d, spread) == 0x48);
static_assert(sizeof(SceHmd2ReprojectionSpread) == 0x60);
static_assert(sizeof(SceHmd2ReprojectionSourceVr3d) <= offsetof(SceHmd2ReprojectionSource, option));

// A VR3D layer as sceHmd2ReprojectionSetParam takes it, as PPSA01556 fills it. It has no textures: they are those of the layer `source` of the
// buffer, as registered.
struct SceHmd2ReprojectionParamVr3d {
	uint32_t layerType;
	uint32_t source;
	uint32_t size[2][2]; // of the textures: left, right
	uint32_t sampler[4];
	uint32_t part[2][4]; // width, height, x, y: where in its texture an eye is
	float    fov[2][4];  // as in SceHmd2ReprojectionSettingVr3d
	float    position[3]; // the head it was drawn for, as sceVrTracker2GetResult told it, with the time and the flip argument
	float    orientation[4];
	uint32_t reserved0;
	uint64_t timestamp;
	int64_t  flipArg;
	uint32_t unknown[2];
	uint32_t spreadSize[2][2]; // of the eyes once their foveation is undone; 0 without
	uint32_t reserved1[38];
};
static_assert(sizeof(SceHmd2ReprojectionParamVr3d) == 0x148);
static_assert(offsetof(SceHmd2ReprojectionParamVr3d, fov) == 0x48);
static_assert(offsetof(SceHmd2ReprojectionParamVr3d, position) == 0x68);
static_assert(offsetof(SceHmd2ReprojectionParamVr3d, spreadSize) == 0xa0);

// The start of a layer as sceHmd2ReprojectionSetParamWithBuffer takes it (observed in PPSA01317): the textures lie 4
// bytes further than in a registered one. After them come the sampler, sizes and matrices, not read here.
struct SceHmd2ReprojectionSettingHead {
	uint32_t layerType;
	uint32_t reserved;
	uint32_t textures[2][8]; // VR3D: left, right; VR2D: the first one only
};
static_assert(offsetof(SceHmd2ReprojectionSettingHead, textures) == 8);

// The start of a VR3D layer there (observed in PPSA01317). A foveated eye is drawn with its pixels closer together where
// the title wants detail; `spread` says how to undo that: for each eye two 1D textures of floats, one value a column and
// one a row of the evenly spaced picture, the place in the eye texture it comes from (0 to 1).
struct SceHmd2ReprojectionSettingVr3d {
	SceHmd2ReprojectionSettingHead head;
	uint32_t                       sampler[4];
	SceHmd2ReprojectionSpread      spread[2]; // left, right
	uint32_t reserved1[12];
	float    fov[2][4]; // left eye, right eye: tangents of what was drawn, to the left, right, and (as it seems) up and down
	uint32_t reserved2[14];
	uint32_t foveated; // 1 with `spread`
};
static_assert(offsetof(SceHmd2ReprojectionSettingVr3d, spread) == 0x58);
static_assert(offsetof(SceHmd2ReprojectionSettingVr3d, fov) == 0x148);
static_assert(offsetof(SceHmd2ReprojectionSettingVr3d, foveated) == 0x1a0);

// Where the tables of `spread` lie in the title's memory: for the left and the right eye the columns' and the rows'.
struct SpreadSource {
	std::array<std::array<std::span<const float>, 2>, 2> at;
};

// Their values.
struct SpreadTables {
	std::array<std::vector<float>, 2> columns; // left, right
	std::array<std::vector<float>, 2> rows;
};

// What a flip of the headset port shows. The textures are kept as the title described them: the layer (the eyes can be
// two layers of one array) and the DCC are in the descriptor.
struct ReprojectionPicture {
	std::array<std::array<uint32_t, 8>, 2> textures {};
	uint32_t                               count  = 0;     // textures in use; 0: no picture
	bool                                   stereo = false; // both eyes, from two textures or side by side in one
	uint32_t                               width  = 0;     // of one texture
	uint32_t                               height = 0;
	uint64_t                               pixel_format = 0; // SceVideoOutPixelFormat with the textures' bits
	std::optional<SpreadSource>            spread_from;      // set for foveated eyes
	std::shared_ptr<const SpreadTables>    spread;           // read from it when the picture flips; null: the textures are taken as evenly spaced
	std::optional<Vr::HeadReading>         head;             // what it was drawn for, when the title asked for this flip
	std::optional<Vr::FieldOfView>         drawn;            // and the field of view it was drawn with, when the layer says one
	bool                                   registered = false; // the textures are those of the buffer (sceHmd2ReprojectionSetParam): none here
};

// The field of view a layer says it was drawn for; nothing for one of a flat picture and where it says none that can be. PPSA01317
// reads the headset's field of view once, at its start, and draws for that whatever headset comes later; the eyes' distance it follows.
// `settings` points to the layer, of either kind; `Layer` is the form of a VR3D one.
template <typename Layer = SceHmd2ReprojectionSettingVr3d>
[[nodiscard]] inline std::optional<Vr::FieldOfView> DrawnFieldOfView(const void* settings) {
	uint32_t type = 0;
	std::memcpy(&type, settings, sizeof(type));
	if (type != REPROJECTION_LAYER_TYPE_VR3D) { // (a flat one is shorter)
		return std::nullopt;
	}
	Layer layer {};
	std::memcpy(&layer, settings, sizeof(layer));
	const auto& l = layer.fov[0];
	const auto& r = layer.fov[1];
	const auto  near = [](float a, float b) { return std::abs(a - b) < 0.001f; };
	for (const float v: {l[0], l[1], l[2], l[3]}) {
		if (!(v > 0.2f && v < 4.0f)) {
			return std::nullopt;
		}
	}
	if (near(l[0], r[1]) && near(l[1], r[0]) && near(l[2], r[2]) && near(l[3], r[3])) { // (the eyes mirror each other: VrOptics can say no more)
		return Vr::FieldOfView {l[0], l[1], l[2], l[3]};
	}
	return std::nullopt;
}

// `textures` points to the layer's descriptors. False, with the reason, for what cannot be shown.
[[nodiscard]] inline bool ReadReprojectionPicture(uint32_t layer_type, const void* textures, ReprojectionPicture& out,
                                                  const char** why) {
	out = {};
	if (layer_type != REPROJECTION_LAYER_TYPE_VR3D && layer_type != REPROJECTION_LAYER_TYPE_VR2D) {
		*why = "an unknown layer type";
		return false;
	}
	const bool                                     vr3d = layer_type == REPROJECTION_LAYER_TYPE_VR3D;
	std::array<Graphics::ShaderTextureResource, 2> t {};
	std::memcpy(t.data(), textures, sizeof(t[0]) * (vr3d ? 2 : 1));
	ReprojectionPicture p;
	p.stereo = vr3d;
	// The same texture twice: both eyes side by side in it.
	p.count  = vr3d && std::memcmp(&t[0], &t[1], sizeof(t[0])) != 0 ? 2 : 1;
	p.width  = t[0].Width5() + 1u;
	p.height = t[0].Height5() + 1u;
	for (uint32_t i = 0; i < p.count; i++) {
		if (t[i].IsNull()) {
			*why = "a texture without an address";
			return false;
		}
		if (t[i].Width5() + 1u != p.width || t[i].Height5() + 1u != p.height || t[i].Format() != t[0].Format()) {
			*why = "eye textures of different sizes or formats";
			return false;
		}
		std::memcpy(p.textures[i].data(), t[i].fields, sizeof(t[i].fields));
	}
	// Eye textures are RGBA ordered; they are shown through the matching SDR format.
	for (const auto& policy: Graphics::VIDEO_OUT_FORMAT_POLICIES) {
		if (policy.info.guest_format == t[0].Format() && (policy.pixel_format & 0xff000000u) == 0x22000000u &&
		    !Graphics::IsHdrVideoOutPixelFormat(policy.pixel_format)) {
			p.pixel_format = policy.pixel_format;
			break;
		}
	}
	if (p.pixel_format == 0) {
		*why = "a texture format that is not shown";
		return false;
	}
	out = p;
	return true;
}

// Places in a texture, one for each pixel of an evenly spaced picture: from 0 to 1, never backwards.
[[nodiscard]] inline bool ValidSpreadTable(std::span<const float> table) {
	if (table.size() < 2 || !(table.front() >= 0.0f) || !(table.back() <= 1.0f) || !(table.back() - table.front() > 0.5f)) {
		return false;
	}
	for (size_t i = 1; i < table.size(); i++) {
		if (!(table[i] >= table[i - 1])) {
			return false;
		}
	}
	return true;
}

// A table for a picture of another size: `out.size()` pixels over the same extent.
inline void ResampleSpreadTable(std::span<const float> table, std::span<float> out) {
	const float step = static_cast<float>(table.size()) / static_cast<float>(out.size());
	for (size_t i = 0; i < out.size(); i++) {
		const float at = std::clamp((static_cast<float>(i) + 0.5f) * step - 0.5f, 0.0f, static_cast<float>(table.size() - 1));
		const auto  k  = std::min(static_cast<size_t>(at), table.size() - 2);
		out[i]         = table[k] + (table[k + 1] - table[k]) * (at - static_cast<float>(k));
	}
}

// The tables of a foveated VR3D layer, found but not read: the GPU writes them while it draws the picture. Nothing, with the
// reason, for tables of a form that is not known or that the link cannot carry (the app would hang up).
[[nodiscard]] inline std::optional<SpreadSource> FindSpreadTables(const SceHmd2ReprojectionSpread (&spread)[2], const char** why) {
	SpreadSource source;
	for (size_t eye = 0; eye < 2; eye++) {
		for (size_t way = 0; way < 2; way++) {
			Graphics::ShaderTextureResource t;
			std::memcpy(t.fields, spread[eye].textures[way], sizeof(t.fields));
			if (t.IsNull() || t.Type() != Graphics::Prospero::ImageType::kColor1D || t.TileMode() != Graphics::Prospero::TileMode::kLinear ||
			    t.Format() != Graphics::Prospero::BufferFormat::k32Float) {
				*why = "foveation tables in a form not known: the picture stays as it was drawn";
				return std::nullopt;
			}
			source.at[eye][way] = {reinterpret_cast<const float*>(t.Base40()), t.Width5() + 1u};
			if (source.at[eye][way].size() > Vr::Link::MAX_EYE_SIZE || source.at[eye][way].size() != source.at[0][way].size()) {
				*why = "foveation tables longer than 4096, or of two lengths: the picture stays as it was drawn";
				return std::nullopt;
			}
		}
	}
	return source;
}
// Those of the layer; nothing, and no reason, without foveation.
[[nodiscard]] inline std::optional<SpreadSource> FindSpreadTables(const SceHmd2ReprojectionSettingVr3d& layer, const char** why) {
	return layer.head.layerType == REPROJECTION_LAYER_TYPE_VR3D && layer.foveated == 1 ? FindSpreadTables(layer.spread, why) : std::nullopt;
}
[[nodiscard]] inline std::optional<SpreadSource> FindSpreadTables(const SceHmd2ReprojectionSource& registered, const char** why) {
	SceHmd2ReprojectionSourceVr3d layer {};
	std::memcpy(&layer, &registered, sizeof(layer));
	return layer.layerType == REPROJECTION_LAYER_TYPE_VR3D && layer.foveated == 1 ? FindSpreadTables(layer.spread, why) : std::nullopt;
}

// Their values, once the picture is drawn. A title uses the same tables again some pictures later (PPSA01317: three), so
// they are read when it flips: before, they still hold those of an earlier picture. Null, with the reason, when they are no
// places in a texture. The columns are places in the eye's half where both eyes share a texture (`shared`); whether a title counts them
// so or over the whole texture is not known for PPSA01556, and told by their extent.
[[nodiscard]] inline std::shared_ptr<const SpreadTables> ReadSpreadTables(const SpreadSource& source, const char** why, bool shared = false) {
	auto tables = std::make_shared<SpreadTables>();
	for (size_t eye = 0; eye < 2; eye++) {
		auto& columns = tables->columns[eye];
		columns.assign(source.at[eye][0].begin(), source.at[eye][0].end());
		const float from = 0.5f * static_cast<float>(eye);
		if (shared && !columns.empty() && columns.front() >= from - 0.001f && columns.back() <= from + 0.501f) {
			for (float& at: columns) {
				at = std::clamp((at - from) * 2.0f, 0.0f, 1.0f);
			}
		}
		tables->rows[eye].assign(source.at[eye][1].begin(), source.at[eye][1].end());
		if (!ValidSpreadTable(tables->columns[eye]) || !ValidSpreadTable(tables->rows[eye])) {
			*why = "foveation tables without sense: the picture stays as it was drawn";
			return nullptr;
		}
	}
	return tables;
}

// Foveated eyes that share a texture, for a pass that spreads out one eye of one texture after the other: the texture twice, each eye's
// columns counted over all of it. Every other picture stays as it is.
[[nodiscard]] inline ReprojectionPicture SeparateEyes(ReprojectionPicture picture) {
	if (!picture.stereo || picture.count != 1 || picture.spread == nullptr) {
		return picture;
	}
	auto spread = std::make_shared<SpreadTables>(*picture.spread);
	for (size_t eye = 0; eye < 2; eye++) {
		for (float& at: spread->columns[eye]) {
			at = (at + static_cast<float>(eye)) * 0.5f;
		}
	}
	picture.textures[1] = picture.textures[0];
	picture.count       = 2;
	picture.width /= 2;
	picture.spread = std::move(spread);
	return picture;
}

// The picture a head reading is for. PPSA01317 names none (0) when it asks the tracker: it asks between the
// sceHmd2ReprojectionBeginFrame of a picture and its SetParam, while the picture before is still on its way.
[[nodiscard]] constexpr int64_t PictureOfReading(int64_t named, int64_t open) {
	return named != 0 ? named : open;
}

// The pictures given for flips to come, by buffer index and flip argument. Bounded: the oldest is overwritten. A title
// has at most 16 flips pending.
class FlipPictures {
public:
	void Set(int32_t index, int64_t flip_arg, const ReprojectionPicture& picture) {
		std::scoped_lock lock {m_mutex};
		Entry*           to = nullptr;
		for (auto& e: m_entries) {
			if (e.order != 0 && e.index == index && e.flip_arg == flip_arg) {
				to = &e;
				break;
			}
			if (to == nullptr || e.order < to->order) {
				to = &e;
			}
		}
		*to = {++m_order, index, flip_arg, picture};
	}
	// The picture of this flip, given once: a later flip with the same argument needs its own.
	[[nodiscard]] bool Take(int32_t index, int64_t flip_arg, ReprojectionPicture& out) {
		std::scoped_lock lock {m_mutex};
		for (auto& e: m_entries) {
			if (e.order != 0 && e.index == index && e.flip_arg == flip_arg) {
				out = e.picture;
				e   = {};
				return true;
			}
		}
		return false;
	}
	void Clear() {
		std::scoped_lock lock {m_mutex};
		m_entries = {};
	}

private:
	struct Entry {
		uint64_t            order    = 0; // 0: free
		int32_t             index    = 0;
		int64_t             flip_arg = 0;
		ReprojectionPicture picture;
	};
	std::mutex            m_mutex;
	std::array<Entry, 32> m_entries;
	uint64_t              m_order = 0;
};

} // namespace Libs::Hmd2

#endif // EMULATOR_SRC_LIBS_HMD2PICTURE_H_
