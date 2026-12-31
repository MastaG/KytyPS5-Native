// adapters/hud: which way to a picture without HUD a title has, which passes and displays are taken, and the commands and tables of each way.
#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/facts/codeHash.h"
#include "graphics/picture/gpu/guestRead.h"
#include "picture/guideWorld.h"
#include "picture/meanwhile.h"

#include <array>
#include <map>

using namespace Picture;
using namespace Picture::Adapters::Hud;
using Gpu::ProgramId;
using Gpu::SetId;
using PictureTests::GuideWorld;
using PictureTests::KeepLog;
using PictureTests::Runs;
using PictureTests::Soon;
using PictureTests::Tiled;

namespace {
constexpr uint32_t kR11g11b10f = 36, kRgba16f = 71;

// A shader is an address here, and its hash the address less this.
constexpr uint64_t kShaders = 0x100000;
int                g_hashed = 0;
struct ShaderHashes {
	ShaderHashes() {
		g_hashed = 0;
		Gpu::SetGuestBacking({.patched_hash = [](uint64_t code, uint64_t* hash) {
			g_hashed++;
			*hash = code - kShaders;
			return code >= kShaders && code < 2 * kShaders;
		}});
	}
	~ShaderHashes() { Gpu::SetGuestBacking({}); }
};
constexpr uint64_t Shader(uint64_t hash) {
	return kShaders + hash;
}
constexpr uint64_t kMain = 1, kOtherSize = 2, kHdr = 3, kHudPass = 4, kSomething = 9;

using Way = Facts::WithoutHud::Way;
// PPSA38500: everything a profile can say of its HUD.
TitleProfile DisplayTitle() {
	TitleProfile t;
	auto&        hud     = t.framegen.without_hud.emplace();
	hud.way              = Way::Display;
	hud.composite        = kMain;
	hud.other_composites = {kOtherSize};
	hud.hdr_composites   = {kHdr};
	hud.hdr_hud_passes   = {kHudPass};
	return t;
}
TitleProfile ReplayTitle() { // PPSA21564
	TitleProfile t;
	auto&        hud = t.framegen.without_hud.emplace();
	hud.way          = Way::Replay;
	hud.composite    = kMain;
	return t;
}
TitleProfile SceneTitle() { // PPSA01341
	TitleProfile t;
	auto&        hud    = t.framegen.without_hud.emplace();
	hud.way             = Way::Scene;
	hud.composite       = kMain;
	hud.scene           = {.ud = 0, .offs = {0x40}};
	t.framegen.mirrored = true;
	return t;
}
DisplayTarget Display(uint32_t format = kChannelLayout8888) {
	return {.base = 0x1055c20000, .width = 3840, .height = 2160, .tile = 27, .format = format, .order = kChannelOrderStandard};
}

DisplayTarget ReplayDisplay() { // PPSA21564's: blue in the lowest bits
	DisplayTarget t = Display(kChannelLayout2101010);
	t.order         = kChannelOrderAlternate;
	return t;
}

struct Registers {
	uint32_t ud[32] {};
	uint32_t have = 0;
	void     Set(unsigned at, const void* p, size_t bytes) {
		std::memcpy(ud + at, p, bytes);
		for (size_t i = 0; i < bytes / 4; i++) have |= 1u << (at + i);
	}
	void Address(unsigned at, const void* p) {
		const auto va = reinterpret_cast<uint64_t>(p);
		Set(at, &va, 8);
	}
};
struct HudWorld: GuideWorld {
	ShaderHashes hashes;
	Hudless      hudless {page, images};
	HdrHud       hdr {page, images};
	Gpu::Words   out;
	HudWorld() { FrameWithGuides(61); }
	// The three values after the descriptors: mirrored, encoded, 8 bits a channel.
	[[nodiscard]] bool Look(uint32_t place, uint32_t mirrored, uint32_t encoded, uint32_t eight_bit) const {
		const uint32_t values[] = {mirrored, encoded, eight_bit};
		return Holds(SetId::Hudless, place, 12, values, 3);
	}
};
} // namespace

PICTURE_TEST(HudWaysOfATitle) {
	const TitleProfile none, scene = SceneTitle(), replay = ReplayTitle(), display = DisplayTitle();
	const Moment       now, upscaled {.upscaler_draws = true}, hdr {.hdr = true}, both {.upscaler_draws = true, .hdr = true};
	for (const Moment& m: {now, upscaled, hdr, both}) CHECK((WaysFor(none, m) == Ways {}));
	CHECK((WaysFor(scene, now) == Ways {.scene = true}) && (WaysFor(scene, upscaled) == Ways {.scene = true, .upscaled = true}));
	CHECK((WaysFor(replay, now) == Ways {.replay = true}) && (WaysFor(replay, hdr) == Ways {.replay = true}));
	// The display is copied after the pass whoever has made the scene: the upscaler's picture from before it lacks the pass's own filter and rounding.
	CHECK((WaysFor(display, now) == Ways {.display = true}) && (WaysFor(display, upscaled) == Ways {.display = true}));
	CHECK((WaysFor(display, hdr) == Ways {.display = true, .hdr = true}) && (WaysFor(display, both) == Ways {.display = true, .hdr = true}));

	TitleProfile hud_after = display; // in HDR too, its HUD goes over the display
	hud_after.framegen.without_hud->hdr_hud_passes.clear();
	CHECK((WaysFor(hud_after, hdr) == Ways {.display = true}) && (WaysFor(hud_after, both) == Ways {.display = true}));
	TitleProfile no_hdr_pass = display;
	no_hdr_pass.framegen.without_hud->hdr_composites.clear();
	CHECK((WaysFor(no_hdr_pass, hdr) == Ways {.display = true}));

	const Moment off {.hdr = true, .display_copies = false}, off_upscaled {.upscaler_draws = true, .display_copies = false};
	CHECK((WaysFor(display, off) == Ways {}) && (WaysFor(display, off_upscaled) == Ways {.upscaled = true}));
	CHECK((WaysFor(scene, off) == Ways {.scene = true}) && (WaysFor(replay, off) == Ways {.replay = true}));
}

