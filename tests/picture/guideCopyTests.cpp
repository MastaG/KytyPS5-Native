#include "graphics/picture/adapters/guideCopy.h"
#include "graphics/picture/adapters/motionInput.h"
#include "picture/guideWorld.h"

#include <bit>
#include <cmath>

#include <sys/mman.h>

using namespace Picture;
using namespace Picture::Adapters;
using Gpu::ProgramId;
using Gpu::SetId;
using PictureTests::GuideWorld;
using PictureTests::KeepLog;
using PictureTests::Runs;
using PictureTests::Tiled;

namespace {
using Gpu::kR32f;
using Gpu::kRg16f;
using Gpu::kRgba16f;
constexpr uint32_t kTaaStage = 4;

// The game's motion image: ordinary memory, for its start is read when the copy cannot take it.
alignas(256) uint32_t g_motion[65536];
Gpu::Texture Motion(uint32_t format) {
	return Tiled(2560, 1440, format, reinterpret_cast<uint64_t>(g_motion));
}

// A TAA of 2560 x 1440 to 3840 x 2160.
CapturedFrame Frame(uint64_t id = 61) {
	CapturedFrame f;
	f.id    = id;
	f.stage = kTaaStage;
	f.n     = {.jitter = {-0.5f, 0.25f}, .motion_scale = {2560.0f, -1440.0f}, .render = {2560, 1440}, .output = {3840, 2160}, .frame_ms = 16.0f,
	           .near_plane = 0.1f, .far_plane = 1000.0f, .fov_y = 1.0f};
	const auto put = [&f](Res which, uint32_t w, uint32_t h, uint32_t format, uint64_t at) {
		f.res[which]  = {.t = Tiled(w, h, format, at), .present = true};
		f.dims[which] = {w, h};
	};
	put(kColor, 2560, 1440, kRgba16f, 0x710000000);
	put(kDepth, 2560, 1440, kR32f, 0x720000000);
	put(kMotion, 2560, 1440, kRg16f, reinterpret_cast<uint64_t>(g_motion));
	put(kOutput, 3840, 2160, kRgba16f, 0x740000000);
	return f;
}
struct Copied {
	Gpu::Words words;
	unsigned   tables = 0;
	int        set    = -1;
};
Copied Copy(GuideWorld& world, GuideCopy& copy, CapturedFrame frame, const GuideCopy::Needs& needs, unsigned tables = 0, bool compute_ring = false) {
	Copied c;
	c.tables = tables;
	copy.Emit(frame, needs, frame.id % Gpu::kSlots, c.tables, compute_ring, c.words);
	c.set = frame.fg_set;
	CHECK((c.set >= 0) == !c.words.empty() && c.tables == tables + (c.set >= 0 ? 2 : 0));
	if (c.set >= 0) world.images.sets.Drop(c.set);
	return c;
}
bool Taken(const CapturedFrame& frame, const TitleProfile& title, unsigned tables = 0) {
	GuideWorld world;
	GuideCopy  copy(world.page, world.images);
	return Copy(world, copy, frame, {.title = title, .lines = 720}, tables).set >= 0;
}
} // namespace

PICTURE_TEST(DepthFlagsBySource) {
	TitleProfile title;
	CHECK(DepthFlags(title, {}, {}) == kDepthInverted);
	title.framegen.depth = {.inverted = false, .infinite_far = true};
	CHECK(DepthFlags(title, {}, {}) == kDepthInfinite && DepthFlags(title, 0u, {}) == 0 && DepthFlags(title, {}, Upscale::kInverted) == kDepthInverted);
	title.framegen.depth->inverted = true;
	CHECK(DepthFlags(title, {}, {}) == (kDepthInverted | kDepthInfinite));
	title.framegen.depth.reset();
	auto& taa          = title.taa.emplace();
	taa.creation_flags = 0x10;
	CHECK(DepthFlags(title, {}, {}) == kDepthInfinite);
	taa.creation_flags = 0x18 | 0x41;
	CHECK(DepthFlags(title, {}, {}) == (kDepthInverted | kDepthInfinite));
	taa.creation_flags = 0x41;
	CHECK(DepthFlags(title, {}, {}) == 0);
	taa.creation_flags = 0;
	CHECK(DepthFlags(title, {}, {}) == kDepthInverted);
	CHECK(DepthFlags(title, 0u, {}) == 0 && DepthFlags(title, 0x8u, {}) == kDepthInverted); // measured: also when it says "none"
	taa.view_depth = true;
	CHECK(DepthFlags(title, 0u, {}) == (kDepthInverted | kDepthInfinite)); // the copy converts it, whatever it was
	// A packet's own word counts before all of these, also that it has no far plane.
	CHECK(DepthFlags(title, 0x18u, 0u) == 0 && DepthFlags(title, 0u, Upscale::kHdr | Upscale::kInverted) == kDepthInverted);
	CHECK(DepthFlags(title, 0u, Upscale::kInverted | Upscale::kInfinite) == (kDepthInverted | kDepthInfinite));
}

