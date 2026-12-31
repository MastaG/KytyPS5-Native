#include "graphics/picture/control/optionRoom.h"

#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/titles/renderSize.h"

#include <algorithm>
#include <functional>
#include <vector>

namespace Picture::Control {

namespace {
// The backends that fix the render size of a whole start. What the others render at in the next one nobody knows.
bool FixesSize(const TitleCaps& caps) {
	return caps.backend == Backend::Table || caps.backend == Backend::Mode || caps.backend == Backend::Tier || caps.preset_rows;
}
std::vector<int> LargestFirst(std::vector<int> heights, int most) {
	std::erase_if(heights, [most](int h) { return h > most; });
	std::sort(heights.begin(), heights.end(), std::greater<>());
	return heights;
}
} // namespace

bool TakesOutput(const TitleCaps& caps, int output, int render_h) {
	return std::find(caps.outputs_kyty.begin(), caps.outputs_kyty.end(), output) != caps.outputs_kyty.end() && (render_h <= output || caps.output_caps_render);
}

int LinesMade(const TitleCaps& caps, const MemBudget& mem, int output) {
	return output > 0 && output <= mem.kept_output ? Titles::kFullLines : Titles::TargetLines(true, output, caps.output_h);
}

int OptionRoom::NeedMiB(UpscalerKind upscaler, const Sizes& at) const {
	if (upscaler == UpscalerKind::Game || !(caps_.profile || caps_.PssrOnly())) return 0;
	const int counted = UpscalerNeedMiB(upscaler, at.render_h, at.output_h, mem_.fit);
	const int images  = counted >= 0 && Upscale::Of(upscaler).server == Upscale::Server::InFrame && caps_.in_frame_last_pass != 0 ? LastPassImagesMiB(at.render_h, at.output_h, caps_.in_frame_last_pass) : 0;
	return static_cast<int>(Memory::CountedAgain(counted + images, mem_.took[static_cast<size_t>(upscaler)]));
}
int OptionRoom::ShortBy(UpscalerKind upscaler, int need) const {
	if (mem_.budget_mib < 0 || need < 0) return 0;
	return std::max(0, need - (mem_.budget_mib - (upscaler == UpscalerKind::Game ? mem_.own_mib : 0)));
}

Sizes OptionRoom::Applied(int output) const {
	return {mem_.staged.render_h, caps_.OutputInPlay() ? LinesMade(caps_, mem_, output) : mem_.staged.output_h};
}
// What runs has its memory, whatever is left beside it, and keeps it unless it has to start again for larger images.
bool OptionRoom::GoesOn(UpscalerKind upscaler, int output) const {
	return upscaler == mem_.upscaler && NeedMiB(upscaler, Applied(output)) <= NeedMiB(upscaler, mem_.now);
}

int OptionRoom::RowHeight() const {
	return want_.render.kind == RenderResolution::Kind::Fixed || want_.render.kind == RenderResolution::Kind::Scale ? want_.render_h : 0;
}
// With one of these two rows changed to `to` and `from` (0: as it is, the output then `output`). In this start where that takes effect in it, else in the next one: of
// that the sizes are known only where the render size is fixed by its row, and where the picture is not a packet's or that of a pass of the game's. None: not
// known, or the title does not take that output.
std::optional<int> OptionRoom::NeedWith(UpscalerKind upscaler, int output, int to, int from) const {
	const bool this_start = (from == 0 || (render_.when == When::Apply && mem_.render_counts)) && (to == 0 || caps_.OutputInPlay());
	const int  lines      = to > 0 ? to : output;
	Sizes      at         = Applied(lines);
	if (!this_start) {
		if (!FixesSize(caps_) || want_.source == Source::Pssr || caps_.PssrOnly() || caps_.pass_output_h > 0) return std::nullopt;
		at = {RowHeight(), Titles::TargetLines(true, lines, caps_.output_h)};
	}
	if (from > 0) at.render_h = from;
	if (at.render_h <= 0 || (to > 0 && !TakesOutput(caps_, to, at.render_h))) return std::nullopt;
	if (!this_start && at.output_h < at.render_h && !caps_.output_caps_render) at.output_h = caps_.output_h;
	return NeedMiB(upscaler, at);
}
// What is chosen already, where that is for the next start and does it. Else the largest output, else the largest render size, else the largest of both together; none
// above what is chosen.
std::string OptionRoom::Way(UpscalerKind upscaler, int output, int beside) const {
	const int  fixed   = OptionIndex(RowKey::Render, "fixed");
	const bool renders = !Pinned(RowKey::Render) && render_.reason.empty() && render_.options[static_cast<size_t>(fixed)].ok;
	const auto to      = Pinned(RowKey::Output) ? std::vector<int> {} : LargestFirst(caps_.outputs_kyty, output > 0 ? output : caps_.output_h);
	const auto from    = renders ? LargestFirst(caps_.render_heights, RowHeight() > 0 ? RowHeight() : Titles::kFullLines) : std::vector<int> {};
	const auto fits    = [&](int out, int in) {
		const auto need = NeedWith(upscaler, output, out, in);
		return need && *need >= 0 && ShortBy(upscaler, *need + beside) == 0;
	};
	const auto named = [](int out, int in) {
		const auto row = [](RowKey k, int h) { return h > 0 ? std::string(RowName(k)) + "=" + std::to_string(h) : std::string(); };
		return row(RowKey::Output, out) + (out > 0 && in > 0 ? "," : "") + row(RowKey::Render, in);
	};
	if (fits(output, RowHeight()) && (output > 0 || RowHeight() > 0)) return named(output, RowHeight());
	for (const int out: to) {
		if (fits(out, 0)) return named(out, 0);
	}
	for (const int in: from) {
		if (fits(0, in)) return named(0, in);
	}
	for (const int out: to) {
		for (const int in: from) {
			if (fits(out, in)) return named(out, in);
		}
	}
	return "";
}

OptionRoom::Wait OptionRoom::For(UpscalerKind upscaler, int output) const {
	if (upscaler == UpscalerKind::Game || GoesOn(upscaler, output)) return {};
	const int short_by = ShortBy(upscaler, NeedMiB(upscaler, Applied(output)));
	return short_by > 0 ? Wait {short_by, Way(upscaler, output, 0)} : Wait {};
}
OptionRoom::Wait OptionRoom::ForFrameGen(FrameGenMode mode, int mib) const {
	// (one that is for the next start leaves in place what runs)
	const auto beside = caps_.PssrOnly() ? mem_.upscaler : For(want_.upscaler).short_by == 0 ? want_.upscaler : UpscalerKind::Game;
	const int  need   = NeedMiB(beside, Applied(want_.output));
	if (mib < 0 || need < 0 || (mode == mem_.framegen && GoesOn(beside, want_.output))) return {};
	const int short_by = ShortBy(beside, need + mib);
	return short_by > 0 ? Wait {short_by, beside == UpscalerKind::Game ? "" : Way(beside, want_.output, mib)} : Wait {};
}

} // namespace Picture::Control