PICTURE_TEST(HudPassesByHash) {
	const TitleProfile title = DisplayTitle();
	CHECK(CompositeOf(title, kMain) == Pass::Composite && CompositeOf(title, kOtherSize) == Pass::Composite && CompositeOf(title, kHdr) == Pass::HdrComposite);
	CHECK(CompositeOf(title, kHudPass) == Pass::Other && CompositeOf(title, 0) == Pass::Other);
	CHECK(HudBlendOf(title, kHudPass) == Pass::HudBlend && HudBlendOf(title, kMain) == Pass::Other && HudBlendOf(title, 0) == Pass::Other);
	TitleProfile no_main = title;
	no_main.framegen.without_hud.reset();
	CHECK(CompositeOf(no_main, kOtherSize) == Pass::Other); // then the title has no way at all
}

PICTURE_TEST(HudPassFinderRemembers) {
	ShaderHashes       hashes;
	const TitleProfile title = DisplayTitle();
	static int         notes;
	notes = 0;
	PassFinder finder(CompositeOf, [](const TitleProfile&, uint64_t shader, uint64_t hash, Pass pass) {
		notes++;
		CHECK(shader == Shader(hash) && (pass == Pass::HdrComposite) == (hash == kHdr));
	});
	CHECK(finder.Of(title, 0) == Pass::Other && g_hashed == 0);
	for (int i = 0; i < 3; i++) CHECK(finder.Of(title, Shader(kMain)) == Pass::Composite && finder.Of(title, Shader(kSomething)) == Pass::Other);
	CHECK(g_hashed == 2 && notes == 1); // each looked at once, the found one said once
	CHECK(finder.Of(title, 0x20000) == Pass::Other && finder.Of(title, 0x20000) == Pass::Other); // nothing to read there: asked again
	CHECK(g_hashed > 4);
	const int before = g_hashed;
	CHECK(finder.Of(title, kShaders) == Pass::Other); // its hash will never be known
	const int once = g_hashed;
	CHECK(once > before && finder.Of(title, kShaders) == Pass::Other && g_hashed == once);
	// A game that never stops loading shaders: at 4096 all are forgotten, and found again.
	for (uint64_t i = 100; i < 100 + 4096; i++) CHECK(finder.Of(title, Shader(i)) == Pass::Other);
	CHECK(finder.Of(title, Shader(kMain)) == Pass::Composite && notes == 2);
}

PICTURE_TEST(HudDisplaysThatCanBeCopied) {
	constexpr Size kRoom {3840, 2160};
	const auto     why = [&](auto change, bool ten_bit = false) {
		DisplayTarget t = Display();
		change(t);
		return std::string(Refuse(t, kRoom, ten_bit) != nullptr ? Refuse(t, kRoom, ten_bit) : "");
	};
	const auto has = [](const std::string& text, const char* part) { return text.find(part) != std::string::npos; };
	CHECK(why([](auto&) {}).empty() && why([](auto& t) { t.width = 1920, t.height = 1080; }).empty() && why([](auto& t) { t.tile = 31; }).empty());
	CHECK(has(why([](auto& t) { t.base = 0; }), "no display target"));
	CHECK(has(why([](auto& t) { t.height = 0; }), "no extent") && has(why([](auto& t) { t.width = 0; }), "no extent"));
	CHECK(has(why([](auto& t) { t.width++; }), "larger") && has(why([](auto& t) { t.height++; }), "larger"));
	CHECK(has(why([](auto& t) { t.format = 8; }), "not 8_8_8_8") && has(why([](auto& t) { t.format = 8; }, true), "not 8_8_8_8")); // 10_10_10_2
	CHECK(has(why([](auto& t) { t.order = kChannelOrderAlternate; }), "channel order") && has(why([](auto& t) { t.samples = 4; }), "multisampled"));
	CHECK(has(why([](auto& t) { t.dcc = true; }), "DCC") && has(why([](auto& t) { t.view = true; }), "view"));
	CHECK(has(why([](auto& t) { t.tile = 0; }), "linear") && has(why([](auto& t) { t.tile = 32; }), "linear"));
	const auto ten = [](auto& t) { t.format = kChannelLayout2101010; };
	CHECK(has(why(ten), "2_10_10_10") && why(ten, true).empty() && why([](auto&) {}, true).empty());
	const auto order = [&](uint32_t to, bool ten_bit) {
		return why([&](auto& t) { t.order = to, t.format = ten_bit ? kChannelLayout2101010 : kChannelLayout8888; }, true);
	};
	CHECK(order(kChannelOrderAlternate, true).empty() && has(order(kChannelOrderAlternate, false), "channel order"));
	CHECK(has(order(2, true), "channel order") && has(order(3, true), "channel order")); // the reversed ones
}

