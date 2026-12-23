#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/keepTaa.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "picture/check.h"
#include "picture/frames.h"
#include "picture/shaders.h"

#include <cstring>

using namespace Picture;
using namespace Picture::Adapters;
using namespace Picture::Adapters::Composite;
using namespace PictureTests;

// ---- The render size ----

PICTURE_TEST(RenderSizeAmongWritten) {
	const std::pair written {15, 10};
	CHECK(RenderSizeFollower::AmongWritten(10, 15, written) == 10 && RenderSizeFollower::AmongWritten(15, 10, written) == 15);
	CHECK(!RenderSizeFollower::AmongWritten(15, 15, written) && !RenderSizeFollower::AmongWritten(12, 15, written));
	CHECK(!RenderSizeFollower::AmongWritten(-1, 15, written));
}

PICTURE_TEST(RenderSizeFollowsWhatLasts) {
	RenderSizeFollower f;
	const auto         frames = [&f](int n, int seen, int highest = 0, bool whole = true) {
		std::optional<int> to;
		for (int i = 0; i < n; i++) {
			CHECK(!to);
			to = f.Live(seen, 10, highest, whole);
		}
		return to;
	};
	CHECK(!frames(29, 15) && frames(1, 15) == 15);
	CHECK(!frames(29, 15) && !frames(1, 14) && !frames(28, 14) && frames(1, 14) == 14); // another size begins a new row
	CHECK(!frames(29, 15) && !frames(1, 10) && !frames(29, 15) && frames(1, 15) == 15); // the present one ends it
	CHECK(!frames(40, 15, 16) && frames(30, 15, 15) == 15);                             // not above what the upscaler writes
	CHECK(!frames(40, 0) && !frames(40, -1) && !frames(40, 15, 0, false));
}

PICTURE_TEST(RenderSizeRefusedIsToldLate) {
	RenderSizeFollower f;
	const Size         none, odd {2500, 1400};
	for (int i = 0; i < 119; i++) f.Refused(odd);
	CHECK(f.RefusedSize() == none);
	f.Refused(odd);
	CHECK(f.RefusedSize() == odd);
	f.ForgetRefused(); // the player chose anew; the row goes on
	CHECK(f.RefusedSize() == none);
	f.Refused(odd);
	CHECK(f.RefusedSize() == odd);
	f.Taken();
	CHECK(f.RefusedSize() == none);
	f.Refused(odd);
	CHECK(f.RefusedSize() == none);
}

// ---- The passes that need the game's TAA ----

namespace {
constexpr uint64_t kPlain = 0x1000, kBoth = 0x2000, kHdr = 0x3000, kLost = 0x4000;
TitleProfile       KeepProfile() {
	TitleProfile p;
	p.taa_composite_table     = true;
	p.taa_keep_taa_hashes     = {22};
	p.taa_keep_taa_hashes_hdr = {33};
	return p;
}
} // namespace

PICTURE_TEST(KeepTaaHolds) {
	const Shaders      shaders({{kPlain, 11}, {kBoth, 22}, {kHdr, 33}, {kLost, 0}});
	const TitleProfile p = KeepProfile();
	KeepTaa            k;
	CHECK(!k.Holds(0) && !k.Holds(100));
	k.Seen({.shader = kPlain, .now = 10}, p, true, false);
	k.Seen({.shader = kHdr, .now = 10}, p, true, false); // (its pass counts in HDR alone)
	k.Seen({.shader = kLost, .now = 10}, p, true, false);
	k.Seen({.shader = 0, .now = 10}, p, true, false);
	k.Seen({.shader = kBoth, .now = 10}, p, false, true); // only logged
	CHECK(!k.Holds(10));
	k.Seen({.shader = kBoth, .now = 10}, p, true, false);
	CHECK(k.Holds(10) && k.Holds(10.11) && !k.Holds(10.13));
	k.Seen({.shader = kHdr, .hdr = true, .now = 20}, p, true, false);
	CHECK(k.Holds(20.1));
	TitleProfile other        = p;
	other.taa_composite_table = false;
	k.Seen({.shader = kBoth, .now = 30}, other, true, false);
	CHECK(!k.Holds(30));
}

PICTURE_TEST(KeepTaaHashesAShaderOnce) {
	const Shaders      shaders({{kPlain, 11}, {kBoth, 22}});
	const TitleProfile p = KeepProfile();
	KeepTaa            k;
	for (int i = 0; i < 5; i++) {
		k.Seen({.shader = kPlain, .now = 1.0 + i}, p, true, false);
		k.Seen({.shader = kBoth, .now = 1.0 + i}, p, true, false);
	}
	CHECK(Shaders::Asked() == 2);
}