PICTURE_TEST(GuideNumbersAreForTheReducedSize) {
	GuideWorld   world;
	TitleProfile title;
	const auto   f = NumbersOf(Frame(), title, world.images.Layout(), 3, 2);
	CHECK(f.seq == 61 && f.set == 3 && f.factor == 2 && f.render_w == 2560 && f.render_h == 1440 && f.output_w == 3840 && f.output_h == 2160);
	CHECK(f.depth.offset == 12 * world.images.Layout().plane_bytes && f.motion.offset == 13 * world.images.Layout().plane_bytes);
	CHECK(f.depth.width == 1280 && f.depth.height == 720 && f.depth.pitch == 1344 && f.capacity_w == 1282 && f.capacity_h == 720);
	CHECK(f.jitter[0] == -0.25f && f.jitter[1] == 0.125f && f.mv_scale[0] == 1280.0f && f.mv_scale[1] == -720.0f);
	CHECK(f.near_plane == 0.1f && f.far_plane == 1000.0f && f.fov_y == 1.0f && f.frame_ms == 16.0f && !f.reset && !f.hudless_ok);
}

PICTURE_TEST(GuideNumbersMirrored) {
	GuideWorld   world;
	TitleProfile title;
	title.framegen.mirrored = true;
	auto       frame        = Frame();
	const auto f               = NumbersOf(frame, title, world.images.Layout(), 0, 2);
	CHECK(f.jitter[0] == 0.25f && f.jitter[1] == 0.125f && f.mv_scale[0] == -1280.0f && f.mv_scale[1] == -720.0f);
	frame.stage = kLastPassStage; // upscaled before the pass that mirrors: the scene's own orientation
	CHECK(NumbersOf(frame, title, world.images.Layout(), 0, 2).jitter[0] == -0.25f);
	frame.stage            = kPssrStage; // a game that says itself what its setting is now
	frame.display_mirrored = false;
	CHECK(NumbersOf(frame, title, world.images.Layout(), 0, 2).jitter[0] == -0.25f);
	title.framegen.mirrored = false;
	frame.display_mirrored  = true;
	CHECK(NumbersOf(frame, title, world.images.Layout(), 0, 2).jitter[0] == 0.25f);
}

PICTURE_TEST(GuideNumbersOfAPacket) {
	GuideWorld   world;
	TitleProfile title;
	auto         frame  = Frame();
	const auto   camera = [&] {
		const auto f = NumbersOf(frame, title, world.images.Layout(), 0, 2);
		return std::array {f.near_plane, f.far_plane, f.fov_y};
	};
	frame.pssr_range[0] = 0.5f;
	frame.pssr_range[1] = 500.0f;
	frame.pssr_fov      = 0.75f;
	CHECK((camera() == std::array {0.1f, 1000.0f, 1.0f})); // another route's frame has no packet
	frame.stage = kPssrStage;
	CHECK((camera() == std::array {0.5f, 500.0f, 0.75f}));
	frame.pssr_range[1] = 0.5f; // no range
	frame.pssr_fov      = 0;
	CHECK((camera() == std::array {0.1f, 1000.0f, 1.0f}));
	frame.pssr_range[0] = 0;
	frame.pssr_range[1] = 500.0f;
	CHECK((camera() == std::array {0.1f, 1000.0f, 1.0f}));
}

