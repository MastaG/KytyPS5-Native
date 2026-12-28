#ifndef EMULATOR_SRC_LIBS_HMD2PICTURE_H_
#define EMULATOR_SRC_LIBS_HMD2PICTURE_H_

#include "graphics/host_gpu/renderer/image/imageInfo.h"
#include "graphics/shader/shaderBindings.h"

#include "graphics/presentation/headsetLink.h"
#include "graphics/presentation/vrInput.h"

#include <algorithm>
#include <array>
#include <cmath>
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
constexpr uint32_t REPROJECTION_LAYER_TYPE_PANEL = 0x11; // a flat texture with a place in front of the eyes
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
	uint32_t blend;            // 100 for the lowest layer, else as a panel's
	uint32_t unknown;          // 1 for a second one, 0 for the first
	uint32_t spreadSize[2][2]; // of the eyes once their foveation is undone; 0 without
	uint32_t reserved1[38];
};
static_assert(sizeof(SceHmd2ReprojectionParamVr3d) == 0x148);
static_assert(offsetof(SceHmd2ReprojectionParamVr3d, fov) == 0x48);
static_assert(offsetof(SceHmd2ReprojectionParamVr3d, position) == 0x68);
static_assert(offsetof(SceHmd2ReprojectionParamVr3d, blend) == 0x98);
static_assert(offsetof(SceHmd2ReprojectionParamVr3d, spreadSize) == 0xa0);

// A panel, as PPSA01556 fills it from an object of its engine whose fields have names: Size, Position, Rotation, BlendType. It says nothing of the
// space the place is in, nor of a head: see ReprojectionLayer.
struct SceHmd2ReprojectionParamPanel {
	uint32_t layerType;
	uint32_t source;
	uint32_t size[2]; // of the texture
	uint32_t sampler[4];
	uint32_t part[4]; // width, height, x, y
	uint32_t blend;   // BlendType: 0 InterpolatedAlpha, 1 PremultipliedAlpha, 2 SimpleAdd
	float    metres[2];
	float    position[3];
	float    orientation[4]; // x, y, z, w
	uint32_t reserved[60];
};
static_assert(sizeof(SceHmd2ReprojectionParamPanel) == sizeof(SceHmd2ReprojectionParamVr3d)); // (they lie in one array)
static_assert(offsetof(SceHmd2ReprojectionParamPanel, blend) == 0x30);
static_assert(offsetof(SceHmd2ReprojectionParamPanel, position) == 0x3c);
static_assert(offsetof(SceHmd2ReprojectionParamPanel, orientation) == 0x48);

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

// A layer over the first one. What it shows is registered with the buffer, how it is shown is said for each flip; a layer that is not named for a
// flip is not shown (PPSA01556 leaves out what it has switched off, and names panels with nothing on them).
struct ReprojectionLayer {
	uint32_t                               type   = 0; // VR3D or PANEL; 0: none that can be shown
	uint32_t                               source = 0; // which of the buffer's layers
	std::array<std::array<uint32_t, 8>, 2> textures {}; // for the left and the right eye
	uint32_t                               width  = 0;  // of one texture
	uint32_t                               height = 0;
	uint64_t                               bytes  = 0; // of its pixels, from its address on
	std::optional<SpreadSource>            spread_from; // of a foveated VR3D one