// ---- The last pass ----

PICTURE_TEST(LastPassShadersKnown) {
	const Shaders shaders({{0x1000, 11}, {0x2000, 22}, {0x3000, 33}});
	TitleProfile  p;
	p.taa_composite_hash = 11;
	LastPassShaders sdr_only;
	CHECK(sdr_only.Of(0x1000, p) == LastPass::Sdr && sdr_only.Of(0x2000, p) == LastPass::None);
	p.taa_composite_hash_hdr = 22;
	LastPassShaders both;
	CHECK(both.Of(0x2000, p) == LastPass::Hdr && both.Of(0x3000, p) == LastPass::None);
	const int asked = Shaders::Asked();
	CHECK(both.Of(0x3000, p) == LastPass::None && Shaders::Asked() == asked);
	alignas(8) static uint32_t nowhere;
	CHECK(both.Of(reinterpret_cast<uint64_t>(&nowhere) & 0xfff, p) == LastPass::None); // cannot be read: asked again
}

namespace {
// Both kinds of draw, in this process's memory.
struct Draw {
	alignas(16) uint32_t table[16] {}, constants[64] {}, root[4] {};
	uint32_t     ud[16] {};
	TitleProfile p;
	DrawExpected expected {50, {2560, 1440}};
	Gpu::Texture scene = Image(2560, 1440, 50, 0x7000000);

	explicit Draw(bool with_table) {
		p.taa_composite_table = with_table;
		const auto put        = [](uint32_t* at, const void* v) { std::memcpy(at, &v, 8); };
		Dimensions(2560, 1440);
		for (unsigned i = 2; i < 64; i++) constants[i] = 0x1000 + i;
		if (with_table) {
			p.taa_composite_ud           = 2;
			p.taa_composite_table_bytes  = 64;
			p.taa_composite_consts_bytes = 256;
			p.taa_composite_scene_off    = 0;
			p.taa_composite_consts_ptr   = 48;
			p.taa_composite_scene        = {2, {0}};
			put(table + 12, constants);
			put(ud + 2, table);
		} else {
			p.taa_composite_scene = {0, {0, 64}};
			put(root, constants);
			root[2] = 0x55;
			root[3] = 0x66;
			put(ud, root);
		}
		Scene(scene);
	}
	void Dimensions(float w, float h) {
		std::memcpy(constants, &w, 4);
		std::memcpy(constants + 1, &h, 4);
	}
	void Scene(const Gpu::Texture& t) { std::memcpy(p.taa_composite_table ? table : constants + 16, t.fields, 32); }
	std::optional<DrawInputs> Read(LastPassReader& r, bool needed = false, double now = 1) const { return r.Read(ud, 0xffff, p, expected, needed, now); }
};
} // namespace

PICTURE_TEST(LastPassRead) {
	for (const bool with_table: {false, true}) {
		LastPassReader r;
		Draw           d(with_table);
		const auto     in = d.Read(r);
		CHECK(in && !in->reused && in->scene.Base40() == 0x7000000 && in->constants[2] == 0x1002);
		CHECK(with_table ? in->table[12] == d.table[12] : in->ui == 0x6600000055ull);
		d.Dimensions(2560.05f, 1440);
		CHECK(d.Read(r));
		d.Dimensions(2560.2f, 1440);
		CHECK(!d.Read(r));
		d.Dimensions(2560, 1440);
		d.Scene(Image(2560, 1440, kRgba16f, 0x7000000));
		CHECK(!d.Read(r));
		d.Scene(Image(1920, 1080, 50, 0x7000000));
		CHECK(!d.Read(r));
		d.expected.render = {1920, 1080};
		d.Dimensions(1920, 1080);
		CHECK(d.Read(r));
	}
}

PICTURE_TEST(LastPassReadStandsIn) {
	LastPassReader r;
	Draw           d(true);
	const uint32_t nowhere[16] {};
	const auto     unread = [&](bool needed, double now) { return r.Read(nowhere, 0xffff, d.p, d.expected, needed, now); };
	CHECK(!unread(true, 1)); // nothing to stand in yet
	CHECK(d.Read(r, false, 1));
	CHECK(!unread(false, 1.1)); // the game's TAA has run: its picture is good
	const auto in = unread(true, 1.5);
	CHECK(in && in->reused && in->scene.Base40() == 0x7000000);
	CHECK(!unread(true, 1.51));
	Draw root(false); // (that kind has none)
	CHECK(root.Read(r, false, 2) && !r.Read(nowhere, 0xffff, root.p, root.expected, true, 2));
}

