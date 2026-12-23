// MAKO FG's model files, the motion its compositor reads and the history it interpolates (graphics/picture/framegen/mako/model.h, motion.h,
// history.h). The files here are made up in the real ones' format; none of MAKO FG's data is in the tree.
#include "graphics/picture/framegen/mako/history.h"
#include "graphics/picture/framegen/mako/model.h"
#include "graphics/picture/framegen/mako/motion.h"
#include "graphics/picture/framegen/mako/shaders/makoFlow.spv.h"
#include "picture/check.h"
#include "picture/shaderOffsets.h"

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace Picture::FrameGen::Mako;
using Picture::Size;

namespace {

struct Bytes: std::vector<uint8_t> {
	Bytes& U32(uint32_t v) {
		const auto* p = reinterpret_cast<const uint8_t*>(&v);
		insert(end(), p, p + 4);
		return *this;
	}
	Bytes& Text(const char* t) {
		insert(end(), t, t + std::strlen(t));
		return *this;
	}
	Bytes& Tensor(const char* name, uint32_t inputs, uint32_t outputs, float first) {
		U32(static_cast<uint32_t>(std::strlen(name))).Text(name).U32(inputs).U32(outputs).U32(0).U32(0);
		for (uint32_t i = 0; i < inputs * outputs + outputs; i++) {
			const float v = first + static_cast<float>(i);
			const auto* p = reinterpret_cast<const uint8_t*>(&v);
			insert(end(), p, p + 4);
		}
		return *this;
	}
};
Bytes Header(uint32_t tensors) {
	Bytes b;
	b.Text("MFGTVQ").push_back(1);
	b.push_back(0);
	return b.U32(tensors);
}
std::string Refusal(const Bytes& file) {
	std::string why;
	CHECK(!ParseWeights(file, &why));
	return why;
}

} // namespace

PICTURE_TEST(MakoWeights) {
	const Bytes good = Bytes(Header(2)).Tensor("mixture.0", 22, 8, 0).Tensor("mixture.2", 8, 3, 1000);
	std::string why;
	const auto  w = ParseWeights(good, &why);
	CHECK(w && w->size() == 211 && why.empty());
	CHECK((*w)[0] == 0 && (*w)[183] == 183 && (*w)[184] == 1000 && (*w)[210] == 1026); // in the file's order, nothing between the tensors

	CHECK(Refusal({}) == "not a MAKO FG weights file");
	Bytes other = good;
	other[0]    = 'X';
	CHECK(Refusal(other) == "not a MAKO FG weights file");
	CHECK(Refusal(Header(3)) == "unexpected tensor count 3");
	CHECK(Refusal(Bytes(Header(2)).Tensor("mixture.1", 22, 8, 0)) == "expected tensor mixture.0");
	CHECK(Refusal(Bytes(Header(2)).Tensor("mixture.0", 23, 8, 0)) == "unexpected shape of mixture.0");
	CHECK(Refusal(Bytes(Header(2)).Tensor("mixture.0", 22, 9, 0)) == "unexpected shape of mixture.0");
	CHECK(Refusal(Bytes(Header(2)).Tensor("mixture.0", 22, 8, 0)) == "unexpected size"); // ends after the first
	Bytes cut = good;
	cut.pop_back();
	CHECK(Refusal(cut) == "file too short");
	Bytes longer = good;
	longer.push_back(0);
	CHECK(Refusal(longer) == "unexpected size");
	CHECK(Refusal(Bytes(Header(2)).U32(0xffffffffu)) == "expected tensor mixture.0"); // a name longer than the file
}

PICTURE_TEST(MakoStorageFormat) {
	const auto type = [](uint32_t sampled, uint32_t format) { return std::vector<uint32_t> {(9u << 16) | 25u, 1, 2, 1, 0, 0, 0, sampled, format}; };
	const auto code = [](std::initializer_list<std::vector<uint32_t>> parts) {
		std::vector<uint32_t> out {0x07230203u, 0x10500u, 0, 9, 0};
		for (const auto& p: parts) out.insert(out.end(), p.begin(), p.end());
		return out;
	};
	auto one = code({type(1, 4), {(2u << 16) | 59u, 25u}, type(2, 4)}); // sampled, something else, storage
	CHECK(PatchStorageFormat(&one, kSpirvRgb10A2) == 1);
	CHECK(one == code({type(1, 4), {(2u << 16) | 59u, 25u}, type(2, 11)})); // only the storage image, only its format
	auto two = code({type(2, 4), type(2, 4)});
	CHECK(PatchStorageFormat(&two, kSpirvRgb10A2) == 2); // not the shader this runtime knows
	auto none = code({type(2, 11)});
	CHECK(PatchStorageFormat(&none, kSpirvRgb10A2) == 0);
	auto stuck = code({{25u}, type(2, 4)}); // an instruction of length 0 ends it
	CHECK(PatchStorageFormat(&stuck, kSpirvRgb10A2) == 0);
	auto cut = code({type(2, 4)});
	cut.pop_back();
	CHECK(PatchStorageFormat(&cut, kSpirvRgb10A2) == 0);
}

PICTURE_TEST(MakoModelRefused) {
	std::string why;
	CHECK(!LoadModel("", &why) && why.starts_with("KYTY_MAKO_FG_PACKAGE is not set"));
	CHECK(!LoadModel("/nowhere", &why) && why.starts_with("cannot read transport.spv and weights.bin in /nowhere ("));
}

