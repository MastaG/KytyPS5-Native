// What the menu's rows say of the memory there is (control/optionRoom.h): that an upscaler or frame generation will wait, and what would make room now. Nothing is off
// for it. The words are the catalog's.
#include "picture/check.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/control/optionRoom.h"
#include "graphics/picture/control/planFile.h"

namespace {
using namespace Picture::Control;
namespace RR = RenderResolution;
using Codes = std::vector<std::string>;

const OptionState& O(const Plan& p, RowKey k, const char* value) {
	const int i = OptionIndex(k, value);
	CHECK(i >= 0);
	return p.Row(k).options[static_cast<size_t>(i)];
}
const OptionState& Up(const Plan& p, UpscalerKind u) { return p.Row(RowKey::Upscaler).options[static_cast<size_t>(u)]; }
MemBudget          Room(int budget, Sizes now = {}) { return {.budget_mib = budget, .now = now, .staged = now}; }
TitleCaps          Of(Backend backend) {
	TitleCaps c;
	c.backend = backend;
	c.profile = c.fg_guides = true;
	c.backend_live   = backend != Backend::Mode && backend != Backend::Tier;
	c.outputs_kyty   = {1800, 1440};
	c.render_heights = {2160, 1800, 1440, 1080};
	c.framegen_mib   = {0, 500, 520, 400, 420};
	return c;
}
RR::Choice Fixed(int height) { return {RR::Kind::Fixed, height}; }
} // namespace

PICTURE_TEST(OptionRoomWords) {
	CHECK(ReasonText("memory_waits:+430") == "430 MB short: starts when there is room");
	CHECK(ReasonText("memory_size:+177") == "177 MB short at this size: starts when there is room");
	CHECK(ReasonText("memory_fits:output=1440") == "Fits with Upscale to 1440p");
	CHECK(ReasonText("memory_fits:output=1440,render=1080") == "Fits with Upscale to 1440p and Render resolution 1080p");
	CHECK(ReasonText("memory_instead:upscaler=fsr3") == "Until then FSR 3.1.6 (Kyty) is off too");
	for (const auto& d: Picture::Upscale::kUpscalers) { // (by its name, whether it is in the row or not)
		CHECK(ReasonText(std::string("memory_instead:upscaler=") + d.key) == std::string("Until then ") + UpscalerName(d.kind) + " is off too");
	}
	CHECK(ReasonText("needs:output=game") == "Needs Upscale to: 4K" && ReasonText("needs:nothing=game") == "needs:nothing=game");
}

