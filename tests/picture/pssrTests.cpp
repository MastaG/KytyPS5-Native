#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/pssr/scenePass.h"
#include "picture/check.h"
#include "picture/frames.h"
#include "picture/shaders.h"

#include <cmath>
#include <cstring>
#include <vector>
#include <limits>
#include <utility>

using namespace Picture;
using namespace Picture::Adapters;
using namespace Picture::Adapters::Pssr;
using namespace PictureTests;

namespace {
void Put(uint32_t (&to)[8], const Gpu::Texture& t) {
	std::memcpy(to, t.fields, 32);
}
Arrival Sent(uint64_t number = 1) {
	Arrival p;
	p.parsed = p.extended = true;
	p.number              = number;
	Put(p.r.input, Image(2560, 1440, kRgba16f, 0x1000000));
	Put(p.r.depth, Image(2560, 1440, kR32f, 0x2000000));
	Put(p.r.motion, Image(2560, 1440, kRg16f, 0x3000000));
	Put(p.r.output, Image(3840, 2160, 36, 0x4000000));
	Put(p.r.exposure, Image(1, 1, 77, 0x5000000));
	p.r.width              = 1920;
	p.r.height             = 1080;
	p.r.context            = 42;
	p.r.flags              = Packet::kReverseDepth;
	p.r.jitter[0]          = 0.25f;
	p.r.pre_exposure       = 1.5f;
	p.e.present            = Packet::kHasDepthRange;
	p.e.depth_range[0]     = 0.125f;
	p.e.depth_range[1]     = 1024;
	p.e.context_width      = 3840;
	p.e.context_height     = 2160;
	p.e.context_generation = 1;
	return p;
}
constexpr FrameExtras kExtras {.id = 5, .number = 6, .packet = 7, .near_plane = 0.5f, .far_plane = 500, .fov_y = 0.75f};
} // namespace

PICTURE_TEST(PssrFrame) {
	Arrival p = Sent();
	auto    s = FrameOf(p.r, p.e, kExtras);
	CHECK(s.id == 5 && s.packet == 7 && s.source_id == 6 && s.stage == kPssrStage && s.n.render == (Size {1920, 1080}) && s.n.output == (Size {3840, 2160}));
	CHECK(s.n.near_plane == 500 && s.n.far_plane == 0.5f && s.n.fov_y == 0.75f && s.n.pre_exposure == 1.5f && s.n.jitter[0] == 0.25f);
	CHECK(s.pssr_range[0] == 0.125f && s.pssr_range[1] == 1024 && s.pssr_pack == 0 && s.pssr_exposure.IsNull());
	CHECK(s.pssr_flags == (Upscale::kDynamic | Upscale::kHdr | Upscale::kInverted));
	for (const unsigned i: {kColor, kDepth, kMotion, kOutput}) CHECK(s.res[i].present);
	CHECK(!s.res[kReactive].present && !s.res[kExposure].present);
	p.e.dispatch_id    = 77;
	p.e.depth_range[1] = std::numeric_limits<float>::infinity();
	auto extras        = kExtras;
	extras.compress = extras.shadow_repair = true;
	s                                      = FrameOf(p.r, p.e, extras);
	CHECK(s.source_id == 77 && s.n.near_plane == std::numeric_limits<float>::max() && s.n.far_plane == 0.125f && s.pssr_range[1] == 0);
	CHECK(s.pssr_flags == (Upscale::kDynamic | Upscale::kInverted | Upscale::kInfinite) && s.pssr_pack == 3 && s.pssr_exposure.Base40() == 0x5000000);
}

// Of the older library: depth that is not reversed, and vectors that hold the camera's jitter.
PICTURE_TEST(PssrFrameWithStandardDepthAndAnOffset) {
	Arrival p     = Sent();
	p.r.flags     = 0;
	const auto at = FrameOf(p.r, p.e, kExtras);
	CHECK(at.pssr_flags == (Upscale::kDynamic | Upscale::kHdr) && at.n.near_plane == 0.5f && at.n.far_plane == 500);
	CHECK(at.pssr_range[0] == 0.125f && at.pssr_range[1] == 1024 && at.n.motion_bias[0] == 0 && at.n.motion_bias[1] == 0);
	p.r.motion_scale[0] = -1920, p.r.motion_scale[1] = -1080;
	p.e.motion_offset[0] = 0.375f, p.e.motion_offset[1] = -0.54f;
	const auto s = FrameOf(p.r, p.e, kExtras);
	// (vector * scale + offset, in render pixels, is (vector + bias) * scale)
	CHECK(s.n.motion_bias[0] == 0.375f / -1920 && s.n.motion_bias[1] == -0.54f / -1080 && s.n.motion_scale[0] == -1920);
	p.e.depth_range[1] = std::numeric_limits<float>::infinity();
	const auto far     = FrameOf(p.r, p.e, kExtras);
	CHECK(far.n.near_plane == 0.125f && far.n.far_plane == std::numeric_limits<float>::max() && far.pssr_flags == (Upscale::kDynamic | Upscale::kHdr | Upscale::kInfinite));
}

