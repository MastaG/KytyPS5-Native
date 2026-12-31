#include "graphics/picture/adapters/composite/effectsPass.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/inFramePicture.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/composite/otherPass.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/gpu/codeCreated.h"
#include "picture/check.h"
#include "picture/fakeShaders.h"
#include "picture/frames.h"
#include "picture/shaders.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

using namespace Picture;
using namespace Picture::Adapters;
using namespace Picture::Adapters::Composite;
using namespace PictureTests;

// ---- The render size ----

PICTURE_TEST(RenderSizeFollowsWhatLasts) {
	RenderSizeFollower f;
	const auto         frames = [&f](int n, int seen, bool whole = true) {
		std::optional<int> to;
		for (int i = 0; i < n; i++) {
			CHECK(!to);
			to = f.Live(seen, 10, whole);
		}
		return to;
	};
	CHECK(!frames(29, 15) && frames(1, 15) == 15);
	CHECK(!frames(29, 15) && !frames(1, 14) && !frames(28, 14) && frames(1, 14) == 14); // another size begins a new row
	CHECK(!frames(29, 15) && !frames(1, 10) && !frames(29, 15) && frames(1, 15) == 15); // the present one ends it
	CHECK(!frames(40, 0) && !frames(40, -1) && !frames(40, 15, false));
}

PICTURE_TEST(RenderSizeRefusedIsToldLate) {
	RenderSizeFollower f;
	const Size         none, odd {2500, 1400}, other {2496, 1404};
	for (int i = 0; i < 119; i++) f.Refused(odd);
	CHECK(f.RefusedSize() == none);
	f.Refused(odd);
	CHECK(f.RefusedSize() == odd);
	f.Refused(other);
	CHECK(f.RefusedSize() == other); // the last one's
	f.EndRefusals(); // a frame of the right size, or the player chose anew: a new row, not one frame
	CHECK(f.RefusedSize() == none);
	for (int i = 0; i < 119; i++) f.Refused(odd);
	CHECK(f.RefusedSize() == none);
	f.Refused(odd);
	CHECK(f.RefusedSize() == odd);
}

PICTURE_TEST(RenderSizeRefusedEndsFromAnotherThread) {
	RenderSizeFollower f;
	std::atomic<bool>  stop {false};
	std::thread        menu([&] {
		while (!stop) f.EndRefusals();
	});
	for (int i = 0; i < 20000; i++) f.Refused({2500, 1400});
	stop = true;
	menu.join();
	f.EndRefusals();
	CHECK(f.RefusedSize() == Size {}); // nothing of the old row is left
}

// ---- The last pass ----

PICTURE_TEST(LastPassShadersKnown) {
	const Shaders shaders({{0x1000, 11}, {0x2000, 22}, {0x3000, 33}});
	TitleProfile  p;
	p.last_pass.emplace().sdr.shader = 11;
	LastPassShaders sdr_only;
	CHECK(sdr_only.Of(0x1000, p) == LastPass::Sdr && sdr_only.Of(0x2000, p) == LastPass::None);
	p.last_pass->hdr.emplace().shader = 22;
	LastPassShaders both;
	CHECK(both.Of(0x2000, p) == LastPass::Hdr && both.Of(0x3000, p) == LastPass::None);
	const int asked = Shaders::Asked();
	CHECK(both.Of(0x3000, p) == LastPass::None && Shaders::Asked() == asked);
	const uint64_t unmapped = 0x700000000000ull; // cannot be read: asked again
	CHECK(both.Of(unmapped, p) == LastPass::None);
	Shaders::All()[unmapped] = 22;
	CHECK(both.Of(unmapped, p) == LastPass::Hdr);
	const Shaders   lost({{0x4000, 0}}); // hashed as 0 for good, which is what a profile without that pass has, too
	LastPassShaders none;
	CHECK(none.Of(0x4000, {}) == LastPass::None);
	const Shaders some({{0x5000, 11}});
	CHECK(none.Of(0x5000, {}) == LastPass::None);
}