// The size of the next start is known where its row fixes it. (FSR 3.1 from 1440 lines: 444 to 4K, 334 to 1440; HLX FSR 4 600 and 477, from 1080 to 4K 571, to 1440 449;
// HLX DLSS 813, 545, 775, 507.)
PICTURE_TEST(OptionRoomNamesTheWayOut) {
	const TitleCaps mode = Of(Backend::Mode);
	ImageSettings   s {.render = Fixed(1440), .render_h = 1440};
	const auto      says = [&](const TitleCaps& c, int budget, UpscalerKind up) {
        const auto o = Up(Resolve(c, s, {}, Room(budget)), up); // (a start now would be for the largest: 677 for HLX FSR 4, 907 for DLSS, 706 for FSR 3.1)
        CHECK(o.ok && o.reason.empty() && o.when == When::Apply);
        return o.memory;
	};
	CHECK(says(mode, 677, UpscalerKind::Hlx).empty());
	CHECK(says(mode, 676, UpscalerKind::Hlx) == Codes({"memory_waits:+1", "memory_fits:render=1440"})); // (1440 is chosen, and in effect from the next start on)
	CHECK(says(mode, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87", "memory_fits:output=1440"}));  // (the output before the render size, which would do too)
	CHECK(says(mode, 460, UpscalerKind::Hlx) == Codes({"memory_waits:+217", "memory_fits:output=1440,render=1080"}));
	CHECK(says(mode, 448, UpscalerKind::Hlx) == Codes({"memory_waits:+229"})); // no size on offer
	s.output = 1440; // he has chosen both before: they are the way
	CHECK(says(mode, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87", "memory_fits:output=1440,render=1440"}));
	s.output = 0;

	// What cannot be known is left out: the row does not fix the size, the title renders at a size of its own from start to start, the picture is a pass's or a packet's.
	s.render = {}, s.render_h = 0;
	CHECK(says(mode, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87", "memory_fits:render=1080"})); // (one that he would fix)
	auto no_sizes = mode;
	no_sizes.render_heights.clear();
	CHECK(says(no_sizes, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87"}));
	s.render = Fixed(1440), s.render_h = 1440;
	CHECK(says(Of(Backend::Live), 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87"}));
	auto pass          = mode;
	pass.pass_output_h = 1440;
	CHECK(says(pass, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87"}));
	auto packets      = mode;
	packets.pssr_path = true;
	s.source          = Source::Pssr;
	CHECK(says(packets, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87"}));
	s.source = Source::Standard;

	// Nor what is not on offer: a row of the settings file, a backend for another version, memory that is not sized to the job.
	s.env_set = 1u << static_cast<unsigned>(RowKey::Output);
	CHECK(says(mode, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87", "memory_fits:render=1080"}));
	s.env_set |= 1u << static_cast<unsigned>(RowKey::Render);
	CHECK(says(mode, 590, UpscalerKind::Hlx) == Codes({"memory_waits:+87"}));
	s.env_set                  = 0;
	auto other                 = no_sizes;
	other.backend_unavailable  = true;
	other.render_heights       = mode.render_heights;
	CHECK(says(other, 460, UpscalerKind::Hlx) == Codes({"memory_waits:+217"}));
	auto largest = Room(590); // KYTY_UPSCALER_FIT=0
	largest.fit  = false;
	CHECK(Up(Resolve(mode, s, {}, largest), UpscalerKind::Hlx).memory == Codes({"memory_waits:+87"}));

	const MemBudget unknown;
	CHECK(Up(Resolve(mode, s, {}, unknown), UpscalerKind::HlxDlss).memory.empty());
}

// A table of sizes that is mapped takes effect with the upscaler: whichever of the two rows he goes to first.
PICTURE_TEST(OptionRoomJudgesTheStagedRowsTogether) {
	TitleCaps c     = Of(Backend::Table);
	auto      room  = Room(620);
	room.render_counts = true;
	ImageSettings s {.upscaler = UpscalerKind::Hlx};
	CHECK(Up(Resolve(c, s, {}, room), UpscalerKind::Hlx).memory == Codes({"memory_waits:+57", "memory_fits:render=1440"}));
	s.render = Fixed(1440), s.render_h = 1440;
	room.staged.render_h = 1440;
	CHECK(Up(Resolve(c, s, {}, room), UpscalerKind::Hlx).memory.empty());
	CHECK(Up(Resolve(c, s, {}, room), UpscalerKind::HlxDlss).memory == Codes({"memory_waits:+193", "memory_fits:output=1440"})); // (from the next start on)

	// The one that he has now is stopped for another: he reads that it does not come back meanwhile.
	auto beside     = Room(700, {1440, 2160});
	beside.upscaler = UpscalerKind::Fsr3;
	CHECK(Up(Resolve(c, s, {}, beside), UpscalerKind::HlxDlss).memory == Codes({"memory_waits:+113", "memory_fits:output=1440", "memory_instead:upscaler=fsr3"}));
	beside.budget_mib = 10;
	CHECK(Up(Resolve(c, s, {}, beside), UpscalerKind::Fsr3).memory.empty()); // (what runs has its memory)
	beside.staged.render_h = 1080;
	CHECK(Up(Resolve(c, s, {}, beside), UpscalerKind::Fsr3).memory.empty()); // (a smaller one needs no more)
	beside.staged.render_h = 2160;
	CHECK(Up(Resolve(c, s, {}, beside), UpscalerKind::Fsr3).memory == Codes({"memory_waits:+696"})); // (706: it starts again for this size)
}

// An engine that takes the output itself: a larger size can be stepped to, and the row says that the upscaler will wait there.
PICTURE_TEST(OptionRoomOfASizeThatIsLive) {
	TitleCaps c = Of(Backend::Bounds);
	c.output_live = c.output_caps_render = true;
	c.outputs_kyty = {1440};
	auto room      = Room(500, {2160, 1440});
	room.upscaler  = UpscalerKind::Hlx;
	ImageSettings s {.render_h = 2160, .upscaler = UpscalerKind::Hlx, .output = 1440};
	Plan          p = Resolve(c, s, {}, room);
	CHECK(O(p, RowKey::Output, "").ok && O(p, RowKey::Output, "").memory == Codes({"memory_size:+177", "memory_fits:output=1440"}));
	CHECK(O(p, RowKey::Output, "1440").ok && O(p, RowKey::Output, "1440").memory.empty() && p.Row(RowKey::Output).when == When::Live);
	CHECK(Up(p, UpscalerKind::Hlx).memory.empty());
	s.output = 0; // he has stepped to it
	p        = Resolve(c, s, {}, room);
	CHECK(O(p, RowKey::Output, "").memory == Codes({"memory_size:+177", "memory_fits:output=1440"}));
	CHECK(Up(p, UpscalerKind::Hlx).memory == Codes({"memory_waits:+177", "memory_fits:output=1440"}));
	room.upscaler = UpscalerKind::Game; // and it waits
	CHECK(Up(Resolve(c, s, {}, room), UpscalerKind::Hlx).memory == Codes({"memory_waits:+177", "memory_fits:output=1440"}));
	s.output = 1440;
	CHECK(Up(Resolve(c, s, {}, room), UpscalerKind::Hlx).memory.empty());
	s.upscaler = UpscalerKind::Game; // no upscaler, no word
	CHECK(O(Resolve(c, s, {}, Room(100)), RowKey::Output, "").memory.empty());
}

// Where the game's render size makes the upscaler take the whole output, that is what it is short for.
PICTURE_TEST(OptionRoomOfAKeptOutput) {
	TitleCaps c        = Of(Backend::None);
	c.output_apply     = true;
	auto          room = Room(500, {2160, 1440});
	ImageSettings s {.render_h = 2160, .upscaler = UpscalerKind::Hlx, .output = 1440};
	CHECK(Up(Resolve(c, s, {}, room), UpscalerKind::Hlx).memory.empty());
	room             = Room(500, {2160, 2160});
	room.kept_output = 1440;
	CHECK(Up(Resolve(c, s, {}, room), UpscalerKind::Hlx).memory == Codes({"memory_waits:+177"})); // (and no size of that row makes room)
}

// Frame generation runs beside the upscaler chosen; beside the game's own as long as that one waits.
PICTURE_TEST(OptionRoomOfFrameGen) {
	TitleCaps     c = Of(Backend::Table);
	ImageSettings s {.render = Fixed(1440), .render_h = 1440};
	auto          room = Room(900, {1440, 2160});
	room.own_mib       = 100;
	const auto says    = [&](const char* mode) {
        const auto o = O(Resolve(c, s, {}, room), RowKey::FrameGen, mode);
        CHECK(o.ok && o.when == When::Apply);
        return o.memory;
	};
	CHECK(says("fsr3").empty() && says("off").empty());
	s.upscaler = UpscalerKind::Fsr3;
	CHECK(says("fsr3") == Codes({"memory_waits:+44", "memory_fits:output=1440"}) && says("fsr3_dynamic") == Codes({"memory_waits:+64", "memory_fits:output=1440"})); // (444 + 500)
	room.framegen = s.framegen = FrameGenMode::Fsr3;
	CHECK(says("fsr3").size() == 2); // (it runs, and will not beside the upscaler that is to be applied)
	room.upscaler = UpscalerKind::Fsr3;
	CHECK(says("fsr3").empty() && says("fsr3_dynamic").size() == 2);
	room = Room(560, {1440, 2160}), room.own_mib = 100;
	s.upscaler = UpscalerKind::HlxDlss; // it waits: 813
	CHECK(says("fsr3") == Codes({"memory_waits:+40"})); // (560 - 100: no size of the upscaler's would make room)
	room.budget_mib = 600;
	CHECK(says("fsr3").empty());
	room.budget_mib = 560;
	c.profile_untested = true;
	CHECK(says("fsr3") == Codes({"memory_waits:+40"}) && O(Resolve(c, s, {}, room), RowKey::FrameGen, "fsr3").note == "untested"); // (he reads both)

	// Where an upscaler comes only with the next start it is this start's that frame generation runs beside, and of the other nobody says anything.
	TitleCaps only;
	only.pssr_path  = true;
	only.framegen_mib = c.framegen_mib;
	only.files_there.fill(true);
	s = {.upscaler = UpscalerKind::HlxDlss};
	CHECK(Up(Resolve(only, s, {}, Room(450)), UpscalerKind::HlxDlss).memory.empty() && O(Resolve(only, s, {}, Room(450)), RowKey::FrameGen, "mako").memory.empty());

	// The plan file is read when the game is gone: nothing in it is said for memory.
	CHECK(PlanJson(Resolve(c, s, {}, {}), c, s, {}, 0).find("memory_") == std::string::npos);
}

// Whatever the title, the rows and the memory: the memory turns nothing off and puts nothing off to the next start; what is said to wait is short of just that much; and who
// does what the text says has room, while no larger output does.
PICTURE_TEST(OptionRoomWhateverThereIs) {
	std::mt19937 random(6);
	const auto   any = [&](auto... of) {
        const std::array<std::common_type_t<decltype(of)...>, sizeof...(of)> all {of...};
        return all[random() % all.size()];
	};
	int waits = 0, ways = 0, both = 0;
	for (int i = 0; i < 20000; i++) {
		TitleCaps c      = Of(any(Backend::None, Backend::Live, Backend::Table, Backend::Step, Backend::Mode, Backend::Bounds, Backend::Tier));
		c.preset_rows    = c.backend == Backend::None && any(true, false);
		c.output_live = c.output_caps_render = c.backend == Backend::Bounds && any(true, false);
		c.output_apply = !c.output_live && any(true, false);
		c.outputs_kyty   = any(std::vector<int> {}, std::vector<int> {1440}, std::vector<int> {1800, 1440});
		c.render_heights = any(std::vector<int> {2160, 1440, 1080}, std::vector<int> {1440}, std::vector<int> {2160, 1800, 1656, 1440, 1296, 1080, 720});
		c.pass_output_h  = c.backend == Backend::Mode && any(true, false) ? 1440 : 0;
		MemBudget b      = Room(static_cast<int>(random() % 1000), {any(2160, 1440, 1080), any(2160, 2160, 1440)});
		b.fit            = any(true, false);
		b.own_mib        = any(0, 200);
		b.render_counts  = c.backend == Backend::Table;
		if (random() % 3 == 0) b.upscaler = static_cast<UpscalerKind>(1 + random() % (static_cast<unsigned>(UpscalerKind::Count) - 1));
		ImageSettings s;
		s.output = any(0, 0, 1440, 1800);
		if (random() % 2 == 0) s.render = Fixed(any(2160, 1440, 1080)), s.render_h = s.render.value;
		if (b.render_counts && c.backend_live && s.render_h > 0) b.staged.render_h = s.render_h;
		if (random() % 8 == 0) s.env_set = 1u << static_cast<unsigned>(any(RowKey::Output, RowKey::Render, RowKey::HlxBackend));
		s.upscaler      = any(UpscalerKind::Game, UpscalerKind::Fsr3, UpscalerKind::Hlx, UpscalerKind::HlxFull, UpscalerKind::HlxDlss); // (QSSR is off without room: OptionsQssrNeedsRoom)
		s.framegen      = static_cast<FrameGenMode>(random() % 5);
		const Plan p = Resolve(c, s, {}, b), without = Resolve(c, s, {}, {});
		for (size_t k = 0; k < p.rows.size(); k++) {
			for (size_t o = 0; o < p.rows[k].options.size(); o++) {
				const auto &with = p.rows[k].options[o], &none = without.rows[k].options[o];
				CHECK(with.ok == none.ok && with.reason == none.reason && with.when == none.when && none.memory.empty() && (with.ok || with.memory.empty()));
				for (const auto& code: with.memory) CHECK(ReasonText(code) != code && ReasonText(code).find('{') == std::string::npos);
			}
		}
		for (int u = 1; u < static_cast<int>(Picture::Upscale::kInTheRow); u++) {
			const auto  up   = static_cast<UpscalerKind>(u);
			if (Picture::Upscale::Of(up).server == Picture::Upscale::Server::InFrame) continue; // (off without room: imageOptionsTests.cpp)
			const auto& said = Up(p, up).memory;
			const auto  need = [&](Sizes at) { return UpscalerNeedMiB(up, at.render_h, at.output_h, b.fit); };
			Sizes       at   = b.staged;
			if (c.OutputInPlay()) at.output_h = s.output != 0 ? s.output : 2160;
			const int short_by = need(at) - b.budget_mib;
			if (short_by <= 0 || (up == b.upscaler && need(at) <= need(b.now))) {
				CHECK(said.empty());
				continue;
			}
			waits++;
			CHECK(!said.empty() && said[0] == "memory_waits:+" + std::to_string(short_by));
			CHECK((said.back() == std::string("memory_instead:upscaler=") + UpscalerKey(b.upscaler)) == (b.upscaler != UpscalerKind::Game && b.upscaler != up));
			if (said.size() < 2 || !said[1].starts_with("memory_fits:")) continue;
			ways++;
			const auto value = [&](const char* row) {
				const auto found = said[1].find(std::string(row) + "=");
				return found == std::string::npos ? 0 : std::atoi(said[1].c_str() + found + std::strlen(row) + 1);
			};
			const int output = value("output"), render_h = value("render");
			both += output != 0 && render_h != 0 ? 1 : 0;
			const auto fits = [&](int out) { // in this start where both take effect in it, else at the sizes of the next one
				const bool now = (out == 0 || c.OutputInPlay()) && (render_h == 0 || (b.render_counts && c.backend_live));
				Sizes      with = now ? at : Sizes {s.render_h, s.output != 0 ? s.output : 2160};
				if (out != 0) with.output_h = out;
				if (render_h != 0) with.render_h = render_h;
				CHECK(with.render_h > 0);
				if (!now && with.output_h < with.render_h) with.output_h = 2160;
				return need(with) <= b.budget_mib;
			};
			CHECK(fits(output));
			CHECK(output == 0 || TakesOutput(c, output, render_h != 0 ? render_h : c.OutputInPlay() ? at.render_h : s.render_h));
			CHECK(render_h == 0 || render_h == s.render_h || std::find(c.render_heights.begin(), c.render_heights.end(), render_h) != c.render_heights.end());
			for (const int larger: c.outputs_kyty) CHECK(render_h != 0 || larger <= output || (s.output != 0 && larger > s.output) || !fits(larger) || !TakesOutput(c, larger, c.OutputInPlay() ? at.render_h : s.render_h));
		}
	}
	CHECK(waits > 5000 && ways > 1000 && both > 50);
}