PICTURE_TEST(HudDisplayFromRegisters) {
	std::map<uint32_t, uint32_t> context {{0x318, 0x5a1055c2},
	                                      {0x390, 0xab00005a},
	                                      {0x31c, 9u << 2u | 1u << 11u | 1u << 15u},
	                                      {0x3b0, 2559u << 14u | 1439u},
	                                      {0x3b8, 27u << 14u | 0x3fffu}};
	const auto target = [&] { return DisplayTargetOf([&](uint32_t offset) { return context[offset]; }); };
	const auto t      = target();
	CHECK(t.base == 0x5a5a1055c200 && t.width == 2560 && t.height == 1440 && t.tile == 27 && t.format == kChannelLayout2101010 && t.order == kChannelOrderAlternate);
	CHECK(t.samples == 1 && !t.dcc && !t.view);
	context[0x31b] = 1;
	context[0x31c] |= 1u << 28u;
	context[0x31d] = 2u << 12u;
	CHECK(target().samples == 3 && target().dcc && target().view);
}

PICTURE_TEST(HudDisplayAsATexture) {
	const auto fields = [](const DisplayTarget& t) { return std::to_array(TextureOf(t).fields); };
	CHECK((fields(Display()) == std::array<uint32_t, 8> {0x1055c200, 0xc3800000, 3839u >> 2u | 2159u << 14u, 0x91b00fac, 0, 0, 0, 0})); // 8_8_8_8 UNORM
	DisplayTarget high = Display(kChannelLayout2101010);
	high.base          = 0x5a1055c20000;
	CHECK((fields(high) == std::array<uint32_t, 8> {0x1055c200, 0xc320005a, 3839u >> 2u | 2159u << 14u, 0x91b00fac, 0, 0, 0, 0})); // 2_10_10_10 UNORM
	high.order = kChannelOrderAlternate; // blue is in the lowest bits: read as Z, Y, X, W
	CHECK((TextureOf(high).fields[3] & 0xfffu) == (6u | 5u << 3u | 4u << 6u | 7u << 9u) && (TextureOf(high).fields[3] >> 12u) == 0x91b00u);
}

PICTURE_TEST(HudScene) {
	HudWorld           world;
	const TitleProfile title = SceneTitle();
	alignas(16) static uint32_t table[24];
	const auto                  scene = Tiled(2560, 1440, kRgba16f, 0x730000000);
	std::memcpy(table + 16, scene.fields, 32);
	Registers registers;
	registers.Address(0, table);
	const auto copy = [&](uint64_t hash) { return world.hudless.CopyScene(title, Shader(hash), registers.ud, registers.have, title.framegen.mirrored, world.out); };
	CHECK(!copy(kSomething) && world.out.empty() && copy(kMain));
	const auto ran = Runs(world.out, world.page, ProgramId::FgHudless);
	CHECK(ran.size() == 1 && ran[0].table == world.page.TableVa(SetId::Hudless, 0) && ran[0].w == 2560 && ran[0].h == 1440 && ran[0].s4 == 2560 && !ran[0].compute_ring);
	const uint64_t va   = world.images.Buffer().Va() + world.images.Layout().hud_base;
	const uint32_t to[] = {static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32u) | 4u << 16u, 2560 * 1440, 0xfacu | 20u << 12u | 1u << 24u};
	CHECK(world.Holds(SetId::Hudless, 0, 0, scene.fields, 8) && world.Holds(SetId::Hudless, 0, 8, to, 4) && world.Look(0, 1, 0, 0));
	CHECK(world.images.pictures.Has(61) && (world.images.pictures.Of(61)->size == Size {2560, 1440}));
	CHECK(!copy(kMain)); // one a frame
	world.FrameWithGuides(62);
	table[16 + 1] = (table[16 + 1] & ~(511u << 20u)) | 50u << 20u; // another format
	CHECK(!copy(kMain) && KeepLog::Count("\"why\":\"scene T# not as the profile says\",\"format\":50") == 1);
	registers.have = 0;
	CHECK(!copy(kMain) && !world.images.pictures.Has(62));
}