// What an upscaler without the game's exposure image is told, by the title's file. Compressed colours have the exposure in them already.
PICTURE_TEST(PssrFrameMetersItself) {
	const Arrival p      = Sent();
	auto          extras = kExtras;
	extras.auto_exposure = true;
	CHECK(FrameOf(p.r, p.e, extras).pssr_flags == (Upscale::kDynamic | Upscale::kHdr | Upscale::kInverted | Upscale::kAutoExposure));
	CHECK(FrameOf(p.r, p.e, extras).n.pre_exposure == 1.5f);
	extras.compress = true;
	CHECK((FrameOf(p.r, p.e, extras).pssr_flags & Upscale::kAutoExposure) == 0);
}

// A game may ask for less than its context's output for a while: the frame is that size, and what was made for the other one does not serve it.
PICTURE_TEST(PssrFrameOfASmallerOutput) {
	Arrival       p     = Sent();
	const auto    whole = FrameOf(p.r, p.e, kExtras);
	const MadeFor made {.render = whole.n.render, .output = whole.n.output, .flags = whole.pssr_flags};
	Put(p.r.output, Image(2560, 1440, 36, 0x4000000));
	p.e.output_width = 2560, p.e.output_height = 1440;
	const auto s = FrameOf(p.r, p.e, kExtras);
	CHECK(s.n.output == (Size {2560, 1440}) && Serves(made, whole) && !Serves(made, s));
}

PICTURE_TEST(PssrServes) {
	const Arrival p = Sent();
	const auto    s = FrameOf(p.r, p.e, kExtras);
	const MadeFor made {.render = {1920, 1080}, .output = {3840, 2160}, .flags = s.pssr_flags};
	const auto    with = [&](auto change) {
		MadeFor m = made;
		change(m);
		return Serves(m, s);
	};
	CHECK(Serves(made, s));
	CHECK(!with([](auto& m) { m.render = {2560, 1440}; }) && with([](auto& m) { m.render = {2560, 1440}, m.smaller_too = true; }));
	CHECK(with([](auto& m) { m.smaller_too = true; }) && !with([](auto& m) { m.render = {2560, 1079}, m.smaller_too = true; }));
	CHECK(!with([](auto& m) { m.flags ^= Upscale::kHdr; }) && !with([](auto& m) { m.output.h = 1440; }));
}

