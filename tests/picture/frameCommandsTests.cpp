#include "graphics/picture/adapters/frameCommands.h"

#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/adapters/testCopies.h"
#include "picture/check.h"
#include "picture/frames.h"

#include <algorithm>
#include <cmath>
#include <utility>

using namespace Picture;
using namespace Picture::Adapters;
using namespace PictureTests;
using Gpu::ProgramId;
using Gpu::SetId;

namespace {
constexpr uint32_t kSlot = 5;
uint64_t           SlotTable(unsigned n) { return Page::At({SetId::Slot, kSlot * Gpu::kTablesPerSlot + n}); }

using Shift = std::pair<float, float>;
Shift Moved(const Page& p, const Did& scale) { return {p.Float(scale.table + 112), p.Float(scale.table + 116)}; } // how far the program takes the picture to be moved

struct Inputs {
	Page             p;
	Upscaler         to {{3840, 2160}, {3840, 2160}};
	FrameTables      at {p.page, kSlot, false};
	std::vector<Did> Emit(const CapturedFrame& s, const InputPlan& plan = {}) {
		Gpu::Words out;
		EmitInputs(out, at, s, to, plan);
		return Read(out);
	}
};
} // namespace

PICTURE_TEST(InputsCopied) {
	Inputs     x;
	const auto s   = Frame();
	const auto did = x.Emit(s);
	CHECK(did.size() == 5 && x.at.used == 5);
	const ProgramId programs[] = {ProgramId::Copy4, ProgramId::Copy1, ProgramId::Copy2, ProgramId::Copy1, ProgramId::Copy1};
	const unsigned  roles[]    = {kColor, kDepth, kMotion, kReactive, kComposition};
	for (unsigned i = 0; i < 5; i++) {
		CHECK(did[i].program == programs[i] && did[i].table == SlotTable(i) && did[i].size == (Size {2560, 1440}) && did[i].only_if == 0);
		CHECK(x.p.Address(did[i].table) == s.res[roles[i]].t.Base40() && x.p.Address(did[i].table + 32) == x.to.image[roles[i]].Base40());
		CHECK(did[i].s4 == x.to.plane[roles[i]].pitch);
	}
}

PICTURE_TEST(InputsClearedAndLeftAlone) {
	Inputs x;
	auto   s                 = Frame();
	s.res[kReactive].present = false;
	s.res[kDepth].t          = x.to.image[kDepth]; // copied earlier in the frame
	s.res[kMotion].t         = x.to.image[kMotion];
	const auto did           = x.Emit(s);
	CHECK(did.size() == 3 && did[1].program == ProgramId::Clear1 && did[2].program == ProgramId::Copy1);
	CHECK(did[1].table == SlotTable(3) && x.p.Address(did[1].table + 32) == x.to.image[kReactive].Base40());
	CHECK(x.at.used == 5); // (an image that is left alone has its table all the same)
}

PICTURE_TEST(InputsPlans) {
	Inputs     x;
	const auto program = [&x](const InputPlan& plan, unsigned which) { return x.Emit(Frame(), plan)[which].program; };
	CHECK(program({.view_depth = true}, 1) == ProgramId::Copy1Rz);
	CHECK(program({.filter = SceneFilter::Specks}, 0) == ProgramId::Despeckle4 && program({.filter = SceneFilter::Glints}, 0) == ProgramId::Despeckle4g);
	x.to.Set(kColor, {3840, 2160}, 50); // a colour that is not copied as four channels
	CHECK(program({.filter = SceneFilter::Specks}, 0) == Gpu::CopyFor(50));
	const Gpu::MotionReconstruct::Params params {.matrix_off = 16, .velocity_scale = 4, .velocity_bias = -2};
	const auto                           rebuilt = x.Emit(Frame(), {.rebuilt = &params})[2];
	CHECK(rebuilt.program == ProgramId::MvUe4 && rebuilt.table == Page::At({SetId::Mv, kSlot}));
}

PICTURE_TEST(InputsPackedColour) {
	Inputs x;
	auto   s        = Frame(kPssrStage);
	s.pssr_exposure = Image(1, 1, 77, 0x9000000);
	s.pssr_pack     = Pssr::kPackCbSil;
	auto did        = x.Emit(s);
	CHECK(did.size() == 5 && did[0].program == ProgramId::PssrPack && did[0].s4 == Pssr::kPackCbSil && did[0].table == Page::At({SetId::PssrPack, kSlot}));
	CHECK(x.p.Address(did[0].table + 64) == s.res[kDepth].t.Base40() && x.p.Address(did[0].table + 96) == 0x9000000);
	// With compression the exposure is kept for the CPU: one pixel, and none before the GPU has written it.
	*x.p.page.Table(SetId::PssrExposure, kSlot) = 0x3f800000;
	s.pssr_pack                                 = Pssr::kPackTonemap;
	x.at.used                                   = 0;
	did                                         = x.Emit(s);
	CHECK(did.size() == 6 && did[1].program == ProgramId::Pack && did[1].size == (Size {1, 1}) && did[1].table == Page::At({SetId::PssrTm, kSlot, 128}));
	CHECK(x.p.Word(Page::At({SetId::PssrExposure, kSlot})) == 0);
}

