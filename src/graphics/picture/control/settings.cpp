#include "graphics/picture/control/settings.h"

#include "graphics/picture/control/imageOptionsCatalog.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <utility>

namespace Picture::Control {

using Titles::kNoLevel;
using Titles::LevelOfPreset;
using Titles::PresetOfLevel;
namespace RR = RenderResolution;

std::optional<Preset> PresetOfKey(const std::string& key) {
	const auto& fixed = Catalog::kPresetHeights; // (in the order of Preset, from Dlaa on. Custom is not a key: a level is)
	static_assert(std::size(Catalog::kPresetHeights) == static_cast<size_t>(Preset::Custom) - static_cast<size_t>(Preset::Dlaa));
	if (key == "dynamic") return Preset::Dynamic;
	const auto at = std::find_if(std::begin(fixed), std::end(fixed), [&](const auto& p) { return key == p.preset; });
	if (at == std::end(fixed)) return std::nullopt;
	return static_cast<Preset>(static_cast<int>(Preset::Dlaa) + (at - std::begin(fixed)));
}

int TargetLines(const Settings& s, int games_own) {
	return Titles::TargetLines(s.upscaler != UpscalerKind::Game, s.output_h, games_own);
}
int LevelTarget(const Settings& s) {
	return TargetLines(s, Titles::kFullLines);
}
Size TargetSize(const Settings& s, Size output) {
	if (s.level < 0 || output != Titles::kFullOutput) return output;
	const auto lines = static_cast<uint32_t>(TargetLines(s, Titles::kFullLines));
	return {lines * 16u / 9u, lines};
}
int RowLevel(const RR::Choice& row, int target_lines, int best_level) {
	return RR::LevelFor(row, best_level, Titles::LevelOfOutput(target_lines));
}

// ---- The one value ----
namespace {
struct Packed {
	uint64_t upscaler : 4, preset : 4, framegen : 4, despeckle : 4;
	int64_t  level : 8, sharpness : 8;
	uint64_t output_h : 13, row : 3, row_value : 13, tone_curve : 3;
};
static_assert(sizeof(Packed) == sizeof(uint64_t));
static_assert(static_cast<size_t>(UpscalerKind::Count) <= 16 && static_cast<size_t>(FrameGenMode::Count) <= 16); // (their four bits)
} // namespace

uint64_t PlayerChoices::Pack(const Choices& c) {
	const Packed p {
	    .upscaler  = static_cast<uint64_t>(c.upscaler),
	    .preset    = static_cast<uint64_t>(c.preset),
	    .framegen  = static_cast<uint64_t>(c.framegen),
	    .despeckle = static_cast<uint64_t>(c.despeckle),
	    .level     = c.level,
	    .sharpness = c.sharpness,
	    .output_h  = static_cast<uint64_t>(c.output_h),
	    .row       = static_cast<uint64_t>(c.row),
	    .row_value = static_cast<uint64_t>(c.row_value),
	    .tone_curve = static_cast<uint64_t>(c.tone_curve),
	};
	return std::bit_cast<uint64_t>(p);
}
Choices PlayerChoices::Unpack(uint64_t bits) {
	const auto p = std::bit_cast<Packed>(bits);
	Choices    c;
	c.upscaler  = static_cast<UpscalerKind>(p.upscaler);
	c.preset    = static_cast<Preset>(p.preset);
	c.framegen  = static_cast<FrameGenMode>(p.framegen);
	c.despeckle = static_cast<int>(p.despeckle);
	c.level     = static_cast<int>(p.level);
	c.sharpness = static_cast<int>(p.sharpness);
	c.output_h  = static_cast<int>(p.output_h);
	c.row       = static_cast<RR::Kind>(p.row);
	c.row_value = static_cast<int>(p.row_value);
	c.tone_curve = static_cast<ToneCurve>(p.tone_curve);
	return c;
}
PlayerChoices::PlayerChoices(const Choices& first): packed_(Pack(first)) {}
Choices PlayerChoices::Now() const {
	return Unpack(packed_.load(std::memory_order_acquire));
}

// ---- The start ----
namespace {
void ChooseUpscaler(const StartChoices& asked, const StartFacts& facts, Start* s) {
	const auto with_library = [&](UpscalerKind wanted) {
		const auto stand_in = Upscale::Of(wanted).stand_in;
		if (stand_in == UpscalerKind::Game || !facts.library_missing(wanted)) return wanted;
		s->stood_in_for = wanted;
		LogJson("{\"event\":\"settings\",\"library_missing\":\"%s\",\"upscaler\":\"%s\"}", UpscalerKey(wanted), UpscalerKey(stand_in));
		return stand_in;
	};
	if (asked.upscaler) s->choices.upscaler = with_library(*asked.upscaler);
	if (asked.automatic) {
		s->automatic          = true;
		s->automatic_upscaler = with_library(asked.automatic_upscaler);
	}
	if (asked.output_h) s->choices.output_h = *asked.output_h;
	if (asked.hlx_by_mode) s->choices.upscaler = UpscalerKind::Hlx;
}

void TakeRow(const std::string& text, const StartFacts& facts, Start* s) {
	const auto row = RR::Parse(text.c_str());
	if (row.kind == RR::Kind::Default) return;
	s->find_best = row.kind == RR::Kind::Scale;
	auto& c      = s->choices;
	c.row        = row.kind;
	c.row_value  = row.value;
	c.level      = row.kind == RR::Kind::Fixed ? RowLevel(c.Row(), LevelTarget(c), kNoLevel) : kNoLevel;
	c.preset     = c.level >= 0 ? PresetOfLevel(c.level, LevelTarget(c), facts.sizing) : Preset::Dynamic;
	LogJson("{\"event\":\"settings\",\"render_resolution\":\"%s\",\"level\":%d,\"probe\":%d}", text.c_str(), c.level, s->find_best ? 1 : 0);
	std::fprintf(stderr, "[native upscaler] render resolution: KYTY_RENDER_RESOLUTION=%s, level %d%s\n", text.c_str(), c.level,
	             s->find_best ? " (the game's own until the mode's best level is found)" : "");
}

// The later one wins: preset, row, experiment, the size this start was made with.
void ChooseSize(const StartChoices& asked, const StartFacts& facts, Start* s) {
	auto&      c        = s->choices;
	const auto at_level = [&](int level) {
		c.level  = level;
		c.preset = PresetOfLevel(level, LevelTarget(c), facts.sizing);
	};
	if (asked.preset) {
		c.preset = *asked.preset;
		c.level  = LevelOfPreset(c.preset, LevelTarget(c), facts.sizing);
	}
	if (facts.sizing.table && asked.row) TakeRow(*asked.row, facts, s);
	if (asked.level) at_level(*asked.level);
	if (facts.written_level > 0) at_level(facts.written_level);
	if (facts.sizing.Known()) return;
	if (c.level >= 0 || c.preset != Preset::Dynamic) {
		LogJson("{\"event\":\"settings\",\"preset_ignored\":\"%s\",\"why\":\"render-resolution controller not mapped for this executable\"}",
		        Titles::PresetName(c.preset));
	}
	c.level  = kNoLevel;
	c.preset = Preset::Dynamic; // (the output stays chosen: whether it is of use is seen when a picture comes, NativeUpscaler::OutputUnused)
}

void ChooseFrameGen(const StartChoices& asked, const StartFacts& facts, Start* s) {
	auto& c = s->choices;
	if (facts.framegen_chosen) return;
	if (asked.framegen) c.framegen = *asked.framegen;
	if (const auto taken = AtTitleCadence(c.framegen, facts.dynamic_framegen_only); taken != c.framegen) s->refused_framegen = std::exchange(c.framegen, taken);
	s->framegen_waits = (asked.automatic || asked.framegen_when_slow) && Of(Of(c.framegen).maker).needs_profile;
	if (s->framegen_waits) s->automatic_framegen = std::exchange(c.framegen, FrameGenMode::Off);
}
} // namespace

Start StartWith(const Choices& now, const StartChoices& asked, const StartFacts& facts) {
	Start s {.choices = now};
	ChooseUpscaler(asked, facts, &s);
	ChooseSize(asked, facts, &s);
	ChooseFrameGen(asked, facts, &s);
	if (s.automatic) s.choices.upscaler = UpscalerKind::Game;
	s.sets_framegen = s.choices.framegen != now.framegen;
	return s;
}

void TakeStart(const Start& start, Choices* c) {
	const Choices& s = start.choices;
	c->upscaler      = s.upscaler;
	c->preset        = s.preset;
	c->level         = s.level;
	c->output_h      = s.output_h;
	c->row           = s.row;
	c->row_value     = s.row_value;
	if (start.sets_framegen) c->framegen = s.framegen;
}

void LogStart(const Start& start, const Choices& now) {
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"auto\":%d,\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d,\"framegen\":\"%s\"}",
	        UpscalerName(now.upscaler), start.automatic ? 1 : 0, Titles::PresetName(now.preset), now.level, now.output_h, now.sharpness,
	        FrameGenName(start.automatic ? start.automatic_framegen : now.framegen));
}

