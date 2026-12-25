// What the memory there is means for an upscaler or a frame generation mode, with the rows as they are staged together: it starts, or it waits, and then which sizes
// on offer would make room now. A hint for the rows' texts (imageOptions.h): nothing is turned off by it, and the start asks once more (Upscaler::MakeRoom).
#pragma once
#include "graphics/picture/control/imageOptions.h"

#include <optional>
#include <string>

namespace Picture::Control {

class OptionRoom {
public:
	struct Wait {
		int         short_by = 0; // MiB; 0: it runs or starts, or nobody knows
		std::string way {};       // the rows that would make room, as "output=1440,render=1080"; "": none is known
	};
	// `render`: the plan's row of that name.
	OptionRoom(const TitleCaps& caps, const ImageSettings& want, const MemBudget& mem, const RowPlan& render): caps_(caps), want_(want), mem_(mem), render_(render) {}

	// An upscaler, by itself: frame generation gives way to it (memory/order.h).
	[[nodiscard]] Wait For(UpscalerKind upscaler) const { return For(upscaler, want_.output); }
	[[nodiscard]] Wait For(UpscalerKind upscaler, int output) const; // with this "Upscale to"
	// Frame generation that asks for `mib` (-1: not known), beside what upscales then: the upscaler chosen, or the game's own as long as that one waits.
	[[nodiscard]] Wait ForFrameGen(FrameGenMode mode, int mib) const;
	// What a start of the upscaler asks for (Upscaler::NeedMiB): a figure for one that is not measured too, and no more than it took when it last ran. -1: not known.
	[[nodiscard]] int  NeedMiB(UpscalerKind upscaler) const { return NeedMiB(upscaler, Applied(want_.output)); }

private:
	[[nodiscard]] int                NeedMiB(UpscalerKind upscaler, const Sizes& at) const;
	[[nodiscard]] int                ShortBy(UpscalerKind upscaler, int need) const;
	[[nodiscard]] Sizes              Applied(int output) const; // in this start, once the rows are applied
	[[nodiscard]] int                RowHeight() const; // the one that the Render resolution row fixes; 0: none, or not known
	[[nodiscard]] bool               GoesOn(UpscalerKind upscaler, int output) const;
	[[nodiscard]] std::optional<int> NeedWith(UpscalerKind upscaler, int output, int to, int from) const;
	[[nodiscard]] std::string        Way(UpscalerKind upscaler, int output, int beside) const;
	[[nodiscard]] bool               Pinned(RowKey row) const { return (want_.env_set & (1u << static_cast<unsigned>(row))) != 0; }

	const TitleCaps&     caps_;
	const ImageSettings& want_;
	const MemBudget&     mem_;
	const RowPlan&       render_;
};

// "Upscale to" this height can be chosen with a render size of `render_h` lines: the title takes it, and it is not below that size, which an upscaler does not
// make smaller (upscale/imageLayout.cpp, OutputNote::KeptForRender).
bool TakesOutput(const TitleCaps& caps, int output, int render_h);
// The lines an upscaler of Kyty's fills for this "Upscale to". 1080 only where the title takes it, and not on the PSSR route: elsewhere `otherwise`, as in the
// run (Titles::ReducedOutput with a Sizing).
int LinesOfOutput(const TitleCaps& caps, bool pssr, int output, int otherwise);

} // namespace Picture::Control