PICTURE_TEST(GuideCopyWords) {
	GuideWorld   world;
	GuideCopy    copy(world.page, world.images);
	TitleProfile title;
	const auto   frame = Frame();
	const auto   c     = Copy(world, copy, frame, {.title = title, .lines = 720, .depth_inverted = true}, 3, true);
	const auto   ran   = Runs(c.words, world.page, ProgramId::FgGuides);
	const auto   entry = 61 * Gpu::kTablesPerSlot + 3;
	CHECK(ran.size() == 1 && ran[0].table == world.page.TableVa(SetId::Slot, entry) && ran[0].compute_ring);
	CHECK(ran[0].w == 1280 && ran[0].h == 720 && ran[0].s4 == 1344 && ran[0].s5 == 2);
	CHECK(world.Holds(SetId::Slot, entry, 0, frame.res[kDepth].t.fields, 8) && world.Holds(SetId::Slot, entry, 8, frame.res[kMotion].t.fields, 8));
	const uint64_t va = world.images.Buffer().Va() + world.images.Layout().plane_bytes;
	const uint32_t motion[] = {static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32u) | (4u << 16u), 1344 * 720, 0xfacu | (kRg16f << 12u) | (1u << 24u)};
	CHECK(world.Holds(SetId::Slot, entry, 20, motion, 4) && world.Word(SetId::Slot, entry, 19) == (0xfacu | (kR32f << 12u) | (1u << 24u)));
	const uint32_t values[] = {2559, 0, 1, 0};
	CHECK(world.Holds(SetId::Slot, entry, 24, values, 4));
	CHECK(world.images.sets.Newest() == 61 && world.images.sets.At(c.set).frame.jitter[0] == -0.25f && !world.images.sets.At(c.set).luminance.valid);
	const uint32_t none[] = {0, 0};
	CHECK(world.Holds(SetId::Slot, entry, 28, none, 2));
}

// Vectors that hold the camera's jitter: the program adds what takes it out.
PICTURE_TEST(GuideCopyWithAMotionBias) {
	GuideWorld         world;
	GuideCopy          copy(world.page, world.images);
	const TitleProfile title;
	auto               frame = Frame();
	frame.n.motion_bias[0]   = 0.25f;
	frame.n.motion_bias[1]   = -2.0f;
	(void)Copy(world, copy, frame, {.title = title, .lines = 720, .depth_inverted = true}, 3, true);
	const uint32_t bias[] = {0x3e800000, 0xc0000000};
	CHECK(world.Holds(SetId::Slot, 61 * Gpu::kTablesPerSlot + 3, 28, bias, 2));
}

// So does the copy for an upscaler; without a bias it is the plain one, through its own table.
PICTURE_TEST(MotionInputWithAMotionBias) {
	GuideWorld             world;
	auto                   frame = Frame();
	const Gpu::Texture     image = Gpu::LinearTexture(0x750000000, 2560, 1440, kRg16f);
	const Gpu::LinearPlane plane {.format = kRg16f};
	const auto             emit = [&] {
		Gpu::Words out;
		EmitMotionInput(out, world.page, frame, {.image = image, .plane = plane, .size = {2560, 1440}}, {SetId::Passthrough, 5}, {SetId::Mv, 5}, nullptr, false);
		return out;
	};
	CHECK(Runs(emit(), world.page, ProgramId::Copy2).size() == 1);
	frame.n.motion_bias[0] = 0.25f;
	frame.n.motion_bias[1] = -2.0f;
	const auto words       = emit();
	const auto ran         = Runs(words, world.page, ProgramId::Copy2Add);
	CHECK(ran.size() == 1 && Runs(words, world.page, ProgramId::Copy2).empty());
	CHECK(ran[0].table == world.page.TableVa(SetId::Mv, 5) && ran[0].w == 2560 && ran[0].h == 1440);
	const uint32_t bias[] = {0x3e800000, 0xc0000000};
	CHECK(world.Holds(SetId::Mv, 5, 0, frame.res[kMotion].t.fields, 8) && world.Holds(SetId::Mv, 5, 8, image.fields, 8) && world.Holds(SetId::Mv, 5, 16, bias, 2));
}

PICTURE_TEST(GuideCopyOfATitle) {
	GuideWorld   world;
	GuideCopy    copy(world.page, world.images);
	TitleProfile title;
	title.framegen.mirrored = title.taa.emplace().view_depth = true;
	auto       frame = Frame();
	const auto ends  = [&](uint32_t mirrored, uint32_t inverted, uint32_t linear) {
		const auto     c        = Copy(world, copy, frame, {.title = title, .lines = 720, .depth_inverted = inverted != 0});
		const uint32_t values[] = {2559, mirrored, inverted, linear};
		const bool     numbers  = world.images.sets.At(c.set).frame.jitter[0] > 0; // (-0.5 as the game gives it)
		return world.Holds(SetId::Slot, 61 * Gpu::kTablesPerSlot, 24, values, 4) && numbers == (mirrored != 0);
	};
	CHECK(ends(1, 0, 1));
	frame.stage = kLastPassStage;
	CHECK(ends(0, 1, 1));
	frame.stage = kPssrStage; // the title's TAA has a distance for depth, its packets have not
	CHECK(ends(1, 1, 0));
}