// ---- A change during play ----
Settings Change::Of(Settings now) const {
	now.upscaler = upscaler.value_or(now.upscaler);
	now.output_h = output_h.value_or(now.output_h);
	if (render) {
		now.preset = render->preset;
		now.level  = render->level;
	}
	return now;
}

Changed ChangeTo(const Choices& now, const Settings& asked, const ChangeFacts& facts) {
	Changed  to {.next = now};
	Choices& c   = to.next;
	c.upscaler   = asked.upscaler;
	c.output_h   = Titles::ReducedOutput(asked.output_h);
	const int target = LevelTarget(c);
	// The row names a size. It stays that size when something else changes; its preset is only the name of the ratio to the present target,
	// and another size at the next (1080 lines are Performance at 4K; at 1440 lines Performance is 720).
	const bool sized_by_row = facts.sizing.table && asked.level == now.level && asked.preset == now.preset &&
	                          (now.row == RR::Kind::Fixed || (now.row == RR::Kind::Scale && facts.best_level >= 0));
	c.level = sized_by_row                      ? RowLevel(now.Row(), target, facts.best_level)
	          : asked.preset == Preset::Custom ? asked.level
	                                           : LevelOfPreset(asked.preset, target, facts.sizing);
	if (facts.written_level > 0) c.level = facts.written_level;
	c.preset = sized_by_row ? PresetOfLevel(c.level, target, facts.sizing) : asked.preset;
	if (facts.sized_live) { // (the game's own takes any size as it comes: a level that nobody follows would be a wrong one after the next change)
		if (c.upscaler == UpscalerKind::Game) {
			c.level = kNoLevel;
		} else if (facts.live_level >= 0 || now.upscaler == UpscalerKind::Game) {
			c.level = facts.live_level;
		} else { // (4K, where the last pass has nothing to gain: Kyty's upscaler waits with the level it had, and does not go to the TAA's place)
			c.level = now.level;
		}
		c.preset = c.level >= 0 ? PresetOfLevel(c.level, target, facts.sizing) : Preset::Dynamic;
	}
	to.other_upscaler = c.upscaler != now.upscaler;
	to.other_images   = to.other_upscaler || (c.upscaler != UpscalerKind::Game && ((c.level != now.level && !facts.any_render_size) || c.output_h != now.output_h));
	return to;
}

Settings WithRow(const Choices& now, const RR::Choice& row, const ChangeFacts& facts) {
	Settings s = now;
	s.level    = RowLevel(row, LevelTarget(s), facts.best_level);
	s.preset   = s.level >= 0 ? PresetOfLevel(s.level, LevelTarget(s), facts.sizing) : Preset::Dynamic;
	return s;
}

std::optional<Settings> AtBestLevel(const Choices& now, const ChangeFacts& facts) {
	if (now.row != RR::Kind::Scale || facts.best_level < 0) return std::nullopt;
	Settings s = now;
	s.level    = RowLevel(now.Row(), LevelTarget(s), facts.best_level);
	if (s.level == now.level) return std::nullopt;
	s.preset = PresetOfLevel(s.level, LevelTarget(s), facts.sizing);
	return s;
}

} // namespace Picture::Control
