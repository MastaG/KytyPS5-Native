#include "graphics/picture/control/settings.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <iterator>
#include <utility>

namespace Picture::Control {

using Titles::kNoLevel;
using Titles::LevelOfPreset;
using Titles::PresetOfLevel;
namespace RR = RenderResolution;

const char* UpscalerName(UpscalerKind upscaler) {
	switch (upscaler) {
		case UpscalerKind::Hlx: return "HLX FSR 4.1.2 Lite";
		case UpscalerKind::HlxDlss: return "HLX DLSS (Model E)";
		case UpscalerKind::Fsr3: return "FSR 3.1.4 (Kyty)";
		case UpscalerKind::HlxFull: return "HLX FSR 4.1.2 Full";
		case UpscalerKind::Game:
		case UpscalerKind::Count: break;
	}
	return "Game's own";
}
const char* FrameGenName(FrameGenMode mode) {
	switch (mode) {
		case FrameGenMode::Off: return "Off";
		case FrameGenMode::Fsr3: return "FSR 3.1.4 FG (2x)";
		case FrameGenMode::Fsr3Dynamic: return "FSR 3.1.4 FG (dynamic 60)";
		case FrameGenMode::Mako: return "MAKO FG (2x)"; // (its terms ask for its name)
		case FrameGenMode::MakoDynamic: return "MAKO FG (dynamic 60)";
		case FrameGenMode::Count: break;
	}
	return "?";
}

namespace {
template <class T, size_t N>
std::optional<T> OfKey(const char* const (&keys)[N], const std::string& key) { // (in the order of T's values)
	const auto at = std::find(std::begin(keys), std::end(keys), key);
	return at == std::end(keys) ? std::nullopt : std::optional<T>(static_cast<T>(at - std::begin(keys)));
}
constexpr const char* kUpscalers[] = {"game", "hlx_fsr4", "hlx_dlss_e", "fsr3", "hlx_fsr4_full"};
constexpr const char* kFrameGens[] = {"off", "fsr3", "fsr3_dynamic", "mako", "mako_dynamic"};
constexpr const char* kPresets[]   = {"dynamic", "dlaa", "ultra_quality", "quality", "balanced", "performance", "ultra_performance"};
static_assert(std::size(kUpscalers) == static_cast<size_t>(UpscalerKind::Count));
static_assert(std::size(kFrameGens) == static_cast<size_t>(FrameGenMode::Count));
static_assert(std::size(kPresets) == static_cast<size_t>(Preset::Custom)); // (Custom is not a key: a level is)
} // namespace

UpscalerKind UpscalerOfKey(const std::string& key) {
	return OfKey<UpscalerKind>(kUpscalers, key).value_or(UpscalerKind::Game);
}
FrameGenMode FrameGenOfKey(const std::string& key) {
	return OfKey<FrameGenMode>(kFrameGens, key).value_or(FrameGenMode::Off);
}
std::optional<Preset> PresetOfKey(const std::string& key) {
	return OfKey<Preset>(kPresets, key);
}

int TargetLines(const Settings& s) {
	return Titles::TargetLines(s.upscaler != UpscalerKind::Game, s.output_h);
}
Size TargetSize(const Settings& s, Size output) {
	const auto lines = static_cast<uint32_t>(TargetLines(s));
	if (s.level < 0 || output != Titles::LevelSize(0) || lines >= output.h) return output;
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
	uint64_t output_h : 13, row : 3, row_value : 13, unused : 3;
};
static_assert(sizeof(Packed) == sizeof(uint64_t));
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
	    .unused    = 0,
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
	return c;
}
PlayerChoices::PlayerChoices(const Choices& first): packed_(Pack(first)) {}
Choices PlayerChoices::Now() const {
	return Unpack(packed_.load(std::memory_order_acquire));
}