PICTURE_TEST(EarlyCopies) {
	Page           p;
	const Upscaler to({1920, 1080}, {3840, 2160});
	Gpu::Words     out;
	const auto     s = Frame();
	EmitEarlyGuides(out, {p.page, kSlot, true}, s, to, {});
	EmitEarlyMask(out, {p.page, kSlot, true}, s, to);
	const auto did = Read(out);
	CHECK(did.size() == 3);
	CHECK(did[0].table == Page::At({SetId::Early, kSlot}) && did[1].table == did[0].table + 64 && did[2].table == Page::At({SetId::EarlyMask, kSlot}));
	CHECK(did[0].size == (Size {1920, 1080}) && did[1].size == did[0].size); // (never past the upscaler's images)
	CHECK(did[2].size == (Size {2560, 1440}));                               // (the caller has looked)
	// A rebuilt motion has a table that the last pass of another frame does not use: the TAA's frames are counted apart, so both can have this slot.
	const Gpu::MotionReconstruct::Params params {.matrix_off = 16, .velocity_scale = 4, .velocity_bias = -2};
	Gpu::Words                           more;
	EmitEarlyGuides(more, {p.page, kSlot, false}, s, to, {.rebuilt = &params});
	const auto rebuilt = Read(more);
	CHECK(rebuilt.size() == 2 && rebuilt[1].program == ProgramId::MvUe4 && rebuilt[1].table == Page::At({SetId::EarlyMv, kSlot}));
}

PICTURE_TEST(SceneCopyExposedAndFiltered) {
	Page       p;
	Gpu::Words out;
	const auto table = Page::At({SetId::Passthrough, kSlot});
	EmitSceneCopy(out, {p.page, kSlot, false}, Frame(), 0);
	EmitSceneCopy(out, {p.page, kSlot, false}, Frame(), 3);
	const auto did = Read(out);
	CHECK(did.size() == 2 && did[0].program == ProgramId::Copy4Scale && did[1].program == ProgramId::Despeckle4gs && did[0].table == table);
	CHECK(did[0].size == (Size {2560, 1440}) && p.Float(table + 64) == 2.0f && p.Word(table + 68) == 3);
}

