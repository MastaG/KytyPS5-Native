// What the menu's rows say of the memory there is (control/optionRoom.h): what makes room, what waits, what is for the next start. The words are the catalog's.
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

const OptionState& O(const Plan& p, RowKey k, const char* value) {
	const int i = OptionIndex(k, value);
	CHECK(i >= 0);
	return p.Row(k).options[static_cast<size_t>(i)];
}
bool        Ok(const Plan& p, RowKey k, const char* value) { return O(p, k, value).ok; }
std::string Why(const Plan& p, RowKey k, const char* value) { return O(p, k, value).reason; }
const OptionState& Up(const Plan& p, UpscalerKind u) { return p.Row(RowKey::Upscaler).options[static_cast<size_t>(u)]; }
// With this much memory, and a start now that has the rows' render size, at 4K.
Plan R(const TitleCaps& c, const ImageSettings& s, int budget) {
	return Resolve(c, s, {}, {.budget_mib = budget, .render_h = s.render_h > 0 ? s.render_h : 2160, .fit = s.fit});
}
TitleCaps Live() { // a title whose render size changes during play; what this start has fixed stays fixed
	TitleCaps c;
	c.backend      = Backend::Live;
	c.profile = c.fg_guides = c.backend_live = true;
	c.outputs_kyty = {1800, 1440};
	return c;
}
TitleCaps Modes() { // one whose render size is written at the start
	TitleCaps c;
	c.backend        = Backend::Mode;
	c.profile        = true;
	c.render_heights = {2160, 1440, 1080};
	return c;
}
TitleCaps Mapped() { // a title whose table of render sizes is mapped, played with its own upscaler: the row works during play
	TitleCaps c;
	c.title_id = "PPSA26344";
	c.backend  = Backend::Table;
	c.profile = c.fg_guides = c.backend_live = true;
	c.outputs_kyty   = {1440};
	c.render_heights = {2160, 1800, 1440, 1080};
	c.framegen_mib   = {0, 500, 520, 400, 420};
	return c;
}
} // namespace