PICTURE_TEST(PssrStatus) {
	PacketRoute r;
	CHECK(r.Now().unwritten_ms == -1 && r.Now().plain_since_ms == 0);
	Arrival    p;
	const auto done = [&](Outcome o, Reason why, double now) { r.Done(p, o, why, Mode::HlxHdr, now); };
	{ // the size that the menu and the overlay say
		PacketRoute sizes;
		const auto  packets = [&](uint32_t lines, int n, Outcome o = Outcome::Upscaled) {
            auto one     = p;
            one.r.height = lines;
            for (int i = 0; i < n; i++) sizes.Done(one, o, Reason::None, Mode::HlxHdr, 1);
            const auto render = sizes.Now().render;
            return std::pair(render.Largest(), render.GoesBelow());
		};
		using Says = std::pair<uint32_t, bool>;
		const auto now = [&] { return std::pair(sizes.Now().render.Last(), sizes.Now().render.Varies()); };
		CHECK(packets(720, 3, Outcome::None) == Says(0, false) && now() == Says(0, false)); // (nothing took them)
		// PPSA21564 as it was played: its title screen, then play, with a few frames smaller now and then.
		CHECK(packets(2160, 26) == Says(2160, false) && packets(1872, 17) == Says(2160, true) && now() == Says(1872, false));
		CHECK(packets(1368, 119) == Says(2160, true) && packets(1368, 1) == Says(1368, false) && packets(1368, 3700) == Says(1368, false) && now() == Says(1368, false)); // (two changes are no load)
		for (int i = 0; i < 200; i++) CHECK(packets(1080, 6 + i % 60) == Says(1368, true) && packets(1368, 6 + i % 130) == Says(1368, true)); // (no flicker)
		CHECK(packets(1080, 119) == Says(1368, true) && packets(1080, 1) == Says(1080, false)); // it stays there
		CHECK(packets(1368, 200) == Says(1368, false) && now() == Says(1368, true));
		// One that takes another size each frame: the largest of the last while, which a size that comes no more is out of after 600.
		CHECK(packets(2088, 1) == Says(2088, false));
		for (int i = 0; i < 100; i++) CHECK(packets(1296, 1) == Says(2088, true) && packets(1224, 1) == Says(2088, true));
		for (int i = 0; i < 200; i++) packets(1296, 1), packets(1224, 1);
		CHECK(packets(1224, 1) == Says(1296, true));
	}
	r.Count(p);
	CHECK(p.number == 1);
	done(Outcome::None, Reason::Busy, 10);
	CHECK(r.Now().unwritten_ms == 0);
	done(Outcome::None, Reason::Busy, 12);
	CHECK(r.Now().unwritten_ms == 2000 && r.Unwritten() == 2 && r.Now().plain_since_ms == 0);
	done(Outcome::Plain, Reason::Starting, 13);
	done(Outcome::Plain, Reason::Memory, 14);
	CHECK(r.Now().unwritten_ms == 0 && r.Now().plain_since_ms == 13000 && std::strcmp(r.Now().plain_reason, "memory") == 0);
	done(Outcome::Upscaled, Reason::None, 15);
	CHECK(r.Now().plain_since_ms == 0 && r.Upscaled() == 1 && r.Plain() == 2);
	done(Outcome::Plain, Reason::Requested, 16); // (asked for: nothing to tell)
	CHECK(r.Now().plain_since_ms == 0);
}

namespace {
std::vector<uint32_t> g_written; // the first word of each output image told of
}
PICTURE_TEST(PssrTellsWhatIsWritten) {
	PacketRoute r([](const uint32_t (&output)[8]) { g_written.push_back(output[0]); });
	g_written.clear();
	Arrival p;
	for (const auto outcome: {Outcome::None, Outcome::Plain, Outcome::Upscaled}) {
		p.r.output[0]++;
		r.Done(p, outcome, Reason::None, Mode::HlxHdr, 1);
	}
	CHECK((g_written == std::vector<uint32_t> {2, 3})); // (nothing wrote the first)
}

PICTURE_TEST(PssrReasonsHaveNames) { // the menu's status asks for some by name
	CHECK(std::strcmp(Name(Reason::Memory), "memory") == 0 && std::strcmp(Name(Reason::Contract), "contract") == 0);
	CHECK(std::strcmp(Name(Reason::Settings), "settings") == 0 && std::strcmp(Name(Reason::Layout), "layout") == 0);
	CHECK(std::strcmp(Name(Reason::Unavailable), "unavailable") == 0 && std::strcmp(Name(Reason::Starting), "starting") == 0);
	for (int i = 0; i <= static_cast<int>(Reason::Pack); i++) CHECK(std::strcmp(Name(static_cast<Reason>(i)), "?") != 0);
}

PICTURE_TEST(PssrFollows) {
	PacketRoute r;
	const auto  next = [&r](const Arrival& p, double now, bool handed = true) {
		const auto step = r.Follow(p, now);
		if (handed) r.HandedOver(step);
		return step;
	};
	auto s = next(Sent(1), 1);
	CHECK(s.reset && s.frame_ms == 1000.0f / 60);
	s = next(Sent(2), 1.03125);
	CHECK(!s.reset && s.frame_ms == 31.25f);
	CHECK(!next(Sent(3), 1.04, false).reset && next(Sent(4), 1.05).reset); // one was not handed over
	Arrival p             = Sent(5);
	p.e.context_generation = 2;
	CHECK(next(p, 1.06).reset);
	p.number = 6;
	CHECK(!next(p, 1.07).reset);
	p.number  = 7;
	p.r.flags |= Packet::kReset;
	CHECK(next(p, 1.08).reset);
}

// For every upscaler, and for frame generation: a packet at a cut is a sound one that begins a history. What was thrown away is judged once more as it was.
namespace {
constexpr BaseSession kJittered {.on = true, .form = {.source = Packet::Source::PsmlLegacy, .jitter_in_motion = true}};
struct Offsets { // a game whose motion offset is to be the change of its jitter, packet by packet
	PacketRoute r;
	uint64_t    number   = 0;
	float       far      = 1000;
	float       previous = 0.25f;