PICTURE_TEST(LastPassTables) {
	Page               p;
	const Gpu::Texture picture = Image(3840, 2160, kRgba16f, 0x640000000000ull);
	const auto         write   = [&](const Draw& d) {
		LastPassReader r;
		const auto     va = WriteDrawInputs(p.page, 5, *d.Read(r), d.p, picture, {3840, 2160});
		return va - FakeKfd::kVa;
	};
	const auto pointer = [&](uint64_t at) { return (p.Word(at) | static_cast<uint64_t>(p.Word(at + 4)) << 32u) - FakeKfd::kVa; };

	uint64_t at = write(Draw(true));
	CHECK(at == Page::At({Gpu::SetId::CompositeWide, 5}) && p.Address(at) == picture.Base40());
	uint64_t constants = pointer(at + 48);
	CHECK(constants == at + 64 && p.Float(constants) == 3840 && p.Float(constants + 4) == 2160 && p.Word(constants + 8) == 0x1002 && p.Word(constants + 252) == 0x103f);

	at        = write(Draw(false));
	constants = pointer(at);
	CHECK(at == Page::At({Gpu::SetId::Composite, 5}) && constants == at + 32 && p.Word(at + 8) == 0x55 && p.Word(at + 12) == 0x66);
	CHECK(p.Float(constants) == 3840 && p.Float(constants + 12) == 1.0f / 2160 && p.Word(constants + 16) == 0x1004);
	CHECK(p.Address(constants + 64) == picture.Base40());
}

// ---- From the TAA to the last pass ----

namespace {
struct Way {
	Handover       h;
	Upscaler       upscaler {{2560, 1440}, {3840, 2160}};
	Handover::Pass pass {.packet = 7, .shader = 8, .scene = Image(2560, 1440, 50, 0x7000000), .scene_at = 9, .level = 10, .strict = true};

	void Taa(uint64_t id, uint64_t source = 0, bool camera = true) {
		auto s        = std::make_shared<CapturedFrame>(Frame());
		s->id         = id;
		s->source_id  = source != 0 ? source : id;
		s->n.jitter[0] = 0.25f;
		s->n.near_plane = 1;
		s->n.far_plane  = 2;
		s->live_camera  = camera;
		s->camera       = {.near_plane = 0.5f, .far_plane = 100, .fov_y = 0.75f, .infinite = false};
		h.Captured(s);
	}
	std::optional<CapturedFrame> Take(double now) { return h.Take(pass, upscaler, now); }
};
constexpr Copies kAll {.guides = true, .mask = true};
} // namespace

PICTURE_TEST(HandoverPossibleCopies) {
	const Upscaler full({2560, 1440}, {3840, 2160});
	const auto     with = [&](auto change, bool mask = true) {
		CapturedFrame s = Frame();
		Upscaler      u = full;
		change(s, u);
		const auto c = PossibleCopies(s, u.plane, mask);
		return (c.guides ? 2 : 0) + (c.mask ? 1 : 0);
	};
	CHECK(with([](auto&, auto&) {}) == 3 && with([](auto&, auto&) {}, false) == 2);
	CHECK(with([](auto& s, auto&) { s.res[kDepth].present = false; }) == 0 && with([](auto&, auto& u) { u.plane[kMotion].bytes = 0; }) == 0);
	CHECK(with([](auto& s, auto&) { s.res[kReactive].present = false; }) == 2 && with([](auto&, auto& u) { u.plane[kReactive].h--; }) == 2);
	CHECK(with([](auto&, auto& u) { u.plane[kReactive].format = kRgba16f; }) == 2);
	CHECK(with([](auto&, auto& u) { u.plane[kDepth].h--; }) == 3); // (what fits of them is copied)
}

PICTURE_TEST(HandoverExactCopies) {
	const auto with = [](auto change) {
		CapturedFrame s = Frame();
		Upscaler      u({2560, 1440}, {3840, 2160});
		change(s, u);
		return ExactCopies(s, u.plane);
	};
	CHECK(with([](auto&, auto&) {}));
	CHECK(!with([](auto& s, auto&) { s.res[kMotion].present = false; }) && !with([](auto&, auto& u) { u.plane[kDepth].h--; }));
	CHECK(!with([](auto&, auto& u) { u.plane[kMotion].w--; }) && !with([](auto&, auto& u) { u.plane[kColor].bytes = 0; }));
	CHECK(!with([](auto& s, auto&) { s.res[kColor].t = Image(3840, 2160, 36, 0x1000000); }));
}