PICTURE_TEST(OutputWays) {
	Page       p;
	auto       s    = Frame();
	s.n.jitter[0] = 0.25f, s.n.jitter[1] = -0.375f;
	const auto emit = [&](OutputWay way, bool plain, const CapturedFrame& frame, unsigned* used = nullptr) {
		const Upscaler from({3840, 2160}, way == OutputWay::Stretch || way == OutputWay::StretchTimesExposure ? Size {2560, 1440} : Size {3840, 2160});
		FrameTables    at {p.page, kSlot, false, 7}; // (after the guides and the inputs)
		Gpu::Words     out;
		*p.page.Table(SetId::Flags, kSlot) = 9;
		EmitOutput(out, at, frame, from, way, plain);
		if (used != nullptr) *used = at.used;
		return Read(out);
	};
	const uint64_t done = Page::At({SetId::Flags, kSlot}), failed = Page::At({SetId::FailFlags, kSlot});
	auto           did = emit(OutputWay::Copy, false, s);
	CHECK(did.size() == 1 && did[0].program == ProgramId::Copy4A0 && did[0].only_if == done && did[0].size == (Size {3840, 2160}));
	CHECK(p.Word(done) == 0 && p.Word(failed) == 0);
	did = emit(OutputWay::Stretch, false, s);
	CHECK(did.size() == 1 && did[0].program == ProgramId::Scale4A0 && did[0].table == SlotTable(7) && p.Float(did[0].table + 80) == 2560.0f / 3840.0f);
	CHECK(Moved(p, did[0]) == Shift(0, 0)); // (the upscaler's picture: its jitter is out)
	did = emit(OutputWay::TimesExposure, false, s);
	CHECK(did.size() == 1 && did[0].program == ProgramId::Copy4Scale && p.Float(did[0].table + 64) == 2.0f);
	did = emit(OutputWay::StretchTimesExposure, false, s); // nothing of either is lost
	CHECK(did.size() == 1 && did[0].program == ProgramId::Scale4ExposedA1 && did[0].table == SlotTable(7));
	CHECK(p.Float(did[0].table + 80) == 2560.0f / 3840.0f && p.Float(did[0].table + 104) == 2.0f && Moved(p, did[0]) == Shift(0, 0));
	did = emit(OutputWay::Expand, true, s);
	CHECK(did.size() == 2 && did[1].program == ProgramId::PssrTmUnpackA0 && did[1].table == Page::At({SetId::PssrTm, kSlot}));
	// The scene scaled when the upscaler has failed, before its picture when it has not: one of the two flags is set.
	CHECK(did[0].program == ProgramId::Scale4A0 && did[0].only_if == failed && did[1].only_if == done && p.Word(failed) == 1);
	CHECK(did[0].table == Page::At({SetId::Passthrough, kSlot}) && p.Address(did[0].table) == s.res[kColor].t.Base40() && Moved(p, did[0]) == Shift(0.25f, -0.375f));
	// The history of the game's TAA, under the same condition, and never more tables than a frame has.
	auto raster           = s;
	raster.raster_history = {0, Image(3840, 2160, kRgba16f, 0x7000000), true};
	unsigned used         = 0;
	did                   = emit(OutputWay::TimesExposure, true, raster, &used);
	CHECK(did.size() == 4 && did[3].program == ProgramId::Copy4A1 && did[3].only_if == done && p.Address(did[3].table + 32) == 0x7000000);
	CHECK(did[3].table == SlotTable(9) && used == Gpu::kTablesPerSlot);
	did = emit(OutputWay::StretchTimesExposure, true, raster, &used); // the whole of it, not the picture in a corner; without the exposure
	CHECK(did.size() == 4 && did[3].program == ProgramId::Scale4ExposedA1 && did[3].only_if == done && did[3].size == (Size {3840, 2160}));
	CHECK(did[3].table == Page::At({SetId::HistoryScale, kSlot}) && p.Address(did[3].table + 32) == 0x7000000);
	CHECK(p.Float(did[3].table + 80) == 2560.0f / 3840.0f && p.Float(did[3].table + 104) == 1.0f && used == 9 && Moved(p, did[3]) == Shift(0, 0));
	// Without a picture the history gets this frame's scene, not exposed either: the game's TAA takes over with the next frame.
	CHECK(did[1].program == ProgramId::Scale4ExposedA1 && did[1].only_if == failed && did[1].size == (Size {3840, 2160}) && p.Float(did[1].table + 104) == 1.0f);
	CHECK(did[1].table == Page::At({SetId::HistoryPlain, kSlot}) && p.Address(did[1].table) == s.res[kColor].t.Base40() && p.Address(did[1].table + 32) == 0x7000000);
	CHECK(Moved(p, did[1]) == Shift(0.25f, -0.375f));
	// The scene that stands in gets the exposure too, or the picture would change its brightness for that frame.
	CHECK(did[0].program == ProgramId::Scale4ExposedA1 && did[0].only_if == failed && p.Float(did[0].table + 104) == 2.0f && Moved(p, did[0]) == Shift(0.25f, -0.375f));
}

// The output in place, after the writes before it, with the table that the expansion of the same frame has.
PICTURE_TEST(OutputTimesAnExposureImage) {
	Page       p;
	Gpu::Words out, wait;
	const auto s = Frame(kPssrStage);
	const auto exposure = Image(1, 1, 22, 0x9000000);
	EmitTimesExposure(out, {p.page, kSlot, false}, s.res[kOutput].t, exposure, {3840, 2160});
	Gpu::WaitForWrites(wait, false);
	CHECK(out.size() > wait.size() && std::equal(wait.begin(), wait.end(), out.begin()));
	const auto did = Read(out);
	CHECK(did.size() == 1 && did[0].program == ProgramId::TimesExposure && did[0].table == Page::At({SetId::PssrTm, kSlot}) && did[0].size == (Size {3840, 2160}));
	CHECK(p.Address(did[0].table + 32) == s.res[kOutput].t.Base40() && p.Address(did[0].table + 64) == 0x9000000);
}

// The scene without an upscaler: its jitter is taken out, and what is none is left alone.
PICTURE_TEST(PlainScaleOfAScene) {
	Page       p;
	const auto s     = Frame();
	const auto shift = [&](float x, float y) {
		Gpu::Words out;
		auto       n = s.n;
		n.jitter[0] = x, n.jitter[1] = y;
		EmitPlainScale(out, {p.page, kSlot, false}, {SetId::Pssr, 3}, s.res[kColor].t, n, s.res[kOutput].t, {3840, 2160});
		const auto did = Read(out);
		CHECK(did.size() == 1 && did[0].program == ProgramId::Scale4A0 && did[0].table == Page::At({SetId::Pssr, 3}) && p.Float(did[0].table + 80) == 2560.0f / 3840.0f);
		return Moved(p, did[0]);
	};
	CHECK(shift(-0.5f, 0.5f) == Shift(-0.5f, 0.5f) && shift(0, 0) == Shift(0, 0));
	CHECK(shift(NAN, 0.25f) == Shift(0, 0) && shift(0.25f, 1914) == Shift(0, 0));
}

