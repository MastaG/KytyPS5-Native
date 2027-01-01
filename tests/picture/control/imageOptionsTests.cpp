// Rules of the option resolver that ImagePipelineTests.cpp (one block a title) does not reach: each fails when its rule is taken out.
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/titles/renderSize.h"
#include "picture/check.h"

#include <string>

using namespace Picture::Control;

namespace {
TitleCaps WithProfile() {
	TitleCaps c;
	c.profile      = true;
	c.fg_guides    = true;
	c.mako_program = true;
	c.mako_dynamic = true;
	c.outputs_kyty = {1800, 1440, 1080};
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = true;
	return c;
}
OptionState Option(const TitleCaps& c, const ImageSettings& s, RowKey k, const char* value) {
	return Resolve(c, s, {}, {}).Row(k).options.at(static_cast<size_t>(OptionIndex(k, value)));
}
std::string Why(const TitleCaps& c, const ImageSettings& s, RowKey k, const char* value) {
	const auto o = Option(c, s, k, value);
	return o.ok ? "ok" : o.reason;
}
} // namespace

// What the menu says the picture's height is, and what the run makes (Titles::TargetLines), for each value of "Upscale to". Where the upscaler takes the place of a
// pass that writes less than 4K, it makes that (PictureRunTests, RunCountsWhatItLaysOut).
PICTURE_TEST(OptionsOutputHeightIsTheRuns) {
	auto c = WithProfile();
	for (const int games: {2160, 1440}) {
		c.output_h = games;
		for (int u = 0; u < static_cast<int>(UpscalerKind::Count); u++) {
			for (const int output: {0, 1800, 1440, 1080, 900}) {
				ImageSettings s;
				s.upscaler = static_cast<UpscalerKind>(u);
				s.output   = output;
				CHECK(Resolve(c, s, {}, {}).output_h == Picture::Titles::TargetLines(s.upscaler != UpscalerKind::Game, output, games));
			}
		}
	}
	c.output_h      = 2160; // (the game's last pass stretches it to the screen)
	c.pass_output_h = 1440;
	for (const int output: {0, 1800, 1440}) {
		ImageSettings s;
		s.output = output;
		CHECK(Resolve(c, s, {}, {}).output_h == 2160);
		s.upscaler = UpscalerKind::Fsr3;
		s.render_h = 1440;
		const auto plan = Resolve(c, s, {}, {});
		CHECK(plan.output_h == 1440 && plan.upscaler_mib == UpscalerMiB(UpscalerKind::Fsr3, 1440, 1440, true));
	}
}

PICTURE_TEST(OptionsPssrIsTheOnlyWay) { // without a profile, and with the path
	TitleCaps c;
	CHECK(!c.PssrOnly());
	c.pssr_path = true;
	CHECK(c.PssrOnly());
	c.profile = true;
	CHECK(!c.PssrOnly());
}

PICTURE_TEST(OptionsMissingFilesTurnOffWhatNeedsThem) {
	auto c = WithProfile();
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4_full") == "ok");
	c.library_missing[static_cast<size_t>(UpscalerKind::HlxFull)] = true;
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4_full") == "missing:hlx_full");
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4") == "ok");
	c.hlx_missing = "missing:proton"; // the helper is what is missing first; one that does without it stays
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4_full") == "missing:proton" && Why(c, {}, RowKey::Upscaler, "fsr3") == "ok");
	CHECK(Why(c, {}, RowKey::FrameGen, "mako_dynamic") == "ok");
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = false;
	CHECK(Why(c, {}, RowKey::FrameGen, "mako_dynamic") == "missing:mako_package" && Why(c, {}, RowKey::FrameGen, "mako") == "missing:mako_package");
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3") == "ok" && Why(c, {}, RowKey::FrameGen, "off") == "ok");
	c.mako_dynamic = false; // (no file helps against that)
	CHECK(Why(c, {}, RowKey::FrameGen, "mako_dynamic") == "missing:mako_dynamic");
}

// LSFG runs on any title once its files are there, but the device is made ready for it only at a start with them.
PICTURE_TEST(OptionsLsfg) {
	TitleCaps c;
	CHECK(Why(c, {}, RowKey::FrameGen, "lsfg") == "missing:lsfg");
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Lsfg)] = true;
	CHECK(Why(c, {}, RowKey::FrameGen, "lsfg") == "ok" && Option(c, {}, RowKey::FrameGen, "lsfg").when == When::NextStart);
	c.lsfg_live = true;
	CHECK(Option(c, {}, RowKey::FrameGen, "lsfg").when == When::Apply && Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
}