PICTURE_TEST(HudReplay) {
	HudWorld           world;
	const TitleProfile title = ReplayTitle();
	const auto scene = Tiled(3840, 2160, kRgba16f, 0x730000000), hud = Tiled(1, 1, kRgba16f, 0x740000000);
	Registers  registers;
	registers.Set(0, scene.fields, 32);
	std::memcpy(registers.ud + 8, hud.fields, 32); // left over from another draw
	CHECK(!world.hudless.EmptyHud(title, ReplayDisplay(), registers.ud, registers.have, world.out)); // half of what the pass reads
	CHECK(KeepLog::Count("\"have\":255,\"scene_format\":0,\"ui_format\":0}") == 1);
	registers.Set(8, hud.fields, 32);
	CHECK(world.hudless.EmptyHud(title, ReplayDisplay(), registers.ud, registers.have, world.out));
	const auto empty = Gpu::LinearTexture(world.page.TableVa(SetId::TransparentUi, 0), 32, 32, kRgba16f);
	CHECK(world.out.size() == 10 && world.out[1] == 0x014 && std::memcmp(&world.out[2], empty.fields, 32) == 0);
	world.out.clear();
	// What the display cannot be copied from is not drawn for either: nothing is added, and the log says why.
	const auto refuses = [&](auto change) {
		DisplayTarget t = ReplayDisplay();
		change(t);
		return !world.hudless.EmptyHud(title, t, registers.ud, registers.have, world.out) && !world.hudless.CopyDisplay(title, t, world.out) && world.out.empty();
	};
	CHECK(refuses([](auto& t) { t.dcc = true; }) && refuses([](auto& t) { t.height = 2161; }) && refuses([](auto& t) { t.tile = 0; }));
	CHECK(KeepLog::Count("hudless_skipped") == 3 && !world.images.pictures.Has(61));
	CHECK(world.hudless.CopyDisplay(title, ReplayDisplay(), world.out) && world.Look(0, 0, 1, 0));
	CHECK((world.Word(SetId::Hudless, 0, 3) & 0xfffu) == 0xf2eu && (world.Word(SetId::Hudless, 0, 1) >> 20u & 511u) == 50); // A2R10G10B10
	CHECK(!world.hudless.EmptyHud(title, ReplayDisplay(), registers.ud, registers.have, world.out) && KeepLog::Count("hudless_replay_wait\",\"boundary\":61,\"last\":61") == 1);

	// The size, the tiling, the format and the order are the display's own.
	world.FrameWithGuides(62);
	DisplayTarget other = Display();
	other.width = 2560, other.height = 1440, other.tile = 9;
	CHECK(world.hudless.EmptyHud(title, other, registers.ud, registers.have, world.out) && world.hudless.CopyDisplay(title, other, world.out));
	CHECK(world.Holds(SetId::Hudless, 1, 0, TextureOf(other).fields, 8) && world.Look(1, 0, 1, 1) && (world.images.pictures.Of(62)->size == Size {2560, 1440}));

	world.FrameWithGuides(63);
	const auto refused = [&](const Gpu::Texture& s, const Gpu::Texture& h) {
		Registers r;
		r.Set(0, s.fields, 32);
		r.Set(8, h.fields, 32);
		return !world.hudless.EmptyHud(title, ReplayDisplay(), r.ud, r.have, world.out);
	};
	CHECK(refused(Tiled(3841, 2160, kRgba16f, 0x730000000), hud) && refused(Tiled(3840, 2161, kRgba16f, 0x730000000), hud));
	CHECK(refused(scene, {}) && refused(scene, Tiled(1, 1, kRgba16f, 0)) && refused(scene, Tiled(1, 1, 50, 0x740000000)) && refused(Tiled(16, 16, kRgba16f, 0x730000000), hud));
}

PICTURE_TEST(HudReplayOfOtherRegisters) { // another game's pass: the HUD before the scene
	HudWorld     world;
	TitleProfile title                      = ReplayTitle();
	title.framegen.without_hud->scene       = {.ud = 12, .offs = {}, .inline_ud = true};
	title.framegen.without_hud->hud_register = 4;
	Registers registers;
	registers.Set(12, Tiled(3840, 2160, kRgba16f, 0x730000000).fields, 32);
	CHECK(!world.hudless.EmptyHud(title, ReplayDisplay(), registers.ud, registers.have, world.out));
	const uint32_t scene_alone = registers.have;
	registers.Set(4, Tiled(1, 1, kRgba16f, 0x740000000).fields, 32);
	CHECK(!world.hudless.EmptyHud(title, ReplayDisplay(), registers.ud, registers.have & ~scene_alone, world.out));
	CHECK(world.hudless.EmptyHud(title, ReplayDisplay(), registers.ud, registers.have, world.out) && world.out[1] == 0x010);
}