PICTURE_TEST(HandoverOnlyOfTheSameFrame) {
	Way w;
	CHECK(!w.Take(1));
	w.Taa(1);
	CHECK(!w.Take(1)); // its TAA ran as always
	w.h.Arm(1, kAll, false);
	CHECK(w.h.Armed() && w.Take(1) && !w.h.Armed());
	CHECK(!w.Take(1)); // once
	w.h.Arm(1, kAll, false);
	w.Taa(2); // a TAA since, not handed over
	w.pass.strict = false;
	CHECK(!w.Take(1));
	w.pass.strict = true;
	w.h.Arm(2, kAll, false);
	w.h.Disarm();
	CHECK(!w.Take(1));
	w.h.Arm(2, kAll, false);
	w.pass.scene = Image(1920, 1080, 50, 0x7000000);
	CHECK(!w.Take(1));
}

PICTURE_TEST(HandoverFrame) {
	Way w;
	w.Taa(1);
	w.h.Arm(1, kAll, false);
	auto s = w.Take(1);
	CHECK(s && s->stage == kLastPassStage && s->packet == 7 && s->shader == 8 && s->res[kColor].t.Base40() == 0x7000000 && s->res[kColor].handle == 9);
	CHECK(s->res[kOutput].t.Base40() == w.upscaler.image[kOutput].Base40() && s->n.output == (Size {3840, 2160}) && s->n.output_scale == 1);
	for (const unsigned i: {kDepth, kMotion, kReactive}) CHECK(s->res[i].t.Base40() == w.upscaler.image[i].Base40());
	CHECK(s->early_guides && s->n.jitter[0] == 0.25f && s->n.near_plane == 1); // (not a display scene: the camera stays)
	w.Taa(2);
	w.h.Arm(2, {.guides = true}, true); // no mask was copied; the game's TAA has run
	s = w.Take(1.02);
	CHECK(s && !s->res[kReactive].present && s->n.jitter[0] == 0 && w.h.TaaKept());
	w.Taa(3);
	w.h.Arm(3, {}, false);
	CHECK(!w.Take(1.04)); // the strict rules want copies
	w.pass.strict = false;
	w.h.Arm(3, {}, false);
	s = w.Take(1.04);
	CHECK(s && !s->early_guides && s->res[kDepth].t.Base40() == Frame().res[kDepth].t.Base40() && s->res[kReactive].present);
}

PICTURE_TEST(HandoverHistory) {
	Way        w;
	const auto frame = [&](uint64_t id, uint64_t source, double now, bool handed = true) {
		w.Taa(id, source);
		w.h.Arm(id, kAll, false);
		const auto s = w.Take(now);
		CHECK(s);
		if (handed) w.h.HandedOver();
		return *s;
	};
	auto s = frame(1, 1, 1);
	CHECK(s.n.reset == 1 && s.n.frame_ms == 16.6667f);
	s = frame(2, 2, 1.03125);
	CHECK(s.n.reset == 0 && s.n.frame_ms == 31.25f);
	CHECK(frame(3, 4, 1.05).n.reset == 1); // a TAA was missed
	CHECK(frame(4, 5, 1.07, false).n.reset == 0);
	CHECK(frame(5, 6, 1.09).n.reset == 1); // the one before was not handed over
	w.pass.level = 11;
	CHECK(frame(6, 7, 1.11).n.reset == 1);
	CHECK(frame(7, 8, 1.13).n.reset == 0);
	s = frame(8, 9, 1.3);
	CHECK(s.n.reset == 1 && s.n.frame_ms == 16.6667f);
	CHECK(w.h.Strict().frames == 8 && w.h.Strict().resets == 5);
	// Without the strict rules only a pause ends the history.
	w.pass.strict = false;
	CHECK(frame(9, 20, 1.32).n.reset == 0 && frame(10, 21, 1.5).n.reset == 1);
}

PICTURE_TEST(HandoverCamera) {
	Way w;
	w.pass.display_scene  = true;
	w.pass.upscaler_flags = Upscale::kInverted | Upscale::kInfinite;
	const auto frame      = [&](uint64_t id, bool camera) {
		w.Taa(id, 0, camera);
		w.h.Arm(id, kAll, false);
		return *w.Take(1);
	};
	auto s = frame(1, true);
	CHECK(s.n.near_plane == 1e30f && s.n.far_plane == 0.5f && s.n.fov_y == 0.75f && s.n.pre_exposure == 1);
	s = frame(2, false);
	CHECK(s.n.near_plane == 1e30f && s.n.far_plane == 0.1f);
	w.pass.upscaler_flags = Upscale::kInverted;
	s                     = frame(3, false);
	CHECK(s.n.near_plane == 1 && s.n.far_plane == 2);
}
