// The rows that wait for Apply (control/stagedRows.h): what is left out, and in which order the others are applied and taken back.
#include "graphics/picture/control/stagedRows.h"
#include "picture/check.h"

#include <string>
#include <tuple>

using namespace Picture::Control;

namespace {
RowSetters Notes(std::string* to) {
	return {.render   = [to](const RenderResolution::Choice& c) { *to += "render " + std::to_string(c.value) + ", "; },
	        .upscaler = [to](UpscalerKind u) { *to += std::string("upscaler ") + UpscalerKey(u) + ", "; },
	        .framegen = [to](FrameGenMode m) { *to += std::string("framegen ") + FrameGenKey(m) + ", "; },
	        .variant  = [to](MakoVariant::Kind v) { *to += std::string("variant ") + MakoVariant::Value(v) + ", "; },
	        .output   = [to](int h) { *to += "output " + std::to_string(h) + ", "; }};
}
} // namespace

PICTURE_TEST(StagedRowsSizeBeforeTheUpscaler) {
	const StagedRows all {.up = true, .fg = true, .rr = true, .mv = true, .out = true, .upscaler = UpscalerKind::Fsr3, .framegen = FrameGenMode::Mako,
	                      .render = {RenderResolution::Kind::Fixed, 1440}, .variant = MakoVariant::Kind::Game, .output = 1080};
	std::string done;
	Apply(all, Notes(&done));
	CHECK(all.Count() == 5 && done == "render 1440, output 1080, upscaler fsr3, framegen mako, variant game, ");
	done.clear();
	Revert(all, Notes(&done));
	CHECK(done == "output 1080, upscaler fsr3, framegen mako, variant game, render 1440, ");
	done.clear();
	Apply({.fg = true}, Notes(&done));
	CHECK(done == "framegen off, ");
}

// What is greyed is left out, with its reason. A lack of memory is none.
PICTURE_TEST(StagedRowsLeaveOutWhatIsOff) {
	TitleCaps c;
	c.profile = c.fg_guides = c.sdr_composite_only = true;
	c.framegen_mib = {0, 500, 520, 400, 420};
	const StagedRows staged {.up = true, .fg = true, .rr = true, .mv = true, .upscaler = UpscalerKind::HlxDlss, .framegen = FrameGenMode::Fsr3, .variant = MakoVariant::Kind::Program};
	const auto       plan = [&](bool hdr) {
        return Resolve(c, {.upscaler = staged.upscaler, .framegen = staged.framegen, .mako_kyty = false}, {.hdr = hdr}, {.budget_mib = 10});
	};
	auto       with = staged;
	const auto out  = LeaveOut(plan(true), &with);
	CHECK(out.size() == 2 && out[0].row == RowKey::Upscaler && out[0].reason == "sdr_only" && out[0].option == static_cast<int>(UpscalerKind::HlxDlss));
	CHECK(out[1].row == RowKey::MakoVariant && out[1].reason == "missing:mako_program" && std::string(OptionValue(out[1].row, out[1].option)) == "program");
	CHECK(!with.up && with.fg && with.rr && !with.mv);
	with = staged;
	CHECK(LeaveOut(plan(false), &with).size() == 1 && with.up && with.fg);
	// An output that the title does not take, and one beside the game's own upscaler.
	c.outputs_kyty = {1440}, c.output_apply = true;
	for (const auto& [output, upscaler, reason]: {std::tuple(1440, UpscalerKind::Fsr3, ""), std::tuple(0, UpscalerKind::Fsr3, ""), std::tuple(1080, UpscalerKind::Fsr3, "no_hook"),
	                                              std::tuple(1440, UpscalerKind::Game, "not_with:upscaler=game")}) {
		StagedRows size {.out = true, .output = output};
		const auto left = LeaveOut(Resolve(c, {.upscaler = upscaler, .output = output}, {}, {}), &size);
		CHECK(size.out == left.empty() && (left.empty() ? std::string() : left[0].reason) == reason);
	}
	// What was staged for an upscaler that is left out goes with it, once the rest is judged without it.
	StagedRows both {.up = true, .out = true, .upscaler = UpscalerKind::HlxDlss, .output = 1440};
	CHECK(LeaveOut(Resolve(c, {.upscaler = both.upscaler, .output = 1440}, {.hdr = true}, {}), &both).size() == 1 && !both.up && both.out);
	CHECK(LeaveOut(Resolve(c, {.output = 1440}, {.hdr = true}, {}), &both).size() == 1 && both.Count() == 0);
	StagedRows none; // (what is not staged is not judged)
	CHECK(LeaveOut(plan(true), &none).empty());
}