namespace {
// Both kinds of draw, in this process's memory.
struct Draw {
	alignas(16) uint32_t table[16] {}, constants[64] {};
	uint32_t     ud[16] {};
	TitleProfile p;
	DrawExpected expected {50, {2560, 1440}};
	Gpu::Texture scene = Image(2560, 1440, 50, 0x7000000);

	explicit Draw(bool with_table): Draw(with_table ? Facts::LastPassInputs {.user_data = 2, .bytes = 64, .constants = 48, .constants_bytes = 256}
	                                                 : Facts::LastPassInputs {.bytes = 16, .constants_bytes = 96, .inverse_size = true, .scene_in_constants = true, .scene = 64}) {}
	explicit Draw(const Facts::LastPassInputs& layout) {
		p.last_pass.emplace().inputs = layout;
		const auto put        = [](uint32_t* at, const void* v) { std::memcpy(at, &v, 8); };
		Dimensions(2560, 1440);
		for (unsigned i = 2; i < 64; i++) constants[i] = 0x1000 + i;
		for (unsigned i = 0; i < 16; i++) table[i] = 0x50 + i; // (a pointer to the UI, for one)
		put(table + layout.constants / 4, constants);
		put(ud + layout.user_data, table);
		Scene(scene);
	}
	void Dimensions(float w, float h) {
		std::memcpy(constants, &w, 4);
		std::memcpy(constants + 1, &h, 4);
	}
	void Scene(const Gpu::Texture& t) { std::memcpy((p.LastPassHasTable() ? table : constants) + p.last_pass->inputs.scene / 4, t.fields, 32); }
	std::optional<DrawInputs> Read(LastPassReader& r, bool needed = false, double now = 1) const { return r.Read(ud, 0xffff, p, expected, needed, now); }
};
} // namespace