PICTURE_TEST(HudDisplay) {
	HudWorld           world;
	const TitleProfile title = DisplayTitle();
	CHECK(world.hudless.IsComposite(title, Shader(kMain), false) && world.hudless.IsComposite(title, Shader(kOtherSize), true));
	CHECK(!world.hudless.IsComposite(title, Shader(kHdr), false) && world.hudless.IsComposite(title, Shader(kHdr), true)); // by the output there is now
	CHECK(!world.hudless.IsComposite(title, Shader(kHudPass), true));
	// After which passes the display is without the HUD: those in HDR have it in the scene already, unless the title's HUD comes later there too.
	CHECK(world.hudless.ComesBeforeHud(title, Shader(kMain)) && world.hudless.ComesBeforeHud(title, Shader(kOtherSize)));
	TitleProfile hud_after = title;
	hud_after.framegen.without_hud->hdr_hud_passes.clear();
	CHECK(!world.hudless.ComesBeforeHud(title, Shader(kHdr)) && world.hudless.ComesBeforeHud(hud_after, Shader(kHdr)));
	CHECK(world.hudless.CopyDisplay(title, Display(), world.out) && world.Look(0, 0, 1, 1));
	CHECK(world.Holds(SetId::Hudless, 0, 0, TextureOf(Display()).fields, 8));
	world.FrameWithGuides(62);
	CHECK(world.hudless.CopyDisplay(title, Display(kChannelLayout2101010), world.out) && world.Look(1, 0, 1, 0));
	CHECK(world.Word(SetId::Hudless, 1, 8) == static_cast<uint32_t>(world.images.Buffer().Va() + world.images.Layout().PictureAt(1)));
	world.FrameWithGuides(63);
	TitleProfile sdr_only = title;
	sdr_only.framegen.without_hud->hdr_composites.clear();
	for (int i = 0; i < 5; i++) CHECK(!world.hudless.CopyDisplay(sdr_only, Display(kChannelLayout2101010), world.out));
	CHECK(KeepLog::Count("\"why\":\"display is 2_10_10_10") == 3 && !world.images.pictures.Has(63));
}

PICTURE_TEST(HudUpscaled) {
	HudWorld   world;
	const auto picture = Tiled(3840, 2160, kRgba16f, 0x640000000000);
	CHECK(!world.hudless.CopyUpscaled(DisplayTitle(), picture, 0, true, world.out) && world.out.empty());
	CHECK(world.hudless.CopyUpscaled(DisplayTitle(), picture, 70, true, world.out) && world.Look(0, 0, 1, 1) && world.images.pictures.Has(70)); // its own frame, not the newest
	CHECK(world.hudless.CopyUpscaled(SceneTitle(), picture, 71, false, world.out) && world.Look(1, 0, 0, 0)); // (not mirrored: the pass has not run)
	CHECK(!world.hudless.CopyUpscaled(SceneTitle(), Tiled(3844, 2160, kRgba16f, 0x640000000000), 72, false, world.out));
}

PICTURE_TEST(HudCopyKeepsTheTiling) {
	const auto scene = Tiled(3840, 2160, kR11g11b10f, 0x5a0730001300);
	const auto copy  = OntoCopy(scene, 0x630000ab0000);
	CHECK(copy.Base40() == 0x630000ab1300 && copy.fields[1] == ((scene.fields[1] & ~0xffu) | 0x63u)); // bits 8 to 15 are the swizzle
	CHECK(copy.fields[2] == scene.fields[2] && copy.fields[3] == scene.fields[3]);
	CHECK(CopyBytes({3840, 2160}) == 3840ull * 2304 * 4 && CopyBytes({3841, 2304}) == 4096ull * 2304 * 4 && CopyBytes({1, 1}) == 256 * 256 * 4);
}

namespace {
// The passes of an HDR frame: the HUD blended into `scene`, then the last pass, which reads it at `at` of its table.
struct HdrFrames: HudWorld {
	TitleProfile                title = DisplayTitle();
	Gpu::Texture                scene = Tiled(3840, 2160, kR11g11b10f, 0x730000300), hud = Tiled(3840, 2160, kRgba16f, 0x760000000);
	alignas(16) uint32_t        hud_table[24], last_table[24];
	Registers                   hud_registers, last_registers;
	HdrHud::Target              target {.base = 0x730000300, .size = {3840, 2160}, .format = 7};

	HdrFrames() {
		scene.fields[3] = (scene.fields[3] & ~0xfffu) | 0xf2eu; // the game reads its channels as Z, Y, X, W
		for (uint32_t i = 0; i < 24; i++) hud_table[i] = 0x11110000u + i, last_table[i] = 0x22220000u + i;
		std::memcpy(hud_table + 8, hud.fields, 32);
		std::memcpy(last_table + 4, scene.fields, 32);
		hud_registers.Address(0, hud_table);
		last_registers.Address(0, last_table);
	}
	bool     Save() { return hdr.SaveScene(title, Shader(kHudPass), target, out); }
	uint64_t Empty() { return hdr.EmptyHud(title, hud_registers.ud, hud_registers.have, out); }
	bool     Replace() { return hdr.ReplaceScene(title, last_registers.ud, last_registers.have, out); }
	// Past the first two frames: the last pass is known, the copy is there.
	void Settle() {
		CHECK(!Save() && !Replace());
		FrameWithGuides(62);
		CHECK(!Save() && Soon([&] { return hdr.CopyState() == Gpu::LateBuffer::Phase::Ready; }));
		FrameWithGuides(63);
		out.clear();
	}
};
} // namespace