// The last pass draws from the upscaler's own image: without a picture that holds the scene, before anything behind it reads.
PICTURE_TEST(LastPassStandIn) {
	Page           p;
	const Upscaler to({2560, 1440}, {3840, 2160});
	auto           s  = Frame(kLastPassStage);
	s.res[kColor].t   = Image(2560, 1440, 50, 0x7000000);
	s.res[kOutput].t  = to.image[kOutput];
	s.n.jitter[0] = 0.25f, s.n.jitter[1] = -0.375f;
	Gpu::Words  out;
	FrameTables at {p.page, kSlot, false, 7}; // (after the guides and the inputs)
	EmitLastPassStandIn(out, at, s);
	const auto did = Read(out);
	CHECK(did.size() == 1 && did[0].program == ProgramId::Scale4A0 && did[0].size == (Size {3840, 2160}) && did[0].table == SlotTable(7));
	CHECK(did[0].only_if == Page::At({SetId::FailFlags, kSlot}) && p.Word(did[0].only_if) == 1 && at.used <= Gpu::kTablesPerSlot);
	CHECK(p.Address(did[0].table) == 0x7000000 && p.Address(did[0].table + 32) == to.image[kOutput].Base40() && Moved(p, did[0]) == Shift(0.25f, -0.375f));
	Gpu::Words wait; // the last of what runs under that condition: nothing is waited for when the picture has come
	Gpu::WaitForWrites(wait, false);
	CHECK(out.size() == 5 + out[4] && std::equal(wait.begin(), wait.end(), out.end() - static_cast<ptrdiff_t>(wait.size())));
}

PICTURE_TEST(TestModeCopies) {
	Page       p;
	const auto s    = Frame();
	Upscaler   to({3840, 2160}, {3840, 2160});
	const auto emit = [&](TestMode mode, uint32_t* left_out) {
		FrameTables at {p.page, kSlot, false};
		Gpu::Words  before, after;
		*left_out = EmitTestCopies(before, after, at, s, to.plane, {}, 0x610000000000ull, mode);
		return std::pair {Read(before), Read(after)};
	};
	uint32_t   left_out = 0;
	const auto probe    = emit(TestMode::Probe, &left_out);
	CHECK(probe.first.size() == 6 && probe.second.empty() && left_out == (1u << kDilatedMotion | 1u << kDilatedDepth)); // (this game's are not there)
	CHECK(probe.first[2].program == ProgramId::PackRg16f && probe.first[0].program == ProgramId::Pack);
	const auto back = emit(TestMode::Roundtrip, &left_out);
	CHECK(back.first.size() == 6 && back.second.size() == 1 && left_out == 0 && back.second[0].only_if == Page::At({SetId::Flags, kSlot}));
	CHECK(emit(TestMode::Passthrough, &left_out).second.empty()); // (the colour is smaller than the output)
	CHECK(emit(TestMode::Passthrough, &left_out).first.size() == 5);
}

// A dump beside an upscaler: the images it is given as the game has them, and its own output, each into its place in the buffer. The tables are the dump's own:
// the frame has none left.
PICTURE_TEST(DumpCopies) {
	Page               p;
	auto               s = Frame();
	const Upscaler     to({3840, 2160}, {2560, 1440}); // (the output is stretched to the game's)
	constexpr uint64_t kBuffer = 0x610000000000ull;
	Gpu::Words         out;
	s.res[kComposition].present = false;
	EmitDumpCopies(out, p.page, false, s, to, kBuffer, 3);
	const auto did = Read(out);
	const unsigned roles[] = {kColor, kDepth, kMotion, kReactive, kOutput};
	CHECK(did.size() == 5 && did[2].program == ProgramId::PackRg16f && did[0].program == ProgramId::Pack);
	for (unsigned i = 0; i < 5; i++) {
		const bool output = roles[i] == kOutput;
		CHECK(did[i].table == Page::At({SetId::Dump, 3, (output ? 5 : i) * 64}) && did[i].only_if == 0 && did[i].s4 == to.plane[roles[i]].pitch);
		CHECK(p.Address(did[i].table) == (output ? to.image[kOutput] : s.res[roles[i]].t).Base40());
		CHECK(did[i].size == (output ? Size {2560, 1440} : Size {s.dims[roles[i]][0], s.dims[roles[i]][1]}));
	}
}