// Without a profile the row shows for a generator that needs none, once its files are there.
PICTURE_TEST(OptionsShowWhatNeedsNoProfile) {
	TitleCaps c;
	CHECK(!Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = true;
	CHECK(Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
	c.files_there.fill(true);
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Lsfg)] = false;
	CHECK(!Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
}

PICTURE_TEST(OptionsWithoutGuidesFsr3IsOffInBothCadences) {
	auto c      = WithProfile();
	c.fg_guides = false;
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3") == "no_hook");
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3_dynamic") == "no_hook");
	CHECK(Why(c, {}, RowKey::FrameGen, "mako") == "ok");
	c.fg_dynamic_only = true; // (another cadence would not help: the player reads what is in the way of both)
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3") == "no_hook" && Why(c, {}, RowKey::FrameGen, "fsr3_dynamic") == "no_hook");
}

// Of a title ID that its profile was not checked on, the note goes with the fixed cadence of a generator that works with the profile.
PICTURE_TEST(OptionsSayWhatWasNotChecked) {
	auto c             = WithProfile();
	c.profile_untested = true;
	const auto note    = [&c](const char* mode) { return Option(c, {}, RowKey::FrameGen, mode).note; };
	CHECK(note("fsr3") == "untested" && note("off").empty() && note("fsr3_dynamic").empty() && note("mako").empty() && note("mako_dynamic").empty());
	c.fg_dynamic_only = true;
	CHECK(note("fsr3").empty() && Why(c, {}, RowKey::FrameGen, "fsr3") == "dynamic_only" && Why(c, {}, RowKey::FrameGen, "mako") == "ok");
}

// Nobody has said what frame generation takes: that is not nothing.
PICTURE_TEST(OptionsOfUnknownMemory) {
	const auto c = WithProfile();
	for (const auto& m: Picture::FrameGen::kModes) {
		CHECK(c.framegen_mib[static_cast<size_t>(m.mode)] == (m.mode == FrameGenMode::Off ? 0 : -1));
		if (m.mode != FrameGenMode::Off) CHECK(Option(c, {}, RowKey::FrameGen, m.key).mib == -1);
	}
}

PICTURE_TEST(OptionsMakoProgramHasNoDynamicCadence) {
	ImageSettings s;
	s.framegen = FrameGenMode::Mako;
	CHECK(Why(WithProfile(), s, RowKey::MakoVariant, "program") == "ok");
	s.framegen = FrameGenMode::MakoDynamic;
	CHECK(Why(WithProfile(), s, RowKey::MakoVariant, "program") == "not_with:framegen=mako_dynamic");
}

PICTURE_TEST(OptionsPssrWithoutAPathIsOffForThatReason) {
	ImageSettings s; // (with the game's own upscaler too: the missing path comes first)
	CHECK(Why(WithProfile(), s, RowKey::Source, "pssr") == "no_hook");
	s.upscaler = UpscalerKind::Hlx;
	CHECK(Why(WithProfile(), s, RowKey::Source, "pssr") == "no_hook");
	// A choice of it that is left in the menu file: the row, hidden or not, stands on what runs.
	s.source = Source::Pssr;
	CHECK(Resolve(WithProfile(), s, {}, {}).Row(RowKey::Source).selected == 0);
	auto with_path      = WithProfile();
	with_path.pssr_path = true;
	CHECK(Resolve(with_path, s, {}, {}).Row(RowKey::Source).selected == 1);
	s.upscaler = UpscalerKind::Game; // (kept for one of Kyty's: shown, greyed)
	CHECK(Resolve(with_path, s, {}, {}).Row(RowKey::Source).selected == 1);
}

// The menu file keeps a choice that only another one of the player's is in the way of, and drops what cannot be used here (I109).
PICTURE_TEST(OptionsSayWhatNoOtherChoiceBringsBack) {
	const auto unusable = [](const TitleCaps& c, const ImageSettings& s, RowKey k, const char* v) { return Option(c, s, k, v).unusable; };
	auto       c        = WithProfile();
	c.outputs_kyty      = {1440, 1080};
	c.pssr_path         = true;
	const ImageSettings game, kyty {.render_h = 1440, .upscaler = UpscalerKind::HlxDlss};
	// Upscale to: the upscaler, or the render size.
	CHECK(Why(c, game, RowKey::Output, "1440") == "not_with:upscaler=game" && unusable(c, game, RowKey::Output, "1440").empty());
	CHECK(Why(c, kyty, RowKey::Output, "1080") == "below_render" && unusable(c, kyty, RowKey::Output, "1080").empty());
	CHECK(unusable(c, game, RowKey::Output, "1800") == "no_hook" && unusable(c, kyty, RowKey::Output, "1440").empty());
	// Upscaling mode: the upscaler, or MAKO FG's own program.
	CHECK(Why(c, game, RowKey::Source, "pssr") == "not_with:upscaler=game" && unusable(c, game, RowKey::Source, "pssr").empty());
	CHECK(unusable(WithProfile(), game, RowKey::Source, "pssr") == "no_hook");
	const ImageSettings program {.upscaler = UpscalerKind::HlxDlss, .source = Source::Pssr, .framegen = FrameGenMode::Mako, .mako_kyty = false};
	for (const auto& [row, option]: {std::pair(RowKey::Source, "pssr"), std::pair(RowKey::FrameGen, "mako"), std::pair(RowKey::FrameGen, "mako_dynamic"), std::pair(RowKey::MakoVariant, "program")}) {
		CHECK(!Option(c, program, row, option).ok && unusable(c, program, row, option).empty());
	}
	// A file that is missing counts, though another choice is the reason shown.
	auto without         = c;
	without.mako_program = false;
	CHECK(Why(without, program, RowKey::MakoVariant, "program") == "not_with:source=pssr" && unusable(without, program, RowKey::MakoVariant, "program") == "missing:mako_program");
	without.hudless = false;
	CHECK(Why(without, program, RowKey::MakoHudMask, "1") == "not_with_mako_program" && unusable(without, program, RowKey::MakoHudMask, "1") == "no_hook");
	without.hudless = true;
	CHECK(unusable(without, program, RowKey::MakoHudMask, "1").empty());
	// An upscaler without its library, and without a profile: Standard is what the game's own runs with.
	TitleCaps only;
	only.pssr_path                                                    = true;
	only.library_missing[static_cast<size_t>(UpscalerKind::HlxDlss)] = true;
	CHECK(unusable(only, kyty, RowKey::Upscaler, "hlx_dlss_e") == "missing:hlx_dlss" && unusable(only, kyty, RowKey::Upscaler, "game").empty());
	// HLX DLSS is built on this PC, by a start of the game: with one that can, it is there to be chosen for it. So is what it needs on Vulkan.
	auto builds           = c;
	builds.library_missing = only.library_missing;
	builds.hlx_backend_row = true;
	builds.vulkan_built    = false;
	for (const char* why: {"", "missing:dlss_setup", "missing:dlss_space"}) {
		builds.not_built_why = why;
		const std::string code = *why != '\0' ? why : "missing:hlx_dlss";
		CHECK(unusable(builds, game, RowKey::Upscaler, "hlx_dlss_e") == code && unusable(builds, game, RowKey::HlxBackend, "vulkan") == code && ReasonText(code) != code);
	}
	builds.built_at_start = true;
	for (const auto& s: {game, kyty}) {
		const auto dlss = Option(builds, s, RowKey::Upscaler, "hlx_dlss_e"), vulkan = Option(builds, s, RowKey::HlxBackend, "vulkan");
		CHECK(dlss.ok && dlss.when == When::NextStart && dlss.note == "setup_at_start" && vulkan.ok && vulkan.note == "setup_at_start");
		CHECK(Option(builds, s, RowKey::Upscaler, "hlx_fsr4").when == When::Apply && Option(builds, s, RowKey::HlxBackend, "d3d12").note.empty());
	}
	builds.library_missing[static_cast<size_t>(UpscalerKind::HlxFull)] = true; // (that one no start brings)
	CHECK(unusable(builds, game, RowKey::Upscaler, "hlx_fsr4_full") == "missing:hlx_full");
	CHECK(Option(c, game, RowKey::Upscaler, "hlx_dlss_e").when == When::Apply && Option(c, game, RowKey::Upscaler, "hlx_dlss_e").note.empty());
	CHECK(Why(only, kyty, RowKey::Source, "standard") == "no_hook" && unusable(only, kyty, RowKey::Source, "standard").empty());
}

PICTURE_TEST(OptionsASmallerOutputShowsItsOwnMemory) {
	ImageSettings s;
	s.upscaler = UpscalerKind::Fsr3;
	s.render_h = 1080;
	CHECK(Option(WithProfile(), s, RowKey::Output, "1440").mib == UpscalerMiB(UpscalerKind::Fsr3, 1080, 1440, true));
	CHECK(Option(WithProfile(), s, RowKey::Output, "1800").mib == UpscalerMiB(UpscalerKind::Fsr3, 1080, 2160, true)); // (measured as 4K)
	CHECK(Option(WithProfile(), s, RowKey::Output, "1080").mib == UpscalerMiB(UpscalerKind::Fsr3, 1080, 1080, true));
	s.upscaler = UpscalerKind::Game;
	CHECK(Option(WithProfile(), s, RowKey::Output, "1440").mib == -1);
}

// The game renders larger than the "Upscale to" of now, so the whole output is made: each figure counts that, of this size and of a smaller one.
PICTURE_TEST(OptionsAKeptOutputCountsAs4K) {
	const ImageSettings s {.render_h = 1080, .upscaler = UpscalerKind::Fsr3, .output = 1440};
	const MemBudget     kept {.kept_output = 1440};
	const auto          plan = Resolve(WithProfile(), s, {}, kept);
	const auto          mib  = [&](const char* value) { return plan.Row(RowKey::Output).options.at(static_cast<size_t>(OptionIndex(RowKey::Output, value))).mib; };
	const int           whole = UpscalerMiB(UpscalerKind::Fsr3, 1080, 2160, true);
	CHECK(plan.output_h == 2160 && plan.upscaler_mib == whole && mib("1440") == whole && mib("1080") == whole);
	CHECK(Resolve(WithProfile(), s, {}, {}).upscaler_mib == UpscalerMiB(UpscalerKind::Fsr3, 1080, 1440, true) && whole != UpscalerMiB(UpscalerKind::Fsr3, 1080, 1440, true));
}

// Who can make 1080 lines: Kyty's upscalers, the game told of such a screen, both, or nobody.
PICTURE_TEST(OptionsAnOutputByWhoMakesIt) {
	const auto why = [](std::vector<int> kytys, std::vector<int> games, UpscalerKind up, int render_h) {
		auto c         = WithProfile();
		c.outputs_kyty = std::move(kytys);
		c.outputs_game = std::move(games);
		return Why(c, {.render_h = render_h, .upscaler = up}, RowKey::Output, "1080");
	};
	for (const int render_h: {720, 1080}) {
		CHECK(why({1440, 1080}, {}, UpscalerKind::Hlx, render_h) == "ok" && why({1440, 1080}, {}, UpscalerKind::Game, render_h) == "not_with:upscaler=game");
		CHECK(why({}, {1080}, UpscalerKind::Hlx, render_h) == "needs:upscaler=game" && why({}, {1080}, UpscalerKind::Game, render_h) == "ok");
		CHECK(why({1080}, {1080}, UpscalerKind::Hlx, render_h) == "ok" && why({1080}, {1080}, UpscalerKind::Game, render_h) == "ok");
		CHECK(why({1440}, {}, UpscalerKind::Hlx, render_h) == "no_hook" && why({}, {}, UpscalerKind::Game, render_h) == "no_hook");
	}
	CHECK(why({1080}, {}, UpscalerKind::Hlx, 1440) == "below_render");
	CHECK(Why(WithProfile(), {.render_h = 1440, .render_follows = true, .upscaler = UpscalerKind::Hlx}, RowKey::Output, "1080") == "ok"); // (it renders less then)
	CHECK(why({1080}, {1080}, UpscalerKind::Game, 1440) == "ok"); // (the game's own business)
}

// ---- QSSR ----
namespace {
using Picture::Upscale::Qssr::Copy;
using Picture::Upscale::Qssr::CopyFacts;
using RenderResolution::Kind;

TitleCaps WithQssr() { // at the last pass of a game with a TAA, from 1440 lines, with 1000 MiB to spare
	auto c               = WithProfile();
	c.in_frame_on        = true;
	c.in_frame_last_pass = 36; // 11_11_10_FLOAT
	return c;
}
struct Qssr {
	TitleCaps     caps = WithQssr();
	ImageSettings want {.render = {Kind::Fixed, 1440}, .render_h = 1440};
	DisplayState  disp {.hdr = true};
	MemBudget     mem {.budget_mib = 1000, .now = {1440, 2160}, .staged = {1440, 2160}};
	[[nodiscard]] OptionState Is() const { return Resolve(caps, want, disp, mem).Row(RowKey::Upscaler).options.at(static_cast<size_t>(UpscalerKind::Qssr)); }
	[[nodiscard]] std::string Says() const {
		const auto o = Is();
		return o.ok ? "ok" : ReasonText(o.reason);
	}
};
} // namespace

PICTURE_TEST(OptionsQssrGreyedWithItsReason) {
	const Qssr whole;
	CHECK(whole.Says() == "ok" && !whole.Is().hidden && whole.Is().when == When::Apply);
	auto off = whole;
	off.caps.in_frame_on = false;
	CHECK(off.Is().hidden && !off.Is().ok);
	const auto with_copy = [&](const CopyFacts& facts) {
		auto q               = whole;
		q.caps.in_frame_copy = AgainstCopy(facts, "2026-01-01T00:00:00Z");
		return q.Says();
	};
	CHECK(with_copy({.copy = Copy::Ready}) == "ok" && with_copy({.copy = Copy::None}) == "Needs a game with QSSR in your library");
	CHECK(with_copy({.copy = Copy::UnknownBuild, .detail = "15.x build 9: a"}) == "This QSSR version (15.x build 9: a) is not known to this version of Kyty yet");
	CHECK(with_copy({.copy = Copy::Refused}) == "Its file did not pass Kyty's check");
	CHECK(with_copy({.copy = Copy::Refused, .detail = "start: it lacks a: b"}) == "Its file did not pass Kyty's check: start: it lacks a: b");
	auto untested = whole;
	untested.caps.in_frame_untested = "15.2.0.0 build 9";
	CHECK(whole.Is().note.empty() && untested.Is().ok && ReasonText(untested.Is().note) == "Not tested with Kyty: version 15.2.0.0 build 9");
	untested.want.upscaler = UpscalerKind::Qssr, untested.want.picked = true;
	CHECK(ReasonText(untested.Is().note) == "Not tested with Kyty: version 15.2.0.0 build 9"); // (rather than that Kyty picked it)
	untested.caps.in_frame_copy = {Because::QssrRefused};
	CHECK(!untested.Is().ok && untested.Is().note.empty());
	CHECK(with_copy({.copy = Copy::Damaged}) == "This QSSR file is not the original one: it was changed or is damaged");
	CHECK(with_copy({.copy = Copy::Encrypted}) == "This QSSR file is still encrypted. It has to come from a decrypted dump");
	CHECK(with_copy({.copy = Copy::Unchecked, .detail = "no place left"}) == "Kyty could not check its file: no place left. It tries again when a game starts");
	CHECK(with_copy({.copy = Copy::Unchecked}) == "Its file is not checked yet. Kyty does that when a game starts and enough memory is free");
	CHECK(with_copy({.copy = Copy::Ready, .in_game = true}) == "This game has QSSR in its own menu");
	CHECK(with_copy({.copy = Copy::Ready, .bad_end = "2025-12-31T00:00:00Z"}) == "The last run with it did not end cleanly");
	CHECK(with_copy({.copy = Copy::Ready, .bad_end = "2026-01-01T00:00:00Z"}) == "ok"); // (KYTY_QSSR_AGAIN)
	for (const auto copy: {Copy::NotKnownYet, Copy::Unusable, Copy::BeingChecked, Copy::Unchecked, Copy::Refused, Copy::LookFailed}) CHECK(with_copy({.copy = copy}) != "ok" && !with_copy({.copy = copy}).empty());

	const auto with_place = [&](Because why, auto change) {
		auto q                = whole;
		q.caps.in_frame_place = {why};
		change(q);
		return q.Says();
	};
	const auto nothing = [](Qssr&) {};
	CHECK(with_place(Because::NotInPro, nothing) == "Doesn't work in PS5 Pro mode" && with_place(Because::NotHere, nothing) == "Not available for this game");
	CHECK(with_place(Because::NotHere, [](Qssr& q) { q.caps.pssr_path = true; }) == "Needs Upscaling mode: PS5 Pro");
	CHECK(with_place(Because::NotHere, [](Qssr& q) { q.caps.pssr_path = true, q.want.source = Source::Pssr; }) == "ok"); // (from the next start on)
	CHECK(with_place(Because::NeedsFixed, [](Qssr& q) { q.want.render = {}, q.want.render_h = 0; }) == "Needs Render resolution: Fixed");
	CHECK(with_place(Because::NeedsFixed, nothing) == "ok"); // (the row has one, for the next start)
	CHECK(with_place(Because::SizeRefused, [](Qssr& q) { q.want.render_h = 2160; }) == "Lower Render resolution first");
	{ // where the size is set in play: one that is only staged has to be applied first; one that is in use is no reason, and the next start makes its own of it
		auto q                = whole;
		q.caps.in_frame_place = {Because::NeedsFixed};
		q.caps.backend_live   = true;
		q.caps.render_now_h   = 1440;
		q.want.render = {RenderResolution::Kind::Fixed, 720}, q.want.render_h = 720;
		CHECK(q.Says() == "Lower Render resolution first");
		q.caps.render_now_h = 720;
		CHECK(q.Says() == "ok" && q.Is().when == When::NextStart);
	}
	auto sdr = whole;
	sdr.disp.hdr = false;
	CHECK(sdr.Says() == "Needs HDR: Decky, Settings");
	sdr.caps.in_frame_last_pass = 0; // (PSSR takes both)
	CHECK(sdr.Says() == "ok");
	auto tiny = whole;
	tiny.want.render_h = 360;
	CHECK(tiny.Says() == "The picture is smaller than it can use" && tiny.Is().unusable.empty());
}
// No room: off beforehand, with what is missing and with the size that would do. That passes, so a choice of it stays in the file.
PICTURE_TEST(OptionsQssrNeedsRoom) {
	Qssr       q;
	const int  images = LastPassImagesMiB(1440, 2160, 36), need = UpscalerNeedMiB(UpscalerKind::Qssr, 1440, 2160, true) + images;
	CHECK(images == 62 && need == 196 + 62 && LastPassImagesMiB(1440, 2160, 71) == 94); // (a scene of 16_16_16_16_FLOAT has twice the bytes; tiles of 64 KiB)
	q.mem.budget_mib = need;
	CHECK(q.Says() == "ok");
	q.mem.budget_mib = need - 40;
	const auto o     = q.Is();
	CHECK(!o.ok && o.unusable.empty() && ReasonText(o.reason) == "There is no room for it beside this game: about 40 MB short");
	auto larger                    = q;
	larger.caps.in_frame_last_pass = 71;
	CHECK(ReasonText(larger.Is().reason) == "There is no room for it beside this game: about 72 MB short");
	q.caps.output_apply = true;
	const auto smaller  = q.Is();
	CHECK(smaller.memory.size() == 1 && ReasonText(smaller.memory[0]) == "Fits with Upscale to 1440p");
	q.mem.upscaler = UpscalerKind::Qssr; // (it runs: it has its memory)
	CHECK(q.Says() == "ok");
	q.mem.upscaler            = UpscalerKind::Game;
	q.caps.in_frame_last_pass = 0; // (no images of Kyty's beside a game's PSSR)
	CHECK(q.Says() == "ok");
}
PICTURE_TEST(OptionsKytysPick) {
	auto c           = WithQssr();
	c.pssr_path      = true;
	c.pssr_runs      = true;
	c.picks_upscaler = true;
	ImageSettings s {.upscaler = UpscalerKind::Fsr3, .picked = true, .source = Source::Pssr};
	CHECK(ReasonText(Option(c, s, RowKey::Upscaler, "fsr3").note) == "Kyty's pick, as long as you choose none");
	s.picked = false;
	CHECK(Option(c, s, RowKey::Upscaler, "fsr3").note.empty());
	// PS5 Pro can be chosen without an upscaler, for Kyty picks one then.
	ImageSettings none;
	CHECK(Option(c, none, RowKey::Source, "pssr").ok);
	c.picks_upscaler = false;
	CHECK(!Option(c, none, RowKey::Source, "pssr").ok);
}