PICTURE_TEST(LastPassRead) {
	for (const bool with_table: {false, true}) {
		LastPassReader r;
		Draw           d(with_table);
		const auto     in = d.Read(r);
		CHECK(in && !in->reused && in->scene.Base40() == 0x7000000 && in->constants[2] == 0x1002);
		CHECK(in->table[12] == (with_table ? d.table[12] : 0) && in->table[2] == d.table[2]);
		CHECK(in->scene_at == reinterpret_cast<uint64_t>(with_table ? d.table : d.constants + 16));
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

PICTURE_TEST(LastPassRefusalsAreLogged) {
	LogLines       log;
	LastPassReader r;
	const uint32_t nowhere[16] {};
	for (const bool with_table: {true, false}) {
		Draw d(with_table);
		CHECK(!r.Read(nowhere, 0xffff, d.p, d.expected, false, 1) && log.Count() == 0); // the game's TAA has run: nothing is lost
		CHECK(!r.Read(nowhere, 0xffff, d.p, d.expected, true, 1) && log.Count() == 1 && log.Any("could not be read"));
		Gpu::Texture array = d.scene;
		array.fields[3] |= 0xfu << 28u; // of another type
		d.Scene(array);
		CHECK(!Gpu::Plain2D(array) && !d.Read(r) && log.Count() == 2 && log.Any("no plain 2D image"));
		log.Clear();
	}
	Draw d(false);
	std::memset(d.ud, 0, sizeof(d.ud));
	for (int i = 0; i < 9; i++) CHECK(!d.Read(r, true));
	CHECK(log.Count() == 2); // four of a kind in all
}

PICTURE_TEST(LastPassShadersLogThatTheTableWasFull) {
	LogLines        log;
	LastPassShaders passes;
	const Shaders   shaders({});
	for (uint64_t i = 1; i <= 4096; i++) Shaders::All()[i << 8u] = i;
	const auto all = [&](uint64_t from, uint64_t to) {
		for (uint64_t i = from; i <= to; i++) (void)passes.Of(i << 8u, {});
	};
	all(1, 4096);
	for (uint64_t i = 1; i <= 100; i++) Gpu::CodeCreated(i << 8u); // looked at again: they are no more than before
	all(1, 100);
	CHECK(log.Count() == 0);
	Shaders::All()[4097u << 8u] = 7;
	all(4097, 4097);
	CHECK(log.Count() == 1 && log.Has(0, "composite_shader_cache_cleared"));
	all(1, 4096);
	CHECK(log.Count() == 1);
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
	CHECK(at == Page::At({Gpu::SetId::Composite, 5}) && constants == at + 32 && p.Word(at + 8) == 0x52 && p.Word(at + 12) == 0x53);
	CHECK(p.Float(constants) == 3840 && p.Float(constants + 12) == 1.0f / 2160 && p.Word(constants + 16) == 0x1004);
	CHECK(p.Address(constants + 64) == picture.Base40());

	// The same kind laid out in another way: read and written where the profile says, and what is not Kyty's stays.
	const Facts::LastPassInputs other {.user_data = 4, .bytes = 32, .constants = 24, .constants_bytes = 160, .scene_in_constants = true, .scene = 96};
	at        = write(Draw(other));
	constants = pointer(at + 24);
	CHECK(at == Page::At({Gpu::SetId::CompositeWide, 5}) && constants == at + 64 && p.Word(at) == 0x50 && p.Word(at + 8) == 0x52 && p.Word(at + 20) == 0x55);
	CHECK(p.Float(constants) == 3840 && p.Float(constants + 4) == 2160 && p.Word(constants + 8) == 0x1002 && p.Word(constants + 64) == 0x1010);
	CHECK(p.Address(constants + 96) == picture.Base40() && p.Word(constants + 128) == 0x1020 && p.Word(constants + 156) == 0x1027);
}

// ---- From the TAA to the last pass ----

namespace {
struct Way {
	Handover       h;
	std::shared_ptr<const CapturedFrame> taa;
	Upscaler       upscaler {{2560, 1440}, {3840, 2160}};
	Handover::Pass pass {.packet = 7, .shader = 8, .scene = Image(2560, 1440, 50, 0x7000000), .scene_at = 9, .level = 10, .strict = true};

	void Taa(uint64_t id, unsigned runs = 1, bool camera = true) { // (the last of `runs` is the one that is given on)
		auto s        = std::make_shared<CapturedFrame>(Frame());
		s->id         = id;
		s->n.jitter[0] = 0.25f;
		s->n.near_plane = 1;
		s->n.far_plane  = 2;
		s->live_camera  = camera;
		s->camera       = {.near_plane = 0.5f, .far_plane = 100, .fov_y = 0.75f, .infinite = false};
		taa             = s;
		for (unsigned i = 0; i < runs; i++) h.NextRun(true);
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
	const auto with = [](auto change, bool colour_in_place = false) {
		CapturedFrame s = Frame();
		Upscaler      u({2560, 1440}, {3840, 2160});
		change(s, u);
		return ExactCopies(s, u.plane, colour_in_place);
	};
	CHECK(with([](auto&, auto&) {}));
	CHECK(!with([](auto& s, auto&) { s.res[kMotion].present = false; }) && !with([](auto&, auto& u) { u.plane[kDepth].h--; }));
	CHECK(!with([](auto&, auto& u) { u.plane[kMotion].w--; }) && !with([](auto&, auto& u) { u.plane[kColor].bytes = 0; }));
	CHECK(!with([](auto& s, auto&) { s.res[kColor].t = Image(3840, 2160, 36, 0x1000000); }));
	// An upscaler that reads the colour where the game has it has no image for that.
	const auto none = [](auto&, auto& u) { u.plane[kColor] = {}; };
	CHECK(!with(none) && with(none, true) && !with([](auto&, auto& u) { u.plane[kColor] = {}, u.plane[kDepth].h--; }, true));
}

// A frame at the last pass, as the upscaler in the game's own frame gets it: the images and numbers of its own, and the camera's planes by their size.
PICTURE_TEST(HandoverPictureInTheFrame) {
	Way w;
	w.Taa(1);
	w.h.Arm(w.taa, kAll, false);
	w.pass.display_scene  = true;
	w.pass.upscaler_flags = Upscale::kInverted;
	const auto s = w.Take(1);
	CHECK(s.has_value());
	const auto p    = PictureOf(*s, w.pass.upscaler_flags);
	const auto same = [](const Upscale::InFramePicture::Image& a, const Gpu::Texture& b) { return std::ranges::equal(a, b.fields); };
	CHECK(same(p.color, w.pass.scene) && same(p.depth, w.upscaler.image[kDepth]) && same(p.motion, w.upscaler.image[kMotion]) && same(p.output, w.upscaler.image[kOutput]));
	CHECK(p.exposure == Upscale::InFramePicture::Image {} && p.particle_mask == Upscale::InFramePicture::Image {} && p.x == 0 && p.y == 0 && p.encoding == 0);
	CHECK(p.render == Size(2560, 1440) && p.jitter[0] == 0.25f && p.motion_scale[0] == s->n.motion_scale[0] && p.motion_scale[1] == s->n.motion_scale[1]);
	CHECK(p.near_plane == 0.5f && p.far_plane == 100 && p.reversed_depth && !p.auto_exposure && !p.sharpen);
	const auto other = PictureOf(*s, Upscale::kAutoExposure);
	CHECK(!other.reversed_depth && other.auto_exposure && other.near_plane == 0.5f);
}

PICTURE_TEST(HandoverOnlyOfTheSameFrame) {
	Way w;
	CHECK(!w.Take(1));
	w.Taa(1);
	CHECK(!w.h.Armed() && !w.Take(1)); // its TAA ran as always
	w.h.Arm(w.taa, kAll, false);
	CHECK(w.h.Armed() && w.h.ArmedId() == 1 && w.Take(1) && !w.h.Armed());
	CHECK(!w.Take(1)); // once
	w.h.Arm(w.taa, kAll, false);
	w.Taa(2); // a TAA since, not handed over
	CHECK(!w.h.Armed() && !w.Take(1));
	w.h.Arm(w.taa, kAll, false);
	w.h.PassEnds(); // the last pass was another than expected
	CHECK(w.h.ArmedId() == 0 && !w.Take(1));
	w.h.Arm(w.taa, kAll, false);
	w.h.NextRun(false); // the same shader for another image
	CHECK(w.h.ArmedId() == 2 && w.Take(1));
	w.h.Arm(w.taa, kAll, false);
	w.pass.scene = Image(1920, 1080, 50, 0x7000000);
	CHECK(!w.Take(1));
}

PICTURE_TEST(HandoverFrame) {
	Way w;
	w.Taa(1);
	w.h.Arm(w.taa, kAll, false);
	auto s = w.Take(1);
	CHECK(s && s->stage == kLastPassStage && s->packet == 7 && s->shader == 8 && s->res[kColor].t.Base40() == 0x7000000 && s->res[kColor].handle == 9);
	CHECK(s->res[kOutput].t.Base40() == w.upscaler.image[kOutput].Base40() && s->n.output == (Size {3840, 2160}) && s->n.output_scale == 1);
	for (const unsigned i: {kDepth, kMotion, kReactive}) CHECK(s->res[i].t.Base40() == w.upscaler.image[i].Base40());
	CHECK(s->early_guides && s->n.jitter[0] == 0.25f && s->n.near_plane == 1); // (not a display scene: the camera stays)
	w.Taa(2);
	w.h.Arm(w.taa, {.guides = true}, true); // no mask was copied; the game's TAA has run
	s = w.Take(1.02);
	CHECK(s && !s->res[kReactive].present && s->n.jitter[0] == 0 && w.h.SceneResolved());
	w.Taa(3);
	w.h.Arm(w.taa, {}, false);
	CHECK(!w.Take(1.04)); // the strict rules want copies
	w.pass.strict = false;
	w.h.Arm(w.taa, {}, false);
	s = w.Take(1.04);
	CHECK(s && !s->early_guides && s->res[kDepth].t.Base40() == Frame().res[kDepth].t.Base40() && s->res[kReactive].present);
}

PICTURE_TEST(HandoverRawScene) {
	Way w;
	w.Taa(1);
	w.h.Arm(w.taa, kAll, true);
	CHECK(w.h.RawScene() == nullptr); // the TAA stays for another reason
	w.h.OfferRawScene(w.taa->res[kColor].t);
	CHECK(w.h.RawScene() == w.taa.get() && w.h.RawImage().Base40() == w.taa->res[kColor].t.Base40() && w.h.SceneResolved());
	auto s = w.Take(1);
	CHECK(s && s->n.jitter[0] == 0); // the pass did not come: the scene is resolved
	w.Taa(2);
	w.h.Arm(w.taa, kAll, true);
	w.h.OfferRawScene(w.taa->res[kColor].t);
	const auto before = w.h.Now();
	const auto turn   = w.h.Turn();
	w.h.RawSceneTaken();
	CHECK(w.h.RawScene() == nullptr && !w.h.SceneResolved() && w.h.Turn() != turn); // once
	s = w.Take(1.02);
	CHECK(s && s->n.jitter[0] == 0.25f);
	w.h.PutBack(before); // the translation was thrown away
	CHECK(w.h.RawScene() != nullptr && w.h.SceneResolved());
	w.h.Arm(w.taa, kAll, true); // nothing is left for the next frame
	CHECK(w.h.RawScene() == nullptr);
	w.h.OfferRawScene(w.taa->res[kColor].t);
	w.h.PassEnds();
	CHECK(w.h.RawScene() == nullptr);
}

PICTURE_TEST(EffectsPassTable) {
	const Facts::EffectsPass pass {.shader = 1, .user_data = 2, .bytes = 1240, .scene = 1152};
	alignas(16) std::array<uint32_t, 310> table {};
	for (uint32_t i = 0; i < table.size(); i++) table[i] = 0x100 + i;
	const auto made = Image(2560, 1440, kRgba16f, 0x7000000), raw = Image(2560, 1440, kRgba16f, 0x8000000);
	std::memcpy(&table[288], made.fields, 32);
	uint32_t ud[16] {};
	const uint64_t at = reinterpret_cast<uint64_t>(table.data());
	std::memcpy(&ud[2], &at, 8);
	CHECK(!ReadEffectsTable(ud, 0x4, pass)); // half of the pointer is not known
	const auto read = ReadEffectsTable(ud, 0xc, pass);
	CHECK(read && read->scene.Base40() == made.Base40());
	Page       p;
	const auto to = WriteEffectsTable(p.page, 5, *read, pass, raw) - FakeKfd::kVa;
	CHECK(to == Page::At({Gpu::SetId::Effects, 5}) && p.Address(to + 1152) == raw.Base40());
	CHECK(p.Word(to) == 0x100 && p.Word(to + 1148) == 0x100 + 287 && p.Word(to + 1184) == 0x100 + 296 && p.Word(to + 1236) == 0x100 + 309);
	ud[2] = ud[3] = 0;
	CHECK(!ReadEffectsTable(ud, 0xc, pass));

	CapturedFrame s = Frame();
	s.res[kOutput].present = true;
	s.res[kOutput].t       = s.res[kColor].t;
	s.n.output_scale       = 1.0f;
	Planes own {};
	CHECK(RawSceneOf(s, own) == RawScene::AsItIs);
	s.n.output_scale = 1.5f; // the TAA applies the exposure: a copy in the upscaler's colour image, where that is the same
	CHECK(RawSceneOf(s, own) == RawScene::None);
	const Size size    = Gpu::SizeOf(s.res[kColor].t);
	own[kColor].w      = size.w;
	own[kColor].h      = size.h;
	own[kColor].format = kRgba16f;
	s.res[kOutput].t   = Image(size.w, size.h, kRgba16f, 0x1000000);
	CHECK(RawSceneOf(s, own) == RawScene::Exposed);
	for (const float bad: {0.0f, -1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
		s.n.output_scale = bad;
		CHECK(RawSceneOf(s, own) == RawScene::None);
	}
	s.n.output_scale = 1.5f;
	own[kColor].w    = size.w + 128;
	CHECK(RawSceneOf(s, own) == RawScene::None);
	own[kColor].w    = size.w;
	s.res[kOutput].t = Image(1280, 720, kRgba16f, 0x1000000);
	CHECK(RawSceneOf(s, own) == RawScene::None);
}

// The registers name a table of pointers, and one of them the table: both are copied, and the copy of the first names the copy of the second.
PICTURE_TEST(EffectsPassTableByPointer) {
	const Facts::EffectsPass pass {.shader = 1, .user_data = 0, .bytes = 416, .scene = 192, .root_bytes = 24, .pointer = 8};
	alignas(16) std::array<uint32_t, 104> table {};
	alignas(16) std::array<uint64_t, 3>   root {0x111100, reinterpret_cast<uint64_t>(table.data()), 0x222200};
	for (uint32_t i = 0; i < table.size(); i++) table[i] = 0x100 + i;
	const auto made = Image(1280, 720, kRgba16f, 0x7000000), raw = Image(1280, 720, kRgba16f, 0x8000000);
	std::memcpy(&table[48], made.fields, 32);
	uint32_t       ud[16] {};
	const uint64_t at = reinterpret_cast<uint64_t>(root.data());
	std::memcpy(ud, &at, 8);
	const auto read = ReadEffectsTable(ud, 0x3, pass);
	CHECK(read && read->scene.Base40() == made.Base40());
	Page           p;
	const uint64_t to = WriteEffectsTable(p.page, 5, *read, pass, raw) - FakeKfd::kVa, copy = Page::At({Gpu::SetId::Effects, 5});
	CHECK(to == copy + 1216 && p.Word(to) == 0x111100 && p.Word(to + 16) == 0x222200);
	CHECK(p.Word(to + 8) == static_cast<uint32_t>(FakeKfd::kVa + copy) && p.Word(to + 12) == static_cast<uint32_t>((FakeKfd::kVa + copy) >> 32u));
	CHECK(p.Address(copy + 192) == raw.Base40() && p.Word(copy) == 0x100 && p.Word(copy + 412) == 0x100 + 103);
	root[1] = 0;
	CHECK(!ReadEffectsTable(ud, 0x3, pass));
}

PICTURE_TEST(HandoverHistory) {
	Way        w;
	const auto frame = [&](uint64_t id, unsigned runs, double now, bool handed = true) {
		w.Taa(id, runs);
		w.h.Arm(w.taa, kAll, false);
		const auto s = w.Take(now);
		CHECK(s);
		if (handed) w.h.HandedOver();
		w.h.PassEnds();
		return *s;
	};
	auto s = frame(1, 1, 1);
	CHECK(s.n.reset == 1 && s.n.frame_ms == 16.6667f);
	s = frame(2, 1, 1.03125);
	CHECK(s.n.reset == 0 && s.n.frame_ms == 31.25f);
	CHECK(frame(3, 2, 1.05).n.reset == 1); // a TAA was missed
	CHECK(frame(4, 1, 1.07, false).n.reset == 0);
	CHECK(frame(5, 1, 1.09).n.reset == 1); // the one before was not handed over
	w.pass.level = 11;
	CHECK(frame(6, 1, 1.11).n.reset == 1);
	CHECK(frame(7, 1, 1.13).n.reset == 0);
	s = frame(8, 1, 1.3);
	CHECK(s.n.reset == 1 && s.n.frame_ms == 16.6667f);
	CHECK(frame(8, 1, 1.32).n.reset == 0);
	w.h.NextRun(false); // the shader runs for another image before the scene, too, or behind it, or the last pass comes twice: nothing is missed
	CHECK(frame(8, 1, 1.34).n.reset == 0);
	w.h.PassEnds();
	CHECK(frame(8, 1, 1.36).n.reset == 0);
	w.h.NextRun(false);
	w.h.PassEnds(); // for the scene at another size: that frame was missed
	CHECK(frame(8, 1, 1.38).n.reset == 1);
	CHECK(w.h.Strict().frames == 12 && w.h.Strict().resets == 6);
	// Without the strict rules a missed frame and a pause end the history, another level does not.
	w.pass.strict = false;
	CHECK(frame(9, 1, 1.4).n.reset == 0 && frame(10, 1, 1.6).n.reset == 1 && frame(11, 2, 1.62).n.reset == 1);
	w.pass.level = 12;
	CHECK(frame(12, 1, 1.64, false).n.reset == 0 && frame(13, 1, 1.66).n.reset == 1 && frame(14, 1, 1.68).n.reset == 0);
	// A TAA that runs twice in every frame at the scene's size is no row of missed frames.
	int resets = 0;
	for (int i = 0; i < 30; i++) resets += frame(15, 2, 1.7 + i * 0.02).n.reset;
	CHECK(resets == static_cast<int>(BelievedGap::kEachTime));
	CHECK(frame(16, 1, 2.3).n.reset == 0 && frame(17, 2, 2.32).n.reset == 1);
}

PICTURE_TEST(HandoverPause) { // (not the strict rules: theirs have a limit of their own)
	const auto after = [](double seconds) {
		Way w;
		w.pass.strict = false;
		for (const double now: {1.0, 1.0 + seconds}) {
			w.Taa(1);
			w.h.Arm(w.taa, kAll, false);
			const auto s = w.Take(now);
			CHECK(s);
			w.h.HandedOver();
			if (now != 1.0) return *s;
			CHECK(s->n.reset == 1 && s->n.frame_ms == 16.6667f); // the first one
		}
		return CapturedFrame {};
	};
	CHECK(after(0.099).n.reset == 0 && std::fabs(after(0.099).n.frame_ms - 99) < 0.01f);
	CHECK(after(0.101).n.reset == 1 && after(0.101).n.frame_ms == 16.6667f);
	CHECK(after(0.0011).n.reset == 0 && std::fabs(after(0.0011).n.frame_ms - 1.1f) < 0.01f);
	CHECK(after(0.0009).n.reset == 0 && after(0.0009).n.frame_ms == 16.6667f); // (too short to be a frame's time; the history holds)
}

// The game goes from the last pass that the upscaler was made for to the other one. Several of a kind in a frame count once, and both in each frame are no change.
PICTURE_TEST(OtherLastPassLasts) {
	OtherPass  p;
	const auto frame = [&p](const char* passes) { // o: ours, x: the other one
		p.NextFrame();
		for (; *passes != 0; passes++) p.Drawn(*passes == 'x');
		return (p.LastFrame() ? 1 : 0) + (p.Lasting() ? 2 : 0); // what its TAA was answered
	};
	CHECK(frame("o") == 0 && frame("x") == 0 && frame("xx") == 1 && frame("x") == 1 && frame("x") == 3);
	p.Forget();
	CHECK(frame("x") == 0 && frame("x") == 1 && frame("") == 1 && frame("o") == 1 && frame("x") == 0); // (a frame without a last pass says nothing)
	for (int i = 0; i < 10; i++) CHECK(frame(i % 2 == 0 ? "ox" : "xo") == (i == 0 ? 1 : 0));
}

PICTURE_TEST(LastPassGoesMissing) {
	OtherPass  p;
	const auto frame = [&p](bool seen) { // what its TAA is answered
		p.NextFrame();
		const bool missing = p.Missing();
		if (seen) p.Seen();
		return missing;
	};
	CHECK(!frame(true) && !frame(true) && !frame(false) && !frame(false) && !frame(false) && frame(false) && frame(false)); // the 3rd TAA in a row after which none came
	CHECK(frame(true) && !frame(true) && !frame(false) && !frame(true));
	p.Forget();
	CHECK(!frame(false) && !frame(false));
}

PICTURE_TEST(HandoverCamera) {
	Way w;
	w.pass.display_scene  = true;
	w.pass.upscaler_flags = Upscale::kInverted | Upscale::kInfinite;
	const auto frame      = [&](uint64_t id, bool camera) {
		w.Taa(id, 1, camera);
		w.h.Arm(w.taa, kAll, false);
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
