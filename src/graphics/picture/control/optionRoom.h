// Whether there is memory for an upscaler that is chosen in the menu: now, or from the next start on with the sizes that the rows have, or which size on offer
// would make room. Resolve (imageOptions.h) makes of it what the rows say.
//
// "Now" goes by the figures of the start itself (MemBudget), not by the rows: a row that takes effect at the next start changes nothing before. For the next
// start nobody knows what will be free; what is free now is the best guess there is, and the start asks once more.
#pragma once
#include "graphics/picture/control/imageOptions.h"

#include <optional>
#include <string>

namespace Picture::Control {

// What an upscaler is counted at (UpscalerNeedMiB).
struct Sizes {
	int  render_h = 2160, output_h = 2160;
	bool fit      = false;
};

class OptionRoom {
public:
	enum class From : uint8_t { Now, NextStart, WithAnotherSize, Never };
	struct Answer {
		From        from = From::Now;
		Sizes       at;             // what it is counted at: a start now, or the next one
		int         short_by = 0;   // MiB, of WithAnotherSize and Never, at those sizes
		std::string way {};         // WithAnotherSize: the rows to change, as "fit=1,output=1440"
		bool        way_now = false; // and that change takes effect before the next start
	};
	// `render`: the plan's row of that name. `pssr`: the upscaler works on the PSSR path.
	OptionRoom(const TitleCaps& caps, const ImageSettings& want, const MemBudget& mem, bool pssr, const RowPlan& render)
	    : caps_(caps), want_(want), mem_(mem), pssr_(pssr), render_(render) {}

	[[nodiscard]] Answer For(UpscalerKind upscaler) const;
	[[nodiscard]] Sizes  Now() const;
	// What a start of the upscaler asks for (Upscaler::NeedMiB): a figure for one that is not measured too, and no more than it took when it last ran. -1: not known.
	[[nodiscard]] int    NeedMiB(UpscalerKind upscaler, const Sizes& at) const;
	// How much more there would have to be for `need` MiB beside `upscaler`; 0: it fits, or it is not known.
	[[nodiscard]] int    ShortBy(UpscalerKind upscaler, int need) const;

private:
	struct Rows { // what is chosen for the next start
		int  output = 0, render_h = 0; // render_h: a size that is fixed; 0: none
		bool fit    = false;
	};
	struct Way {
		int  output = 0, render_h = 0; // 0: as it is
		bool fit    = false;           // to be turned on
	};
	[[nodiscard]] Sizes              Next(const Rows& rows) const;
	[[nodiscard]] int                ShortAt(UpscalerKind upscaler, const Sizes& at) const { return ShortBy(upscaler, NeedMiB(upscaler, at)); }
	[[nodiscard]] std::optional<Way> WayOut(UpscalerKind upscaler, const Rows& rows) const;
	[[nodiscard]] bool               WorksNow(UpscalerKind upscaler, const Way& way) const;
	[[nodiscard]] bool               Pinned(RowKey row) const { return (want_.env_set & (1u << static_cast<unsigned>(row))) != 0; }

	const TitleCaps&     caps_;
	const ImageSettings& want_;
	const MemBudget&     mem_;
	const bool           pssr_;
	const RowPlan&       render_;
};

// "Upscale to" this height can be chosen with a render size of `render_h` lines: the title takes it, and it is not below that size, which an upscaler does not
// make smaller (upscale/imageLayout.cpp, OutputNote::KeptForRender).
bool TakesOutput(const TitleCaps& caps, int output, int render_h);

} // namespace Picture::Control