PICTURE_TEST(MakoTitleMotion) {
	const float scale[2] {1.5f, -0.5f};
	const auto  f = TitleMotion({4096, 328}, {8192, 336}, {320, 180}, scale, 1, true);
	CHECK(f.motion_offset == 1024 && f.motion_pitch == 328 && f.depth_offset == 2048 && f.depth_pitch == 336); // bytes to words
	CHECK(f.size[0] == 320 && f.size[1] == 180 && f.t == 0.5f && f.depth_inverted == 1 && f.of_on == 0);
	CHECK(f.motion_scale[0] == 1.5f && f.motion_scale[1] == -0.5f);
	const auto two = TitleMotion({}, {}, {320, 180}, scale, 2, false);
	CHECK(two.motion_scale[0] == 3.0f && two.motion_scale[1] == -1.0f && two.depth_inverted == 0); // over two frames
}

PICTURE_TEST(MakoMeasuredMotion) {
	CHECK((MeasuredSize({3840, 2160}) == Size {1920, 1080}) && (MeasuredSize({1, 1}) == Size {1, 1}));
	CHECK((VectorGrid({1920, 1080}) == Size {240, 135}) && (VectorGrid({1921, 1081}) == Size {241, 136})); // a block that is cut counts
	CHECK(TensorWords({320, 180}) == 320 * 180 * 12);
	CHECK(TensorWords({65535, 65535}) > 0xffffffffull); // (no wrap at 32 bits)
	FlowConstants f = TitleMotion({}, {}, {640, 360}, {1.0f, 1.0f}, 1, false);
	UseMeasuredMotion(&f, {1920, 1080}, {240, 135});
	CHECK(f.of_on == 1 && f.of_size[0] == 240 && f.of_size[1] == 135);
	CHECK(f.of_offset == 640 * 360 * 12);                          // behind the planes
	CHECK(f.of_scale[0] == 0.375f && f.of_scale[1] == 0.375f);     // 240 vectors over 640 pixels
	CHECK(f.of_px[0] > 0.3333f && f.of_px[0] < 0.3334f && f.of_px[1] == f.of_px[0]); // a pixel it was measured at is a third of one here
	CHECK(f.motion_scale[0] == 1.0f && f.size[0] == 640);          // the title's stay
}

PICTURE_TEST(MakoHistoryPairs) {
	History h;
	CHECK(!h.HasFrame());
	h.Add({.motion = true});
	CHECK(!h.Interpolates() && h.HasFrame()); // nothing before the first
	const uint32_t first = h.Newer();
	h.Add({.motion = true});
	CHECK(h.Interpolates() && h.Older() == first && h.Newer() != first);
	h.Add({.motion = false});
	CHECK(!h.Interpolates()); // no guides: no pair now ...
	h.Add({.motion = true});
	CHECK(h.Interpolates()); // ... but the frame itself was kept
	h.Forget();
	h.Add({.motion = true});
	CHECK(!h.Interpolates());
}

PICTURE_TEST(MakoHistoryHeldOut) {
	History h;
	h.Add({.motion = true});
	const uint32_t n = h.Newer();
	h.Add({.motion = true, .sample = true, .held_out = true}); // N+1
	CHECK(!h.Interpolates() && h.Newer() == n);
	h.Add({.motion = true, .sample = true}); // N+2 takes its image: the pair is N, N+2
	CHECK(h.Interpolates() && h.Older() == n);
}

PICTURE_TEST(MakoHistoryHud) {
	const History::Frame with {.motion = true, .without_hud = true, .image2 = true}, late {.motion = true, .image2 = true};
	History              h;
	h.Add(with);
	CHECK(h.PutHudBack() && h.HudlessOf2() == h.Newer() && !h.HudIsStale());
	const uint32_t image = h.Newer();
	h.Add(late); // its picture without HUD did not come: the frame before's HUD, against that frame's own picture
	CHECK(h.PutHudBack() && h.HudIsStale() && h.HudlessOf2() == image && h.Older() == image);
	h.Add(late); // the image is overwritten now: a paste would compare two frames
	CHECK(!h.PutHudBack() && !h.HudIsStale());
	h.Add(with);
	CHECK(h.PutHudBack() && h.HudlessOf2() == h.Newer());
	h.Add({.motion = true, .image2 = true, .sample = true}); // a sample shows no other frame's HUD
	CHECK(!h.PutHudBack());
	h.Add(with);
	h.Restart(); // new images
	h.Add(late);
	CHECK(!h.PutHudBack() && !h.Interpolates());
}

// What is pushed lies where the shader reads it.
PICTURE_TEST(MakoFlowConstantsPlaces) {
	const std::map<std::string, size_t> ours {
	    {"mv_offset", offsetof(FlowConstants, motion_offset)},   {"mv_pitch", offsetof(FlowConstants, motion_pitch)},
	    {"depth_offset", offsetof(FlowConstants, depth_offset)}, {"depth_pitch", offsetof(FlowConstants, depth_pitch)},
	    {"size", offsetof(FlowConstants, size)},                 {"mv_scale", offsetof(FlowConstants, motion_scale)},
	    {"t", offsetof(FlowConstants, t)},                       {"inverted", offsetof(FlowConstants, depth_inverted)},
	    {"pass", offsetof(FlowConstants, pass)},                 {"of_on", offsetof(FlowConstants, of_on)},
	    {"of_size", offsetof(FlowConstants, of_size)},           {"of_scale", offsetof(FlowConstants, of_scale)},
	    {"of_px", offsetof(FlowConstants, of_px)},               {"of_offset", offsetof(FlowConstants, of_offset)}};
	CHECK(ours == PictureTests::ShaderOffsets(kMakoFlowSpv));
}