	Arrival Next(float jitter, float offset, bool reset = false) {
		Arrival p              = Sent(++number);
		p.form                 = kJittered.form;
		p.e.source             = static_cast<uint32_t>(Packet::Source::PsmlLegacy);
		p.e.title_flags        = Packet::kReverseDepth << kOlderFlagsShift;
		p.e.present           |= Packet::kHasPreviousJitter | (offset != 0 ? Packet::kHasMotionOffset : 0u);
		p.e.depth_range[1]     = far;
		p.r.jitter[0]          = jitter;
		p.e.previous_jitter[0] = std::exchange(previous, jitter);
		p.e.motion_offset[0]   = offset;
		p.r.flags              = (p.r.flags & ~static_cast<uint32_t>(Packet::kReset)) | (reset ? Packet::kReset : 0u);
		r.BeginsAtCut(p, kJittered);
		return p;
	}
	// Whether one whose offset does not fit begins a history. `camera`: a new scene's.
	bool Misfits(bool camera) {
		if (camera) far = far == 1000 ? 500.0f : 1000.0f;
		return Begins(Next(0.25f, 0.5f));
	}
	void Fits(int packets) {
		for (int i = 0; i < packets; i++) CHECK(!Begins(Next(0.25f, 0.25f - previous)));
	}
	static bool Begins(const Arrival& p) { return (p.r.flags & Packet::kReset) != 0; }
};
} // namespace
PICTURE_TEST(PssrBeginsAtACut) {
	Offsets g;
	g.Fits(3);
	const auto kept = g.r.All();
	CHECK(g.Misfits(true) && g.r.Cuts() == 1);
	g.r.PutBack(kept); // (its commands were thrown away)
	g.number--, g.far = 1000;
	CHECK(g.r.Cuts() == 0 && g.Misfits(true) && g.r.Cuts() == 1);
	CHECK(!g.Misfits(false)); // the same camera, and nothing else that goes with a cut
	g.far *= 1.0000001f;
	CHECK(!g.Misfits(false)); // (its far plane, worked out anew)
	g.Fits(5);
	// The packet after the game's own reset. (PPSA21564, job 1630: ten packets after the cut before.)
	CHECK(Offsets::Begins(g.Next(0.25f, 0, true)) && g.Misfits(false) && !g.Misfits(false));
	g.Fits(5);
	// The other way about: the game's jitter ends, and its offset is 0, for which libPsml sets no bit.
	const auto still = g.Next(0, 0);
	CHECK(Offsets::Begins(still) && FormTrouble(still.r, still.e, still.form) == nullptr);
	CHECK(!Offsets::Begins(g.Next(0, 0)));
	CHECK(!Offsets::Begins(g.Next(0.25f, std::numeric_limits<float>::quiet_NaN())));
	auto other                  = kJittered;
	Arrival p                   = g.Next(0.25f, 0.25f);
	p.e.motion_offset[0]        = 0.5f, p.e.depth_range[1] = 100;
	other.form.jitter_in_motion = p.form.jitter_in_motion = false; // (an offset that the file does not name is no cut)
	p.number++;
	g.r.BeginsAtCut(p, other);
	CHECK(!Offsets::Begins(p));
}

// Offsets that do not fit now and then, and go on so: upscaled pictures lie between them, so that nothing else would tell. With and without a new camera each time.
PICTURE_TEST(PssrTellsOfOffsetsThatGoOnNotToFit) {
	for (const bool camera: {false, true}) {
		for (const int apart: {2, 15, 16, 90}) {
			Offsets g;
			g.Fits(3);
			for (size_t i = 0; i < PacketRoute::kUnfitMost; i++) {
				CHECK(g.Misfits(camera) == camera && !g.r.Now().unfit_often);
				g.Fits(apart - 1);
			}
			for (int i = 0; i < 30; i++) {
				CHECK(!g.Misfits(camera) && g.r.Now().unfit_often);
				g.Fits(apart - 1);
				CHECK(g.r.Now().unfit_often || apart == 90); // (there the oldest of them leaves the window in between)
			}
			CHECK(g.r.Cuts() == (camera ? PacketRoute::kUnfitMost : 0));
			g.Fits(static_cast<int>(PacketRoute::kUnfitWindow));
			CHECK(!g.r.Now().unfit_often && g.Misfits(true)); // it is over
		}
	}
	// As close together as the scenes of a real run (three cuts in 164 packets), and all that such a run has: nothing to tell.
	Offsets g;
	for (const int apart: {14, 4048, 60, 7278, 153, 9, 3700}) {
		g.Fits(apart);
		CHECK(g.Misfits(true) && !g.r.Now().unfit_often);
	}
	CHECK(g.r.Cuts() == 7);
}

