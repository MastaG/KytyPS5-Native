// The rows of the Home menu's Graphics tab that wait for Apply, and the order in which they are applied together and taken back.
#pragma once
#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/control/makoVariant.h"

#include <functional>
#include <string>
#include <vector>

namespace Picture::Control {

struct StagedRows {
	bool                     up = false, fg = false, rr = false, mv = false; // the Upscaler, Frame generation, Render resolution, MAKO FG variant row
	UpscalerKind             upscaler {};
	FrameGenMode             framegen {};
	RenderResolution::Choice render {};
	MakoVariant::Kind        variant {};
	[[nodiscard]] int        Count() const { return static_cast<int>(up) + static_cast<int>(fg) + static_cast<int>(rr) + static_cast<int>(mv); }
};
struct LeftOut {
	RowKey      row;
	int         option;
	std::string reason; // a code
};
// Takes out the options that are off in `plan`, that of these rows together.
std::vector<LeftOut> LeaveOut(const Plan& plan, StagedRows* staged);

struct RowSetters { // each is called for its row alone
	std::function<void(const RenderResolution::Choice&)> render;
	std::function<void(UpscalerKind)>                    upscaler;
	std::function<void(FrameGenMode)>                    framegen;
	std::function<void(MakoVariant::Kind)>               variant;
};
// The render size goes first: a table of sizes takes one only beside the game's own upscaler, and one of Kyty's then starts at that size, once.
void Apply(const StagedRows& rows, const RowSetters& set);
// `before`: the same rows, with what they were. The render size goes last, for the same reason.
void Revert(const StagedRows& before, const RowSetters& set);

} // namespace Picture::Control