// ---- The start ----
namespace {
void ChooseUpscaler(const StartChoices& asked, const StartFacts& facts, Start* s) {
	const auto with_files = [&](UpscalerKind wanted) {
		if (wanted != UpscalerKind::HlxFull || !facts.full_missing()) return wanted;
		s->full_missing = true;
		LogJson("{\"event\":\"settings\",\"hlx_full_missing\":\"dlls/hlx-full\",\"upscaler\":\"HLX FSR 4\"}");
		return UpscalerKind::Hlx;
	};
	if (asked.upscaler) s->choices.upscaler = with_files(*asked.upscaler);
	if (asked.automatic) {
		s->automatic          = true;
		s->automatic_upscaler = with_files(asked.automatic_upscaler);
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
	c.level      = row.kind == RR::Kind::Fixed ? RowLevel(c.Row(), TargetLines(c), kNoLevel) : kNoLevel;
	c.preset     = c.level >= 0 ? PresetOfLevel(c.level, TargetLines(c), facts.sizing) : Preset::Dynamic;
	LogJson("{\"event\":\"settings\",\"render_resolution\":\"%s\",\"level\":%d,\"probe\":%d}", text.c_str(), c.level, s->find_best ? 1 : 0);
	std::fprintf(stderr, "[native upscaler] render resolution: KYTY_RENDER_RESOLUTION=%s, level %d%s\n", text.c_str(), c.level,
	             s->find_best ? " (the game's own until the mode's best level is found)" : "");
}

// The later one wins: preset, row, experiment, the size this start was made with.
void ChooseSize(const StartChoices& asked, const StartFacts& facts, Start* s) {
	auto&      c        = s->choices;
	const auto at_level = [&](int level) {
		c.level  = level;
		c.preset = PresetOfLevel(level, TargetLines(c), facts.sizing);
	};
	if (asked.preset) {
		c.preset = *asked.preset;
		c.level  = LevelOfPreset(c.preset, TargetLines(c), facts.sizing);
	}
	if (facts.sizing.table && asked.row) TakeRow(*asked.row, facts, s);
	if (asked.level) at_level(*asked.level);
	if (facts.written_level > 0) at_level(facts.written_level);
	if (facts.sizing.Known()) return;
	if (c.level >= 0 || c.preset != Preset::Dynamic) {
		LogJson("{\"event\":\"settings\",\"preset_ignored\":\"%s\",\"why\":\"render-resolution controller not mapped for this executable\"}",
		        Titles::PresetName(c.preset));
	}
	c.level    = kNoLevel;
	c.preset   = Preset::Dynamic;
	c.output_h = 0;
}

void ChooseFrameGen(const StartChoices& asked, const StartFacts& facts, Start* s) {
	auto& c = s->choices;
	if (asked.framegen) c.framegen = *asked.framegen;
	if (facts.dynamic_framegen_only && c.framegen == FrameGenMode::Fsr3) {
		c.framegen          = FrameGenMode::Fsr3Dynamic;
		s->framegen_dynamic = true;
	}
	// MAKO FG needs none of what the others wait for.
	s->framegen_waits = (asked.automatic || asked.framegen_when_slow) && !IsMako(c.framegen);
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

// ---- A change during play ----
Changed ChangeTo(const Choices& now, const Settings& asked, const ChangeFacts& facts) {
	Changed  to {.next = now};
	Choices& c   = to.next;
	c.upscaler   = asked.upscaler;
	c.output_h   = asked.output_h == 1800 || asked.output_h == 1440 ? asked.output_h : 0;
	const int target = TargetLines(c);
	// The row names a size. It stays that size when something else changes; its preset is only the name of the ratio to the present target,
	// and another size at the next (1080 lines are Performance at 4K; at 1440 lines Performance is 720).
	const bool sized_by_row = facts.sizing.table && asked.level == now.level && asked.preset == now.preset &&
	                          (now.row == RR::Kind::Fixed || (now.row == RR::Kind::Scale && facts.best_level >= 0));
	c.level = sized_by_row                      ? RowLevel(now.Row(), target, facts.best_level)
	          : asked.preset == Preset::Custom ? asked.level
	                                           : LevelOfPreset(asked.preset, target, facts.sizing);
	if (facts.written_level > 0) c.level = facts.written_level;
	c.preset          = sized_by_row ? PresetOfLevel(c.level, target, facts.sizing) : asked.preset;
	to.other_upscaler = c.upscaler != now.upscaler;
	to.other_images   = to.other_upscaler || (c.upscaler != UpscalerKind::Game && (c.level != now.level || c.output_h != now.output_h));
	return to;
}

Settings WithRow(const Choices& now, const RR::Choice& row, const ChangeFacts& facts) {
	Settings s = now;
	s.level    = RowLevel(row, TargetLines(s), facts.best_level);
	s.preset   = row.kind == RR::Kind::Fixed ? PresetOfLevel(s.level, TargetLines(s), facts.sizing) : Preset::Dynamic;
	return s;
}

std::optional<Settings> AtBestLevel(const Choices& now, bool upscaler_runs, const ChangeFacts& facts) {
	if (now.row != RR::Kind::Scale || facts.best_level < 0 || upscaler_runs) return std::nullopt;
	Settings s = now;
	s.level    = RowLevel(now.Row(), TargetLines(s), facts.best_level);
	if (s.level == now.level) return std::nullopt;
	s.preset = PresetOfLevel(s.level, TargetLines(s), facts.sizing);
	return s;
}

} // namespace Picture::Control