PICTURE_TEST(HudHdrFrames) {
	HdrFrames world;
	CHECK(!world.hdr.SaveScene(world.title, Shader(kMain), world.target, world.out));
	CHECK(!world.Save() && world.Empty() == 0 && world.out.empty()); // nobody knows yet how the last pass reads the scene
	CHECK(KeepLog::Count("\"hdr_ui_waits\",\"boundary\":61,\"why\":\"the last pass has not shown yet") == 1);
	CHECK(!world.Replace() && KeepLog::Count("\"hdr_ui_learned\",\"offset\":16,\"base\":\"0x730000300\",\"format\":36") == 1);
	world.FrameWithGuides(62);
	const int before = PictureTests::FakeKfd::The().created;
	CHECK(!world.Save() && Soon([&] { return world.hdr.CopyState() == Gpu::LateBuffer::Phase::Ready; }));
	CHECK(PictureTests::FakeKfd::The().created == before + 1 && PictureTests::FakeKfd::The().bytes == 3840u * 2304 * 4 + 0x10000);
	CHECK(world.Empty() == 0 && !world.Replace() && world.out.empty() && KeepLog::Count("\"boundary\":62,\"why\":\"the memory for the copy is being made") == 1);

	world.FrameWithGuides(63);
	const uint64_t copy = (PictureTests::FakeKfd::kVa + 0xffff) & ~0xffffull;
	CHECK(world.Save());
	const auto ran = Runs(world.out, world.page, ProgramId::Copy4);
	CHECK(ran.size() == 1 && ran[0].table == world.page.TableVa(SetId::HdrSnap, 0) && ran[0].w == 3840 && ran[0].h == 2160 && !ran[0].compute_ring);
	auto as_stored      = world.scene;
	as_stored.fields[3] = (as_stored.fields[3] & ~0xfffu) | 0xfacu; // (the copy moves them as they are)
	CHECK(world.Holds(SetId::HdrSnap, 0, 0, as_stored.fields, 8) && world.Holds(SetId::HdrSnap, 0, 8, OntoCopy(as_stored, copy).fields, 8));
	CHECK(!world.Save()); // the frame's first HUD pass only

	world.out.clear();
	CHECK(world.Empty() == (copy | 0x300u));
	const auto registers = [&](SetId set, uint32_t entry) {
		const uint64_t va = world.page.TableVa(set, entry);
		return world.out == Gpu::Words {0xc0027600, 0x00c, static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32u)};
	};
	const auto empty = Gpu::LinearTexture(world.page.TableVa(SetId::HdrEmptyUi, 0), 32, 32, kRgba16f);
	CHECK(registers(SetId::HdrBlend, 0) && world.Holds(SetId::HdrBlend, 0, 8, empty.fields, 8));
	CHECK(world.Holds(SetId::HdrBlend, 0, 0, world.hud_table, 8) && world.Holds(SetId::HdrBlend, 0, 16, world.hud_table + 16, 8)); // the rest is the game's

	world.out.clear();
	CHECK(world.Replace() && registers(SetId::HdrReplay, 0) && world.Holds(SetId::HdrReplay, 0, 4, OntoCopy(world.scene, copy).fields, 8));
	CHECK(world.Holds(SetId::HdrReplay, 0, 0, world.last_table, 4) && world.Holds(SetId::HdrReplay, 0, 12, world.last_table + 12, 12));
	CHECK(world.hudless.CopyDisplay(world.title, Display(kChannelLayout2101010), world.out) && !world.Replace()); // it has its picture

	for (uint64_t frame = 64; frame < 64 + 6; frame++) { // the tables of six frames
		world.FrameWithGuides(frame);
		world.out.clear();
		CHECK(world.Save() && Runs(world.out, world.page, ProgramId::Copy4)[0].table == world.page.TableVa(SetId::HdrSnap, (frame - 63) % 6));
	}
}

PICTURE_TEST(HudHdrLockIsFreeForTheLog) { // (lockTests.cpp)
	HdrFrames  world;
	const auto save_again = [&] { // the frame has had its first HUD pass: nothing is done, nothing said
		Gpu::Words none;
		CHECK(!world.hdr.SaveScene(world.title, Shader(kHudPass), world.target, none));
	};
	CHECK(!world.Save()); // (the pass is known from here on)
	world.FrameWithGuides(62);
	{
		const PictureTests::Meanwhile other(save_again);
		CHECK(!world.Save() && !world.Replace() && other.AtOnce(2)); // it waits; how the last pass reads the scene
	}
	world.FrameWithGuides(63);
	CHECK(!world.Save() && Soon([&] { return world.hdr.CopyState() == Gpu::LateBuffer::Phase::Ready; }));
	world.FrameWithGuides(64);
	const PictureTests::Meanwhile other(save_again);
	CHECK(world.Save() && world.Empty() != 0 && world.Replace() && other.AtOnce(3));
}

PICTURE_TEST(HudHdrTargets) {
	HdrFrames world;
	world.Settle();
	uint64_t   frame = 63;
	const auto saves = [&](const HdrHud::Target& target) {
		world.FrameWithGuides(++frame);
		return world.hdr.SaveScene(world.title, Shader(kHudPass), target, world.out);
	};
	const auto with = [&](auto change) {
		HdrHud::Target t = world.target;
		change(t);
		return t;
	};
	CHECK(saves(world.target) && saves(with([](auto& t) { t.format = 4; })) && saves(with([](auto& t) { t.format = 10; })));
	CHECK(!saves(with([](auto& t) { t.format = 3; })) && !saves(with([](auto& t) { t.format = 11; })) && !saves(with([](auto& t) { t.dcc = true; })));
	CHECK(KeepLog::Count("UI blend target not a 32-bit target") == 2);
	CHECK(!saves(with([](auto& t) { t.base = 0; })) && !saves(with([](auto& t) { t.base += 0x10000; })) && !saves(with([](auto& t) { t.size.w = 1920; })));
}