// A title with a dynamic resolution of its own changes the size every few frames, inside images that stay as they are.
PICTURE_TEST(PssrKeepsItsHistoryOverSizes) {
	using To = PacketRoute::To;
	for (const To to: {To::Upscaler, To::FrameGen}) {
		PacketRoute r;
		const auto  next = [&](Arrival p, double now, bool any_size) {
			const auto step = r.Follow(p, now, to, any_size);
			r.HandedOver(step, to);
			return step.reset;
		};
		Arrival p = Sent(1);
		CHECK(next(p, 1, true)); // the first has none, whatever its size
		p.number = 2, p.r.width = 2432, p.r.height = 1368;
		CHECK(!next(p, 1.02, true));
		p.number = 3, p.r.width = 2304, p.r.height = 1296;
		CHECK(next(p, 1.04, false)); // for one who cannot follow
		p.number = 4, p.r.width = 2432, p.r.height = 1368;
		CHECK(!next(p, 1.06, true));
		// The rest begins one as ever: a packet that is missing, another context, the game's own word.
		p.number = 6, p.r.width = 2304;
		CHECK(next(p, 1.08, true));
		p.number = 7, p.e.context_generation = 2;
		CHECK(next(p, 1.10, true));
		p.number = 8, p.r.flags |= Packet::kReset;
		CHECK(next(p, 1.12, true));
	}
}

// Packets that are scaled plainly give frame generation their guides, one following the other. The upscaler has missed them.
PICTURE_TEST(PssrFollowsForFrameGen) {
	using To = PacketRoute::To;
	PacketRoute r;
	r.HandedOver(r.Follow(Sent(1), 1)), r.HandedOver(r.Follow(Sent(1), 1, To::FrameGen), To::FrameGen);
	for (uint64_t n = 2; n <= 4; n++) {
		const auto step = r.Follow(Sent(n), 1 + 0.03125 * static_cast<double>(n - 1), To::FrameGen);
		CHECK(!step.reset && step.frame_ms == 31.25f);
		r.HandedOver(step, To::FrameGen);
	}
	const auto kept = r.All();
	CHECK(r.Follow(Sent(5), 1.125).reset && !r.Follow(Sent(5), 1.125, To::FrameGen).reset);
	r.HandedOver(r.Follow(Sent(5), 1.125, To::FrameGen), To::FrameGen);
	CHECK(r.Follow(Sent(5), 1.125, To::FrameGen).reset);
	r.PutBack(kept); // (its commands were thrown away)
	CHECK(!r.Follow(Sent(5), 1.125, To::FrameGen).reset);
}

PICTURE_TEST(PssrFieldOfView) {
	PacketRoute   r;
	const Arrival p = Sent();
	float         m[16] {};
	m[0]  = 0.84375f;
	m[5]  = 1.5f;
	m[8]  = 0.25f / -960;
	m[10] = 0.125f / 1023.875f;
	m[11] = -1;
	m[14] = 128 / 1023.875f;
	CHECK(r.FieldOfView(p, true) == 0);
	r.ProjectionSeen(m);
	CHECK(std::fabs(r.FieldOfView(p, true) - 2 * std::atan(1 / 1.5f)) < 1e-6f);
	CHECK(r.FieldOfView(p, true) == 0); // one packet a scene
	r.ProjectionSeen(m);
	CHECK(r.FieldOfView(p, false) == 0 && r.FieldOfView(p, true) == 0); // (used up although nobody wanted it)
	m[8] = 0;
	r.ProjectionSeen(m);
	CHECK(r.FieldOfView(p, true) == 0); // another frame's jitter
}