PICTURE_TEST(GuideCopyTakesOnlyWhatItKnows) {
	TitleProfile title, raster, calibrated;
	raster.taa.emplace().readers = {1};
	calibrated.calibration.emplace();
	CHECK(Taken(Frame(), title) && Taken(Frame(), raster) && Taken(Frame(), calibrated));
	auto wide_motion                 = Frame();
	wide_motion.res[kMotion].t       = Motion(kRgba16f);
	CHECK(!Taken(wide_motion, title) && Taken(wide_motion, raster) && Taken(wide_motion, calibrated));
	auto packet  = wide_motion; // a PSSR packet's, whose check has looked at it
	packet.stage = kPssrStage;
	CHECK(Taken(packet, title));
	auto other_depth                 = Frame();
	other_depth.res[kDepth].t        = Tiled(2560, 1440, 13, 0x720000000);
	CHECK(!Taken(other_depth, title) && !Taken(other_depth, raster) && Taken(other_depth, calibrated));
	auto no_depth                    = Frame();
	no_depth.res[kDepth].present     = false;
	CHECK(!Taken(no_depth, title) && !Taken(no_depth, calibrated));
	auto no_image                    = Frame();
	no_image.res[kDepth].t.fields[4] = 1; // an array
	CHECK(!Taken(no_image, calibrated));
}

PICTURE_TEST(GuideCopyNeedsRoom) {
	const TitleProfile title;
	CHECK(Taken(Frame(), title, Gpu::kTablesPerSlot - 2) && !Taken(Frame(), title, Gpu::kTablesPerSlot - 1));
	auto other_size = Frame();
	other_size.dims[kMotion] = {1280, 720};
	CHECK(!Taken(other_size, title));
	auto wide = Frame(); // not even a 16th of it fits
	wide.dims[kDepth] = wide.dims[kMotion] = {30000, 1440};
	CHECK(!Taken(wide, title));

	GuideWorld    world;
	GuideCopy     copy(world.page, world.images);
	CapturedFrame frame = Frame();
	for (int i = 0; i < FrameGen::kSets; i++) CHECK(world.images.sets.Reserve(1) >= 0);
	CHECK(Copy(world, copy, frame, {.title = title, .lines = 720}).set == -1 && world.images.sets.Newest() == 0); // every set is with somebody
}

PICTURE_TEST(GuideCopySaysWhyAFewTimes) {
	GuideWorld         world;
	GuideCopy          copy(world.page, world.images);
	const TitleProfile title;
	const auto         five_times = [&](const CapturedFrame& frame) {
		for (int i = 0; i < 5; i++) Copy(world, copy, frame, {.title = title, .lines = 720});
	};
	auto other_size          = Frame();
	other_size.dims[kMotion] = {1, 1};
	five_times(other_size);
	CHECK(KeepLog::Count("\"skipped\":\"sizes\"") == 3);

	g_motion[2] = 7;
	g_motion[9] = 8;
	auto no_depth                = Frame();
	no_depth.res[kDepth].present = false;
	five_times(no_depth);
	CHECK(KeepLog::Count("\"skipped\":\"inputs\"") == 3);
	CHECK(KeepLog::Count("\"event\":\"motion_input\"") == 3 && KeepLog::Count("\"read\":65536,\"nonzero\":2,\"first_nonzero\":\"0x00000007\"") == 3);
}