PICTURE_TEST(HudHdrLearnsAgain) {
	HdrFrames world;
	world.Settle();
	CHECK(world.Save());
	world.last_table[7] ^= 1u; // the same image, its channels read in another order: the copy was made for the former T#
	CHECK(!world.Replace() && KeepLog::Count("hdr_ui_learned") == 2);
	world.FrameWithGuides(64);
	CHECK(world.Save() && world.Empty() != 0 && world.Replace());
	world.FrameWithGuides(65);
	CHECK(world.Save());
	std::memset(world.last_table + 4, 0, 32);
	CHECK(!world.Replace() && KeepLog::Count("no plain 2D T#") == 1);
	std::memcpy(world.last_table + 16, world.scene.fields, 32); // the last place in the table
	CHECK(!world.Replace() && KeepLog::Count("\"hdr_ui_learned\",\"offset\":64") == 1);
	world.FrameWithGuides(66);
	CHECK(world.Save());
	std::memset(world.hud_table + 8, 0, 32);
	CHECK(world.Empty() == 0 && KeepLog::Count("UI blend has no UI texture") == 1);
	world.hud_registers.have = 1;
	CHECK(world.Empty() == 0);
}

// The pass that blends the HUD dithers every pixel. A copy that it was not drawn onto differs from the real frame in half of them: no picture without HUD
// is better than that one. It cannot be drawn when its table cannot be read, or the translator does not ask because of what the target is.
PICTURE_TEST(HudHdrCopyWithoutTheDither) {
	HdrFrames world;
	world.Settle();
	CHECK(world.Save());
	world.out.clear();
	CHECK(!world.Replace() && world.out.empty() && KeepLog::Count("the UI blend was not drawn onto the copy\",\"boundary\":63") == 1);
	world.FrameWithGuides(64);
	world.hud_registers.have = 1;
	CHECK(world.Save() && world.Empty() == 0 && !world.Replace());
	world.hud_registers.have = 3;
	world.FrameWithGuides(65);
	CHECK(world.Save() && world.Empty() != 0 && world.Replace());
	world.FrameWithGuides(66);
	CHECK(world.Save() && !world.Replace()); // (that the last frame's was says nothing of this one)
}

// A game that draws its frames into several images in turn: each has a picture without HUD once the last pass has read it.
PICTURE_TEST(HudHdrImagesInTurn) {
	HdrFrames world;
	world.Settle();
	const auto     first = world.scene;
	uint64_t       frame = 63;
	const auto     play  = [&](uint64_t image) { // whether that frame has one
		world.FrameWithGuides(++frame);
		world.target.base = first.Base40() + image * 0x4000000;
		world.scene       = Tiled(3840, 2160, kR11g11b10f, world.target.base);
		std::memcpy(world.last_table + 4, world.scene.fields, 32);
		world.out.clear();
		if (world.Save()) {
			CHECK((world.Empty() & 0xff00u) == (world.target.base & 0xff00u));
		} else {
			CHECK(world.out.empty());
		}
		return world.Replace();
	};
	for (const uint64_t images: {2, 3, 4}) {
		for (uint64_t i = 0; i < images; i++) (void)play(i); // (seen once)
		for (uint64_t i = 0; i < 4 * images; i++) CHECK(play(i % images));
	}
	CHECK(play(3) && !play(4) && play(4)); // a fifth takes the place of the oldest
	CHECK(play(3) && play(2) && play(1) && !play(0));
}

PICTURE_TEST(HudHdrOnlyTheFrameItself) {
	HdrFrames world;
	world.Settle();
	CHECK(world.Save());
	world.FrameWithGuides(64);
	world.target.dcc = true;
	CHECK(!world.Save() && !world.Replace() && world.Empty() == 0); // its HUD pass was not one to copy at: the copy holds frame 63
	world.FrameWithGuides(65);
	std::memset(world.last_table + 4, 0, 32);
	CHECK(!world.Replace() && KeepLog::Count("no plain 2D T#") == 0); // no HUD pass in this frame: nothing to look for
	world.target.dcc = false;
	auto with_levels = world.scene;
	with_levels.fields[3] |= 1u << 16u;
	std::memcpy(world.last_table + 4, with_levels.fields, 32);
	CHECK(with_levels.LastLevel() == 1 && world.Save() && !world.Replace() && KeepLog::Count("no plain 2D T#") == 1);
}