PICTURE_TEST(OptionRoomWords) {
	CHECK(ReasonText("memory_fits:+340@2160:output=1440") == "340 MB short at 2160p. Fits with Upscale to 1440p");
	CHECK(ReasonText("memory_fits:+57@2160:render=1080") == "57 MB short at 2160p. Fits with Render resolution 1080p");
	CHECK(ReasonText("memory_fits:+206@1440:fit=1") == "206 MB short at 1440p. Fits with Upscaler memory fit: On");
	CHECK(ReasonText("memory_fits:+430@2160:fit=1,output=1440") == "430 MB short at 2160p. Fits with Upscaler memory fit: On and Upscale to 1440p");
	CHECK(ReasonText("memory_next:1440") == "Not enough memory right now. Starts with the next game start, at 1440p");
	CHECK(ReasonText("memory_waits:+472") == "472 MB short right now: it waits, and starts by itself once there is room");
	CHECK(ReasonText("needs:output=game") == "Works only with Upscale to: 4K" && ReasonText("needs:nothing=game") == "needs:nothing=game");
}
PICTURE_TEST(OptionRoomWays) {
	// A render size that this start has fixed, and "Upscale to" for the next one: whichever of the two rows the player goes to first, the upscaler can be chosen, is for the
	// next start, and he reads why.
	const TitleCaps c = Live();
	ImageSettings s;
	s.render_h = 1440;
	s.fit      = true;
	Plan p     = R(c, s, 500);
	CHECK(Up(p, UpscalerKind::Fsr3).ok && Up(p, UpscalerKind::Fsr3).when == When::Apply && Up(p, UpscalerKind::Fsr3).memory.empty()); // (444)
	CHECK(Up(p, UpscalerKind::Hlx).ok && Up(p, UpscalerKind::Hlx).when == When::NextStart && Up(p, UpscalerKind::Hlx).memory == "memory_fits:+100@2160:output=1440"); // (600, 477)
	CHECK(Why(p, RowKey::Upscaler, "hlx_dlss_e") == "memory:+313"); // (813, and 545 at 1440: no size on offer makes room)
	auto upscaler_first     = s;
	upscaler_first.upscaler = UpscalerKind::Hlx;
	CHECK(Ok(R(c, upscaler_first, 500), RowKey::Output, "1440"));
	auto size_first   = s;
	size_first.output = 1440;
	p                 = R(c, size_first, 500);
	CHECK(Up(p, UpscalerKind::Hlx).ok && Up(p, UpscalerKind::Hlx).when == When::NextStart && Up(p, UpscalerKind::Hlx).memory == "memory_next:1440");
	CHECK(Up(p, UpscalerKind::Fsr3).when == When::Apply); // (at 4K, until the next start)
	auto both     = size_first;
	both.upscaler = UpscalerKind::Hlx;
	p             = R(c, both, 500);
	CHECK(Up(p, UpscalerKind::Hlx).memory == "memory_next:1440" && Ok(p, RowKey::Output, "1440"));
	// Back at 4K the upscaler he has chosen says again what is missing.
	CHECK(Up(R(c, upscaler_first, 500), UpscalerKind::Hlx).memory == "memory_fits:+100@2160:output=1440");
	// A size that the settings file holds is not offered to him.
	auto pinned    = s;
	pinned.env_set = 1u << static_cast<unsigned>(RowKey::Output);
	CHECK(Why(R(c, pinned, 500), RowKey::Upscaler, "hlx_fsr4") == "memory:+100");

	// Without the row that sizes the memory to the job no size counts: that goes with it, or is enough.
	s.fit = false;
	p     = R(c, s, 500);
	CHECK(Up(p, UpscalerKind::Fsr3).memory == "memory_fits:+206@2160:fit=1" && Up(p, UpscalerKind::Fsr3).when == When::NextStart);
	CHECK(Up(p, UpscalerKind::Hlx).memory == "memory_fits:+177@2160:fit=1,output=1440");
	CHECK(Why(p, RowKey::Upscaler, "hlx_dlss_e") == "memory:+407");

	// A render size that is written at the start.
	TitleCaps     mode = Modes();
	ImageSettings d {.render_h = 2160, .fit = true};
	p = R(mode, d, 610);
	CHECK(Up(p, UpscalerKind::Hlx).memory == "memory_fits:+67@2160:render=1440" && Up(p, UpscalerKind::Hlx).when == When::NextStart);
	d.render = {RR::Kind::Fixed, 1440};
	CHECK(Resolve(mode, [&] { auto w = d; w.render_h = 1440; return w; }(), {}, {.budget_mib = 610, .fit = true}).Row(RowKey::Upscaler).options[2].memory == "memory_next:2160");
	mode.backend_unavailable = true; // (its rows are off)
	d.render                 = {};
	CHECK(Why(R(mode, d, 610), RowKey::Upscaler, "hlx_fsr4") == "memory:+67");

	// A mapped table: the size works at once, and goes first when both are applied. The upscaler alone is off, and is on as soon as the size is chosen beside it.
	const TitleCaps t    = Mapped();
	const MemBudget room = {.budget_mib = 620, .fit = true};
	ImageSettings   m {.fit = true};
	CHECK(Why(Resolve(t, m, {}, room), RowKey::Upscaler, "hlx_fsr4") == "memory_fits:+57@2160:render=1440");
	m.render   = {RR::Kind::Fixed, 1440};
	m.render_h = 1440;
	p          = Resolve(t, m, {}, room);
	CHECK(Up(p, UpscalerKind::Hlx).ok && Up(p, UpscalerKind::Hlx).when == When::Apply && Up(p, UpscalerKind::Hlx).memory.empty());
	auto running         = t; // with an upscaler of Kyty's the row is for the next start
	running.backend_live = false;
	auto beside          = room;
	beside.upscaler = m.upscaler = UpscalerKind::Fsr3;
	p                            = Resolve(running, m, {}, beside);
	CHECK(Up(p, UpscalerKind::Hlx).ok && Up(p, UpscalerKind::Hlx).when == When::NextStart && Up(p, UpscalerKind::Hlx).memory == "memory_next:2160");
	CHECK(Up(p, UpscalerKind::Fsr3).when == When::Apply && Up(p, UpscalerKind::Fsr3).memory.empty()); // (what runs has its memory, whatever is left)

	// An engine that takes the output itself: beside an upscaler of Kyty's the size works at once, and one that has no room is off, 4K too.
	TitleCaps live;
	live.backend     = Backend::Bounds;
	live.backend_live = live.profile = live.output_live = live.output_caps_render = true;
	live.outputs_kyty = {1440};
	live.output_now  = 2160;
	ImageSettings e {.render_h = 2160, .fit = true};
	const MemBudget small {.budget_mib = 500, .fit = true};
	CHECK(Up(Resolve(live, e, {}, small), UpscalerKind::Hlx).memory == "memory_fits:+177@2160:output=1440"); // (beside the game's own the engine is not told: next start)
	MemBudget at_1440 = small;
	at_1440.output_h = live.output_now = e.output = 1440;
	at_1440.upscaler = e.upscaler      = UpscalerKind::Hlx;
	p                                  = Resolve(live, e, {}, at_1440);
	CHECK(Why(p, RowKey::Output, "") == "memory:+177" && Ok(p, RowKey::Output, "1440") && p.Row(RowKey::Output).when == When::Live);
	e.output = 0;
	at_1440.output_h = live.output_now = 2160;
	at_1440.upscaler = e.upscaler      = UpscalerKind::Fsr3;
	CHECK(Why(Resolve(live, e, {}, at_1440), RowKey::Upscaler, "hlx_fsr4") == "memory_fits:+177@2160:output=1440"); // (the size first, then it fits)

	// Frame generation can be chosen, and says before that it will wait: beside the upscaler chosen, or beside the one that runs while that is for the next start.
	ImageSettings f {.render = {RR::Kind::Fixed, 1440}, .render_h = 1440, .fit = true};
	const auto    waits = [&](const TitleCaps& caps, const ImageSettings& want, const MemBudget& mem, const char* mode_key) {
        const auto o = O(Resolve(caps, want, {}, mem), RowKey::FrameGen, mode_key);
        CHECK(o.ok && o.when == When::Apply);
        return o.memory;
	};
	MemBudget b {.budget_mib = 900, .own_mib = 100, .render_h = 1440, .fit = true};
	CHECK(waits(t, f, b, "fsr3").empty() && waits(t, f, b, "off").empty());
	f.upscaler = UpscalerKind::Fsr3;
	CHECK(waits(t, f, b, "fsr3") == "memory_waits:+44" && waits(t, f, b, "fsr3_dynamic") == "memory_waits:+64"); // (444 + 500)
	b.framegen = f.framegen = FrameGenMode::Fsr3;
	CHECK(waits(t, f, b, "fsr3") == "memory_waits:+44"); // (it runs, and will not beside the upscaler that is to be applied)
	b.upscaler = UpscalerKind::Fsr3;
	CHECK(waits(t, f, b, "fsr3").empty() && waits(t, f, b, "fsr3_dynamic") == "memory_waits:+64");
	auto after = running;
	b.budget_mib = 560, b.framegen = f.framegen = FrameGenMode::Off, b.upscaler = UpscalerKind::Game;
	b.render_h = 2160, f.upscaler = UpscalerKind::Hlx;
	p = Resolve(after, f, {}, b);
	CHECK(Why(p, RowKey::Upscaler, "hlx_fsr4") == "" && Up(p, UpscalerKind::Hlx).memory == "memory_fits:+40@2160:output=1440" && waits(after, f, b, "fsr3") == "memory_waits:+40"); // (560 - 100)
	after.profile_untested = true;
	const auto o = O(Resolve(after, f, {}, b), RowKey::FrameGen, "fsr3");
	CHECK(o.memory == "memory_waits:+40" && o.note == "untested"); // (he reads both)

	// The plan file is read when the game is gone: it is judged by no memory, and nothing in it is off or said for that.
	CHECK(PlanJson(Resolve(t, f, {}, {}), t, f, {}, 0).find("\"memory") == PlanJson(Resolve(t, f, {}, {}), t, f, {}, 0).rfind("\"memory"));
}
// Whatever the title, the rows and the memory: what can be applied fits now; who does what a text says can choose the upscaler; and one that is off with nothing but the
// missing memory fits with no size on offer.
PICTURE_TEST(OptionRoomWhateverThereIs) {
	std::mt19937 random(6);
	const auto   any = [&](auto... of) {
        const std::array<std::common_type_t<decltype(of)...>, sizeof...(of)> all {of...};
        return all[random() % all.size()];
	};
	int seen[4] {};
	for (int i = 0; i < 20000; i++) {
		TitleCaps c;
		c.profile        = true;
		c.backend        = any(Backend::None, Backend::Live, Backend::Table, Backend::Step, Backend::Mode, Backend::Bounds, Backend::Tier);
		c.preset_rows    = c.backend == Backend::None && any(true, false);
		c.output_live = c.output_caps_render = c.backend == Backend::Bounds && any(true, false);
		c.outputs_kyty   = any(std::vector<int> {}, std::vector<int> {1440}, std::vector<int> {1800, 1440});
		c.render_heights = any(std::vector<int> {2160, 1440, 1080}, std::vector<int> {1440}, std::vector<int> {2160, 1800, 1656, 1440, 1296, 1080, 720});
		c.pass_output_h  = c.backend == Backend::Mode && any(true, false) ? 1440 : 0;
		MemBudget b {.budget_mib = static_cast<int>(random() % 1000), .own_mib = any(0, 200), .render_h = any(2160, 1440, 1080), .output_h = any(2160, 2160, 1440), .fit = any(true, false)};
		if (random() % 3 == 0) b.upscaler = static_cast<UpscalerKind>(1 + random() % 4);
		c.backend_live = c.backend == Backend::Live || c.backend == Backend::Step || c.backend == Backend::Bounds || (c.backend == Backend::Table && b.upscaler == UpscalerKind::Game && b.output_h == 2160);
		ImageSettings s {.fit = any(true, false)};
		s.output = any(0, 0, 1440, 1800);
		if (random() % 2 == 0) s.render = {RR::Kind::Fixed, any(2160, 1440, 1080)}, s.render_h = s.render.value;
		if (random() % 8 == 0) s.env_set = 1u << static_cast<unsigned>(any(RowKey::Output, RowKey::Render, RowKey::Fit));
		s.upscaler = b.upscaler;
		const Plan p = Resolve(c, s, {}, b);
		for (int u = 1; u < static_cast<int>(UpscalerKind::Count); u++) {
			const auto  up = static_cast<UpscalerKind>(u);
			const auto& o  = Up(p, up);
			const auto  need = [&](int render_h, int output_h, bool fit) { return UpscalerNeedMiB(up, render_h, output_h, fit); };
			if (up == b.upscaler) {
				CHECK(o.ok && o.when == When::Apply && o.memory.empty());
				continue;
			}
			const bool together = c.backend == Backend::Table && c.backend_live && s.render.kind == RR::Kind::Fixed; // (applied with it, and first)
			const bool fits     = need(together ? s.render_h : b.render_h, b.output_h, b.fit) <= b.budget_mib;
			CHECK((o.ok && o.when == When::Apply) == fits && (!fits || o.memory.empty()));
			if (fits) continue;
			const std::string code = o.ok ? o.memory : o.reason;
			CHECK(ReasonText(code) != code && ReasonText(code).find('{') == std::string::npos);
			if (code.starts_with("memory_next:")) {
				seen[0]++;
				CHECK(o.when == When::NextStart);
				continue;
			}
			const auto with = [&](int output, int render_h, bool fit) { // what the option says once these rows are chosen
				auto then = s;
				if (output > 0) then.output = output;
				if (render_h > 0) then.render = {RR::Kind::Fixed, render_h}, then.render_h = render_h;
				then.fit = then.fit || fit;
				auto now = b;
				if (output > 0 && c.output_live && b.upscaler != UpscalerKind::Game) now.output_h = output; // (the engine writes it meanwhile)
				return Up(Resolve(c, then, {}, now), up);
			};
			const auto chosen = [](const OptionState& a) { return a.ok && !a.memory.starts_with("memory_fits:"); };
			if (code.starts_with("memory_fits:")) {
				seen[1]++;
				seen[2] += o.ok ? 0 : 1;
				const auto value = [&code](const char* row) {
					const auto at = code.find(std::string(row) + "=");
					return at == std::string::npos ? 0 : std::atoi(code.c_str() + at + std::strlen(row) + 1);
				};
				const int output = value("output"), render_h = value("render");
				CHECK(output == 0 || TakesOutput(c, output, s.render_h));
				CHECK(render_h == 0 || std::find(c.render_heights.begin(), c.render_heights.end(), render_h) != c.render_heights.end());
				const auto followed = with(output, render_h, value("fit") != 0);
				CHECK(chosen(followed) && (o.ok || followed.when == When::Apply)); // (one that was off can be applied then)
				continue;
			}
			seen[3]++;
			CHECK(!o.ok && code.starts_with("memory:+"));
			const auto pinned = [&](RowKey k) { return (s.env_set & (1u << static_cast<unsigned>(k))) != 0; };
			for (const bool fit: {false, true}) {
				if (fit && pinned(RowKey::Fit)) continue;
				for (const int h: c.outputs_kyty) CHECK(pinned(RowKey::Output) || !TakesOutput(c, h, s.render_h) || !chosen(with(h, 0, fit)));
				const bool fixes = c.backend == Backend::Table || c.backend == Backend::Mode || c.backend == Backend::Tier || c.preset_rows;
				for (const int h: c.render_heights) CHECK(!fixes || pinned(RowKey::Render) || h >= (s.render_h > 0 ? s.render_h : 2160) || !chosen(with(0, h, fit)));
			}
		}
	}
	CHECK(seen[0] > 500 && seen[1] > 500 && seen[2] > 100 && seen[3] > 500);
}