PICTURE_TEST(PssrSceneProjection) {
	const Shaders        shaders({{0x1000, 77}, {0x2000, 78}});
	alignas(16) float    constants[20] {0, 0, 0, 0, 1.5f, 2.5f};
	alignas(16) uint64_t table[2] {0, reinterpret_cast<uint64_t>(constants)};
	const auto           at = reinterpret_cast<uint64_t>(table);
	float                m[16] {};
	SceneProjection      scene({.shader_hash = 77, .constants = 8, .projection = 16}), none({});
	CHECK(!scene.Read(0x2000, at, m) && !scene.Read(0, at, m) && !none.Read(0x1000, at, m) && !scene.Read(0x1000, 0, m));
	CHECK(scene.Read(0x1000, at, m) && m[0] == 1.5f && m[1] == 2.5f);
	table[1] = 0;
	CHECK(!scene.Read(0x1000, at, m));
}

PICTURE_TEST(PssrSceneProjectionOfTwoTitles) { // each keeps its own answers
	const Shaders        shaders({{0x1000, 77}, {0x2000, 78}});
	alignas(16) float    constants[16] {1.5f};
	alignas(16) uint64_t table[1] {reinterpret_cast<uint64_t>(constants)};
	const auto           at = reinterpret_cast<uint64_t>(table);
	float                m[16] {};
	SceneProjection      one({.shader_hash = 77}), other({.shader_hash = 78});
	for (int i = 0; i < 2; i++) {
		CHECK(one.Read(0x1000, at, m) && !other.Read(0x1000, at, m) && !one.Read(0x2000, at, m) && other.Read(0x2000, at, m));
	}
	CHECK(Shaders::Asked() == 4); // once each
}

PICTURE_TEST(PssrOutputSlots) {
	Page        p;
	OutputSlots o;
	CHECK(o.Free(6));
	o.Scaled(6);
	CHECK(!o.Free(6) && !o.Free(6 + Gpu::kSlots) && o.Free(7));
	CHECK(!o.Passed(6 + Gpu::kSlots, true, p.page) && !o.Free(6)); // (another frame of that slot)
	CHECK(!o.Passed(6, true, p.page) && o.Free(6));
	o.Scaled(6);
	CHECK(o.Passed(6, false, p.page) && !o.Free(6)); // not known to have ended: it stays taken, a new history
	CHECK(o.Passed(7, false, p.page) && o.Free(7));  // (an upscaled frame's slot is the frame worker's to keep)
	o.Scaled(9);
	CHECK(!o.Passed(5, true, p.page) && !o.Free(6)); // (an older frame says nothing of it)
	CHECK(!o.Passed(8, true, p.page) && o.Free(6) && !o.Free(9)); // the ring has passed a later one: 6 has ended, or never ran
}

// Marks that say "not reached" cost no slot for good if later ones are reached: all 64 of them given up, and one frame later they are free.
PICTURE_TEST(PssrOutputSlotsComeBack) {
	Page        p;
	OutputSlots o;
	uint64_t    id = 0;
	for (int times = 0; times < 3; times++) {
		for (uint32_t i = 0; i < Gpu::kSlots; i++) {
			CHECK(o.Free(++id));
			o.Scaled(id);
			CHECK(o.Passed(id, false, p.page));
		}
		CHECK(!o.Free(id + 1));
		CHECK(!o.Passed(++id, true, p.page));
		for (uint64_t next = id + 1; next <= id + Gpu::kSlots; next++) CHECK(o.Free(next));
	}
	o.Scaled(++id); // nothing is left of what was given up there: a frame whose own mark is still to come keeps its slot
	CHECK(!o.Passed(id + 1, true, p.page) && !o.Free(id));
}

PICTURE_TEST(PssrExposureJump) {
	Page        p;
	OutputSlots o;
	uint64_t    id     = 0;
	const auto  passes = [&](float exposure, bool compressed = true) {
		id++;
		*p.page.Table(Gpu::SetId::PssrExposure, static_cast<uint32_t>(id % Gpu::kSlots)) = std::bit_cast<uint32_t>(exposure);
		if (compressed) o.Compressed(id);
		return o.Passed(id, true, p.page);
	};
	CHECK(!passes(1) && !passes(5.9f) && passes(0.9f) && passes(6)); // up or down, by more than six times
	CHECK(!passes(0) && !passes(NAN) && !passes(100, false));       // no exposure, or none that was used: 6 still counts
	CHECK(!passes(35) && passes(1));
	CHECK(!o.Passed(id, true, p.page)); // a frame counts once
	o.Compressed(++id);
	*p.page.Table(Gpu::SetId::PssrExposure, static_cast<uint32_t>(id % Gpu::kSlots)) = std::bit_cast<uint32_t>(100.0f);
	CHECK(!o.Passed(id + Gpu::kSlots, true, p.page) && o.Passed(id, true, p.page)); // (another frame of that slot)
}
