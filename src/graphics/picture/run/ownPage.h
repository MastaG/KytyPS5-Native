// The control page of the run (gpu/controlPage.h): Kyty's programs and tables, for the upscaler, frame generation and the ledger's stamp alike. Whoever
// needs it first opens it; it stays open. Any thread, but Open allocates: not one that translates, marks or presents. The lock is the page's own.
#pragma once

#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/run/title.h"

namespace Picture::Run {

class OwnPage {
public:
	explicit OwnPage(const Title& title): title_(title) {}

	bool                                  Open() { return page_.Ready() || page_.Open({.transparent_ui_alpha_one = Adapters::Hud::WaysFor(title_.Profile(), {}).replay}); }
	[[nodiscard]] const Gpu::ControlPage& Page() const { return page_; }

private:
	const Title&     title_;
	Gpu::ControlPage page_;
};

} // namespace Picture::Run
