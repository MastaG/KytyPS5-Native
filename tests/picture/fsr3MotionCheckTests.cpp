#include "graphics/picture/framegen/fsr3/motionCheckRules.h"
#include "picture/check.h"

#include <cstddef>
#include <iterator>
#include <map>
#include <string>

#include "graphics/picture/framegen/fsr3/fgMvCheck.spv.h"

using namespace Picture::FrameGen::Fsr3;

namespace {
// Where the compiled shader reads each of its push constants: the names and offsets of the struct Pc in its SPIR-V.
std::map<std::string, size_t> ShaderOffsets() {
	constexpr uint32_t kOpName = 5, kOpMemberName = 6, kOpMemberDecorate = 72, kOffset = 35, kHeaderWords = 5;
	const auto text = [](const uint32_t* words) { return std::string(reinterpret_cast<const char*>(words)); };

	uint32_t                        pc = 0; // the struct's id; its name comes before those of its members
	std::map<uint32_t, std::string> names;
	std::map<std::string, size_t>   offsets;
	for (size_t i = kHeaderWords; i < std::size(kFgMvCheckSpv); i += kFgMvCheckSpv[i] >> 16u) {
		const uint32_t* op   = kFgMvCheckSpv + i;
		const uint32_t  code = op[0] & 0xffffu;
		if (code == kOpName && text(op + 2) == "Pc") pc = op[1];
		if (code == kOpMemberName && op[1] == pc) names[op[2]] = text(op + 3);
		if (code == kOpMemberDecorate && op[1] == pc && op[3] == kOffset) offsets[names[op[2]]] = op[4];
	}
	return offsets;
}
} // namespace

PICTURE_TEST(Fsr3CheckNumbersPlaces) {
#define PLACE(FIELD) {#FIELD, offsetof(CheckNumbers, FIELD)}
	const std::map<std::string, size_t> ours {
	    PLACE(mv_scale),     PLACE(size),        PLACE(min_px),       PLACE(ratio),   PLACE(floor_err), PLACE(k_zero),
	    PLACE(frac),         PLACE(depth_tol),   PLACE(prev_valid),   PLACE(pass),    PLACE(refine_floor),
	    PLACE(refine_ratio), PLACE(refine_cost), PLACE(refine_range), PLACE(con_min), PLACE(k_mv),      PLACE(refine_k),
	    PLACE(refine_max)};
#undef PLACE
	CHECK(ours.size() == 18 && ours == ShaderOffsets());
}

PICTURE_TEST(Fsr3CheckNumbersValues) { // as tuned: another value changes the picture, and nothing else would tell
	const CheckNumbers n;
	CHECK(n.min_px == 1.5f && n.ratio == 0.2f && n.floor_err == 0.02f && n.k_zero == 0.3f && n.frac == 0.5f && n.depth_tol == 0.15f);
	CHECK(n.refine_floor == 0.01f && n.refine_ratio == 0.35f && n.refine_cost == 0.001f && n.refine_range == 6);
	CHECK(n.con_min == 0.01f && n.k_mv == 0.8f && n.refine_k == 1.2f && n.refine_max == 24.0f);
}

PICTURE_TEST(Fsr3CheckGroups) {
	CHECK(CheckGroups(1280) == 160 && CheckGroups(1281) == 161 && CheckGroups(1) == 1);
}

PICTURE_TEST(Fsr3FramePair) {
	FramePair p;
	CHECK(p.Current() == 0 && !p.Follows(1)); // frame 1 after nothing: an empty image is not frame 0
	p.Done(1);
	CHECK(p.Current() == 1 && p.Follows(2) && !p.Follows(3) && !p.Follows(1)); // a skipped frame, the same one again
	p.Done(2);
	CHECK(p.Current() == 0 && p.Follows(3) && !p.Follows(2)); // against the newest, not the one before it
	p.Forget();
	CHECK(p.Current() == 0 && !p.Follows(3));
	p.Done(3);
	CHECK(p.Follows(4));
}