PICTURE_TEST(HudHdrAfterAPause) { // frame generation has given all back, and starts again: the copy is another one, somewhere else
	HdrFrames world;
	auto&     kfd = PictureTests::FakeKfd::The();
	world.Settle();
	CHECK(world.Save() && world.Empty() != 0 && world.Replace());
	const int freed = kfd.freed;
	world.hdr.Copy().Close();
	world.FrameWithGuides(64);
	world.out.clear();
	CHECK(!world.Save() && world.Empty() == 0 && !world.Replace() && world.out.empty() && kfd.freed == freed); // nobody gets it any more
	world.hdr.Copy().Free();
	CHECK(kfd.freed == freed + 1 && world.hdr.CopyState() == Gpu::LateBuffer::Phase::None);

	kfd.va += 0x40000000;
	world.FrameWithGuides(65);
	CHECK(!world.Save() && Soon([&] { return world.hdr.CopyState() == Gpu::LateBuffer::Phase::Ready; }));
	world.FrameWithGuides(66);
	world.out.clear();
	const uint64_t copy = (kfd.va + 0xffff) & ~0xffffull;
	CHECK(world.Save() && (world.Empty() & ~0xffffull) == copy && world.Replace());
	CHECK(world.Holds(SetId::HdrReplay, 1, 4, OntoCopy(world.scene, copy).fields, 8));
}

PICTURE_TEST(HudHdrWithoutMemory) {
	HdrFrames world;
	CHECK(!world.Save() && !world.Replace());
	world.FrameWithGuides(62);
	PictureTests::FakeKfd::The().refuse = true;
	CHECK(!world.Save() && Soon([&] { return world.hdr.CopyState() == Gpu::LateBuffer::Phase::Failed; }));
	world.FrameWithGuides(63);
	CHECK(!world.Save() && world.Empty() == 0 && !world.Replace() && KeepLog::Count("\"hdr_ui_snapshot_buffer\",\"bytes\":35454976,\"ok\":0") == 1);
	CHECK(KeepLog::Count("\"boundary\":63,\"why\":\"there is no memory for the copy") == 1);
}

PICTURE_TEST(HudHdrLargerTarget) { // the game begins at 1080 lines and goes to 2160: the copy has had room for that from the start
	HdrFrames  world;
	const auto large = world.scene;
	std::memcpy(world.last_table + 4, Tiled(1920, 1080, kR11g11b10f, 0x730000300).fields, 32);
	world.target.size = {1920, 1080};
	world.Settle();
	CHECK(world.Save() && PictureTests::FakeKfd::The().bytes == 3840u * 2304 * 4 + 0x10000);
	world.FrameWithGuides(64);
	std::memcpy(world.last_table + 4, large.fields, 32);
	world.target.size = {3840, 2160};
	CHECK(!world.Save() && !world.Replace()); // (the last pass shows how it reads the new image)
	world.FrameWithGuides(65);
	CHECK(world.Save() && world.Empty() != 0 && world.Replace());
	for (uint64_t frame = 66; frame < 70; frame++) { // larger than any picture without HUD
		world.FrameWithGuides(frame);
		world.target.size = frame % 2 == 0 ? Size {3841, 2160} : Size {3840, 2161};
		CHECK(!world.Save() && !world.Replace());
	}
	CHECK(KeepLog::Count("larger than a picture without UI can be\",\"size\":[3841,2160]") == 1 && KeepLog::Count("larger than a picture without UI can be") == 2);
}

// A mistyped hash in a profile is dropped, never read as another one.
PICTURE_TEST(CodeHashText) {
	using Facts::ParseCodeHash;
	uint64_t v = 0;
	CHECK(ParseCodeHash("8331313a188faafa", &v) && v == 0x8331313a188faafaull && ParseCodeHash("0x8331313a188faafb", &v) && v == 0x8331313a188faafbull);
	CHECK(ParseCodeHash("7cc7d702", &v) && v == 0x7cc7d702ull && ParseCodeHash("FF9AD6962CE37A33", &v) && v == 0xff9ad6962ce37a33ull);
	v = 1;
	CHECK(!ParseCodeHash("18331313a188faafa", &v) && !ParseCodeHash("8331313a188faafz", &v) && !ParseCodeHash("8331313a188faafa ", &v) && v == 1);
	CHECK(!ParseCodeHash("", &v) && !ParseCodeHash("0x", &v) && !ParseCodeHash(nullptr, &v) && !ParseCodeHash("0", &v) && !ParseCodeHash("0x0000", &v) && v == 1);
}

PICTURE_TEST(HudHdrOfAnotherTable) { // a game whose passes read 0x40 bytes, the HUD at 0x10
	HdrFrames world;
	world.title.framegen.without_hud->hdr_table = {.bytes = 0x40, .hud = 0x10};
	for (uint32_t i = 0; i < 24; i++) world.hud_table[i] = 0x11110000u + i;
	std::memcpy(world.hud_table + 4, world.hud.fields, 32);
	world.Settle();
	CHECK(world.Save() && world.Empty() != 0);
	CHECK(world.Holds(SetId::HdrBlend, 0, 0, world.hud_table, 4) && world.Holds(SetId::HdrBlend, 0, 12, world.hud_table + 12, 4));
	CHECK(world.Word(SetId::HdrBlend, 0, 4) != world.hud_table[4] && world.Word(SetId::HdrBlend, 0, 16) == 0); // the empty one; nothing past the table
	CHECK(world.Replace());

	world.FrameWithGuides(64); // the scene past what is read of the table: another image, or none
	std::memset(world.last_table, 0, sizeof(world.last_table));
	std::memcpy(world.last_table + 16, world.scene.fields, 32);
	CHECK(world.Save() && !world.Replace());
}