PICTURE_TEST(GuideCopyLooksAtMotionThatCannotBeRead) {
	GuideWorld         world;
	GuideCopy          copy(world.page, world.images);
	const TitleProfile title;
	auto               frame = Frame();
	frame.res[kDepth].present = false;
	const size_t page  = 4096;
	auto* const  start = static_cast<uint32_t*>(mmap(nullptr, 4 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
	CHECK(start != MAP_FAILED && munmap(start + 2 * page / 4, 2 * page) == 0); // the image ends after two pages
	start[page / 4] = 9;
	frame.res[kMotion].t = Tiled(2560, 1440, kRg16f, reinterpret_cast<uint64_t>(start));
	Copy(world, copy, frame, {.title = title, .lines = 720});
	CHECK(KeepLog::Count("\"read\":2048,\"nonzero\":1,\"first_nonzero\":\"0x00000009\"") == 1);
	CHECK(munmap(start, 2 * page) == 0);
	frame.res[kMotion].t = Tiled(2560, 1440, kRg16f, 0x900000000); // nothing there at all
	Copy(world, copy, frame, {.title = title, .lines = 720});
	CHECK(KeepLog::Count("\"read\":0,\"nonzero\":0") == 1);
}

PICTURE_TEST(LuminanceForACalibration) {
	GuideWorld   world;
	GuideCopy    copy(world.page, world.images);
	TitleProfile title;
	title.calibration.emplace();
	const GuideCopy::Needs needs {.title = title, .lines = 720, .luminance = true};
	const auto             frame  = Frame();
	const auto             c      = Copy(world, copy, frame, needs);
	const auto             ran    = Runs(c.words, world.page, ProgramId::CalLuma);
	const auto             planes = world.images.sets.At(c.set).luminance;
	const uint64_t         one    = world.images.Layout().plane_bytes;
	CHECK(c.set == 0 && ran.size() == 2 && planes.valid && planes.in_off == 2 * one && planes.out_off == 3 * one);
	CHECK(ran[0].table == world.page.TableVa(SetId::Cal, 0) && ran[0].w == 1280 && ran[0].h == 720 && ran[0].s5 == 2 && ran[0].s4 == 1344);
	CHECK(ran[1].table == world.page.TableVa(SetId::Cal, 1) && ran[1].w == 1280 && ran[1].h == 720 && ran[1].s5 == 3); // 2160 lines by 3
	CHECK(planes.in_w == 1280 && planes.in_h == 720 && planes.out_w == 1280 && planes.out_h == 720);
	CHECK(world.Holds(SetId::Cal, 0, 0, frame.res[kColor].t.fields, 8) && world.Holds(SetId::Cal, 1, 0, frame.res[kOutput].t.fields, 8));
	CHECK(world.Word(SetId::Cal, 1, 8) == static_cast<uint32_t>(world.images.Buffer().Va() + 3 * one));

	const auto without = [&](const CapturedFrame& f) {
		const auto some = Copy(world, copy, f, needs);
		return some.set >= 0 && Runs(some.words, world.page, ProgramId::CalLuma).empty() && !world.images.sets.At(some.set).luminance.valid;
	};
	auto other_color         = frame;
	other_color.dims[kColor] = {1280, 720};
	CHECK(without(other_color));
	auto no_output                 = frame;
	no_output.res[kOutput].present = false;
	CHECK(without(no_output));
	auto wide_output          = frame;
	wide_output.dims[kOutput] = {5120, 1440}; // by 2: wider than a plane
	CHECK(without(wide_output));

	GuideWorld two({.render = {3840, 2160}, .lines = 720, .sets = FrameGen::kSets, .planes = 2}); // made without room for them
	GuideCopy  other(two.page, two.images);
	CHECK(Runs(Copy(two, other, frame, needs).words, two.page, ProgramId::CalLuma).empty());
}

PICTURE_TEST(LuminanceReadBack) {
	GuideWorld   world;
	GuideCopy    copy(world.page, world.images);
	TitleProfile title;
	title.calibration.emplace();
	const auto frame    = Frame();
	CHECK(!copy.Sample(0)); // nothing copied yet
	const auto c = Copy(world, copy, frame, {.title = title, .lines = 720, .luminance = true});
	CHECK(c.set >= 0);
	const auto  set    = world.images.sets.At(c.set);
	const auto  pitch  = world.images.Layout().pitch;
	auto* const buffer = const_cast<uint8_t*>(world.images.Buffer().Cpu());
	const auto  fill   = [&](uint64_t offset, uint32_t lines, uint32_t word) {
		for (uint32_t i = 0; i < pitch * lines; i++) std::memcpy(buffer + offset + i * 4ull, &word, 4);
	};
	fill(set.luminance.in_off, set.luminance.in_h, std::bit_cast<uint32_t>(0.5f));
	fill(set.luminance.out_off, set.luminance.out_h, std::bit_cast<uint32_t>(2.0f));
	fill(set.frame.depth.offset, set.frame.depth.height, std::bit_cast<uint32_t>(1.0f));
	fill(set.frame.motion.offset, set.frame.motion.height, 0xbc003800u); // 0.5, -1 as halves
	const auto sample = copy.Sample(c.set);
	CHECK(sample && sample->frame == frame.id && sample->input_mean == 0.5 && sample->output_mean == 2.0 && sample->depth_inverted == false);
	CHECK(sample->input[0] == 0.5f && sample->motion[0] == 0.5f && sample->motion[1] == -1.0f);
	CHECK((sample->size == Picture::Size {set.luminance.in_w, set.luminance.in_h}) && sample->pitch == pitch && sample->factor == set.frame.factor);
	CHECK((sample->render == Picture::Size {set.frame.render_w, set.frame.render_h}));
}