	std::array<std::array<uint32_t, 4>, 2> part {};   // x, y, width and height in the texture, for each eye
	uint32_t                               blend = 0; // as SceHmd2ReprojectionParamPanel has it
	// A panel: metres. It is taken to be fixed to the head, from the middle between the eyes. That is not said anywhere; but PPSA01556 never moves its
	// panels, and the one it has for the player's wounds is 6.4 m wide 1 m ahead: all that a head can see, wherever it looks.
	float      metres[2] = {0.0f, 0.0f};
	Vr::VrPose pose;
};
constexpr uint32_t REPROJECTION_MAX_LAYERS_OVER = REPROJECTION_MAX_SOURCE_COUNT - 1;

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
	// What lies over it, the lowest first. Of a registered buffer: all of its other layers, in its order.
	std::array<ReprojectionLayer, REPROJECTION_MAX_LAYERS_OVER> layers;
	uint32_t                                                    layer_count = 0;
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
// places in a texture. Where both eyes share a texture the columns are places in the eye's half, 0 to 1 over it: the shader PPSA01556 makes
// them with divides by the width of the eye's own viewport.
[[nodiscard]] inline std::shared_ptr<const SpreadTables> ReadSpreadTables(const SpreadSource& source, const char** why) {
	auto tables = std::make_shared<SpreadTables>();
	for (size_t eye = 0; eye < 2; eye++) {
		tables->columns[eye].assign(source.at[eye][0].begin(), source.at[eye][0].end());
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

// One of a registered buffer's layers over the first. False, with the reason, for what cannot be shown.
[[nodiscard]] inline bool ReadRegisteredLayer(const SceHmd2ReprojectionSource& registered, uint32_t source, ReprojectionLayer& out, const char** why) {
	out = {};
	const bool vr3d = registered.layerType == REPROJECTION_LAYER_TYPE_VR3D;
	if (!vr3d && registered.layerType != REPROJECTION_LAYER_TYPE_PANEL) {
		*why = "a layer over the picture of an unknown type";
		return false;
	}
	std::array<Graphics::ShaderTextureResource, 2> t {};
	std::memcpy(&t[0], &registered.data[0], sizeof(t[0]));
	std::memcpy(&t[1], &registered.data[vr3d ? 8 : 0], sizeof(t[0]));
	ReprojectionLayer layer;
	for (size_t eye = 0; eye < 2; eye++) {
		using Graphics::Prospero::BufferFormat;
		const auto format = t[eye].Format();
		const auto type   = t[eye].Type();
		if (t[eye].IsNull()) {
			*why = "a layer over the picture without a texture";
			return false;
		}
		if ((format != BufferFormat::k8_8_8_8UNorm && format != BufferFormat::k8_8_8_8Srgb && format != BufferFormat::k10_10_10_2UNorm) ||
		    (type != Graphics::Prospero::ImageType::kColor2D && type != Graphics::Prospero::ImageType::kColor2DArray) ||
		    t[eye].TileMode() != Graphics::Prospero::TileMode::kRenderTarget || t[eye].BaseLevel() != 0) {
			*why = "a layer over the picture with a texture of a form not known";
			return false;
		}
		if (t[eye].Width5() != t[0].Width5() || t[eye].Height5() != t[0].Height5() || t[eye].Width5() >= 8192 || t[eye].Height5() >= 8192) {
			*why = "a layer over the picture whose textures are too large, or of two sizes";
			return false;
		}
		std::memcpy(layer.textures[eye].data(), t[eye].fields, sizeof(t[eye].fields));
	}
	layer.type   = registered.layerType;
	layer.source = source;
	layer.width  = t[0].Width5() + 1u;
	layer.height = t[0].Height5() + 1u;
	if (vr3d) {
		const char* problem = nullptr;
		layer.spread_from   = FindSpreadTables(registered, &problem);
		if (problem != nullptr) {
			*why = problem;
			return false;
		}
	}
	out = layer;
	return true;
}

// How a layer over the first one is shown, from what sceHmd2ReprojectionSetParam gets: `settings` points to it, `first` to the first one. False, with the
// reason, for what is not known and for what cannot be.
[[nodiscard]] inline bool ReadLayerParam(const void* settings, const SceHmd2ReprojectionParamVr3d& first, ReprojectionLayer& out, const char** why) {
	out = {};
	SceHmd2ReprojectionParamVr3d  eyes {};
	SceHmd2ReprojectionParamPanel panel {};
	std::memcpy(&eyes, settings, sizeof(eyes));
	std::memcpy(&panel, settings, sizeof(panel));
	const bool vr3d = eyes.layerType == REPROJECTION_LAYER_TYPE_VR3D;
	if (first.layerType != REPROJECTION_LAYER_TYPE_VR3D) {
		*why = "layers over one that is not 3D";
		return false;
	}
	if (!vr3d && eyes.layerType != REPROJECTION_LAYER_TYPE_PANEL) {
		*why = "a layer over the picture of an unknown type";
		return false;
	}
	ReprojectionLayer layer;
	layer.type   = eyes.layerType;
	layer.source = eyes.source;
	layer.blend  = vr3d ? eyes.blend : panel.blend;
	if (layer.blend > 2) {
		*why = "a layer over the picture that blends in a way not known";
		return false;
	}
	for (size_t eye = 0; eye < 2; eye++) {
		const auto& p   = vr3d ? eyes.part[eye] : panel.part;
		layer.part[eye] = {p[2], p[3], p[0], p[1]};
	}
	if (vr3d) {
		// It lies in the eyes as the first one: nothing has to be found out about it as long as it was drawn for the same head and lenses.
		if (std::memcmp(eyes.fov, first.fov, sizeof(eyes.fov)) != 0 || std::memcmp(eyes.position, first.position, sizeof(eyes.position)) != 0 ||
		    std::memcmp(eyes.orientation, first.orientation, sizeof(eyes.orientation)) != 0) {
			*why = "a second 3D layer for another head or another field of view than the first";
			return false;
		}
	} else {
		const auto within = [](float v, float most) { return v >= -most && v <= most; }; // (nor is it no number)
		const auto& q     = panel.orientation;
		const float length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
		if (!(within(panel.metres[0], 1000.0f) && within(panel.metres[1], 1000.0f) && panel.metres[0] >= 0.001f && panel.metres[1] >= 0.001f) ||
		    !(within(panel.position[0], 1000.0f) && within(panel.position[1], 1000.0f) && within(panel.position[2], 1000.0f)) || !(length > 0.9f && length < 1.1f)) {
			*why = "a panel with a size, a place or a rotation without sense";
			return false;
		}
		std::copy_n(panel.metres, 2, layer.metres);
		layer.pose.valid = true;
		std::copy_n(panel.position, 3, layer.pose.position);
		for (size_t i = 0; i < 4; i++) {
			layer.pose.orientation[i] = q[i] / length;
		}
	}
	out = layer;
	return true;
}

// The layers over a flip's picture: those `given` for it, with what the buffer was `registered` with for them. Those that do not go together are
// left out, with the last one's reason in `why`.
inline void JoinLayers(const ReprojectionPicture& given, const ReprojectionPicture& registered, ReprojectionPicture& out, const char** why) {
	const auto same = [](const std::optional<SpreadSource>& a, const std::optional<SpreadSource>& b) {
		if (a.has_value() != b.has_value()) {
			return false;
		}
		for (size_t i = 0; a && i < 4; i++) {
			const auto &x = a->at[i / 2][i % 2], &y = b->at[i / 2][i % 2];
			if (x.data() != y.data() || x.size() != y.size()) {
				return false;
			}
		}
		return true;
	};
	std::array<ReprojectionLayer, REPROJECTION_MAX_LAYERS_OVER> layers;
	uint32_t                                                    count = 0;
	for (uint32_t i = 0; i < std::min(given.layer_count, REPROJECTION_MAX_LAYERS_OVER); i++) {
		const auto& said = given.layers[i];
		const auto  end  = registered.layers.begin() + std::min(registered.layer_count, REPROJECTION_MAX_LAYERS_OVER);
		const auto  what = std::find_if(registered.layers.begin(), end, [&](const auto& l) { return l.source == said.source; });
		if (what == end || what->type != said.type) {
			*why = "a layer over the picture that the buffer was not registered with, or cannot be shown";
			continue;
		}
		const auto fits = [&](const std::array<uint32_t, 4>& p) {
			return p[2] != 0 && p[3] != 0 && p[0] < what->width && p[1] < what->height && p[2] <= what->width - p[0] && p[3] <= what->height - p[1];
		};
		if (!fits(said.part[0]) || !fits(said.part[1])) {
			*why = "a layer over the picture that reaches beyond its texture";
			continue;
		}
		if (said.type == REPROJECTION_LAYER_TYPE_VR3D && !same(what->spread_from, registered.spread_from)) {
			*why = "a second 3D layer with a foveation of its own";
			continue;
		}
		auto& to = layers[count++];
		to       = *what;
		to.part  = said.part;
		to.blend = said.blend;
		to.pose  = said.pose;
		std::copy_n(said.metres, 2, to.metres);
	}
	out.layers      = std::move(layers);
	out.layer_count = count;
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
