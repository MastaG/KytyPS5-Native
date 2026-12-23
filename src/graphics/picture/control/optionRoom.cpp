#include "graphics/picture/control/optionRoom.h"

#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/titles/renderSize.h"

#include <algorithm>
#include <functional>
#include <vector>

namespace Picture::Control {

namespace {
using Titles::kFullLines;
using Kind = RenderResolution::Kind;

// The backends that fix the render size of a whole start, or can. The others move it while the game runs, and an upscaler keeps room for the largest.
bool FixesSize(const TitleCaps& caps) {
	return caps.backend == Backend::Table || caps.backend == Backend::Mode || caps.backend == Backend::Tier || (caps.backend == Backend::None && caps.preset_rows);
}
std::vector<int> LargestFirst(std::vector<int> heights) {
	std::sort(heights.begin(), heights.end(), std::greater<>());
	return heights;
}
} // namespace

bool TakesOutput(const TitleCaps& caps, int output, int render_h) {
	return std::find(caps.outputs_kyty.begin(), caps.outputs_kyty.end(), output) != caps.outputs_kyty.end() && (render_h <= output || caps.output_caps_render);
}

int OptionRoom::NeedMiB(UpscalerKind upscaler, const Sizes& at) const {
	if (upscaler == UpscalerKind::Game || !(caps_.profile || caps_.PssrOnly())) return 0;
	const int counted = UpscalerNeedMiB(upscaler, at.render_h, at.output_h, at.fit);
	return counted < 0 ? -1 : static_cast<int>(Memory::CountedAgain(counted, mem_.took[static_cast<size_t>(upscaler)]));
}
int OptionRoom::ShortBy(UpscalerKind upscaler, int need) const {
	if (mem_.budget_mib < 0 || need < 0) return 0;
	return std::max(0, need - (mem_.budget_mib - (upscaler == UpscalerKind::Game ? mem_.own_mib : 0)));
}

// The render size of a mapped table is applied together with the upscaler, and before it. (A share of the mode's best size is not: that is looked for first.)
Sizes OptionRoom::Now() const {
	Sizes at {mem_.render_h, mem_.output_h, mem_.fit};
	if (caps_.backend == Backend::Table && render_.when == When::Apply) {
		if (want_.render.kind == Kind::Game) at.render_h = kFullLines;
		if (want_.render.kind == Kind::Fixed && want_.render_h > 0) at.render_h = want_.render_h;
	}
	return at;
}

// "Upscale to" is for a render size that is fixed, for the PSSR path, and for an engine that takes the output itself (Choices::OutputUnused): any other game
// writes its own size.
Sizes OptionRoom::Next(const Rows& rows) const {
	Sizes at {.fit = rows.fit};
	at.render_h      = !FixesSize(caps_) ? mem_.render_h : rows.render_h > 0 ? rows.render_h : kFullLines;
	const bool fixed = at.render_h < kFullLines;
	const int  own   = caps_.pass_output_h > 0 && !fixed ? caps_.pass_output_h : caps_.output_h;
	at.output_h      = Titles::TargetLines(true, fixed || pssr_ || caps_.output_live ? rows.output : 0, own);
	if (fixed && at.output_h < at.render_h && !caps_.output_caps_render) at.output_h = own;
	return at;
}

// The first that makes room, with as little changed as can be: the largest output below the one chosen, the largest render size, and only then the row that sizes the
// upscaler's memory to the job, without which the sizes do not count.
std::optional<OptionRoom::Way> OptionRoom::WayOut(UpscalerKind upscaler, const Rows& rows) const {
	const Sizes      chosen = Next(rows);
	std::vector<Way> ways;
	if (!Pinned(RowKey::Output)) {
		for (const int h: LargestFirst(caps_.outputs_kyty)) {
			if (h < chosen.output_h && TakesOutput(caps_, h, rows.render_h)) ways.push_back({.output = h});
		}
	}
	if (FixesSize(caps_) && render_.reason.empty() && !Pinned(RowKey::Render)) {
		for (const int h: LargestFirst(caps_.render_heights)) {
			if (h < chosen.render_h) ways.push_back({.render_h = h});
		}
	}
	const auto makes_room = [&](const Way& way) {
		const Rows with {way.output > 0 ? way.output : rows.output, way.render_h > 0 ? way.render_h : rows.render_h, rows.fit || way.fit};
		return ShortAt(upscaler, Next(with)) == 0 || WorksNow(upscaler, way);
	};
	if (const auto it = std::find_if(ways.begin(), ways.end(), makes_room); it != ways.end()) return *it;
	if (rows.fit || !caps_.profile || Pinned(RowKey::Fit)) return std::nullopt;
	for (auto& way: ways) way.fit = true;
	ways.insert(ways.begin(), {.fit = true});
	const auto it = std::find_if(ways.begin(), ways.end(), makes_room);
	return it != ways.end() ? std::optional(*it) : std::nullopt;
}
// Whether the size that makes room is there without another start of the game, and then does.
bool OptionRoom::WorksNow(UpscalerKind upscaler, const Way& way) const {
	Sizes at = Now();
	if (way.fit) return false;
	if (way.render_h > 0) {
		if (caps_.backend != Backend::Table || render_.when != When::Apply) return false;
		at.render_h = way.render_h;
	} else {
		if (!caps_.output_live || mem_.upscaler == UpscalerKind::Game) return false; // (the engine is told of it only beside an upscaler of Kyty's)
		at.output_h = way.output;
	}
	return ShortAt(upscaler, at) == 0;
}

OptionRoom::Answer OptionRoom::For(UpscalerKind upscaler) const {
	Answer    answer {.at = Now()};
	const int now = ShortAt(upscaler, answer.at);
	if (now == 0 || upscaler == UpscalerKind::Game || upscaler == mem_.upscaler) return answer; // (what runs has its memory)
	const Rows  rows {want_.output, want_.render.kind == Kind::Fixed || want_.render.kind == Kind::Scale ? want_.render_h : 0, want_.fit};
	const Sizes next = Next(rows);
	const int   then = ShortAt(upscaler, next);
	if (then == 0) return {.from = From::NextStart, .at = next};
	if (then < now) answer.at = next;
	answer.short_by = std::min(now, then);
	const auto way  = WayOut(upscaler, rows);
	answer.from     = way ? From::WithAnotherSize : From::Never;
	if (!way) return answer;
	const auto add = [&answer](RowKey row, int value) { answer.way += (answer.way.empty() ? "" : ",") + std::string(RowName(row)) + "=" + std::to_string(value); };
	if (way->fit) add(RowKey::Fit, 1);
	if (way->output > 0) add(RowKey::Output, way->output);
	if (way->render_h > 0) add(RowKey::Render, way->render_h);
	answer.way_now = WorksNow(upscaler, *way);
	return answer;
}

} // namespace Picture::Control
