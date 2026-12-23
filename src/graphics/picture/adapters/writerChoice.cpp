#include "graphics/picture/adapters/writerChoice.h"

namespace Picture::Adapters {

Admission Admit(const AdmissionFacts& f) {
	if (!f.chosen || !f.checked) return Admission::No;
	if (Upscale::MayStart(f.run) && !f.starts_later) return Admission::Starts;
	if (f.run.phase != Upscale::Phase::Running || !f.in_window) return Admission::No;
	return f.size_fits ? Admission::Takes : Admission::TooLarge;
}

WriterChoice ChooseWriter(const WriterFacts& f) {
	if (f.way == Way::HandOver) {
		if (!f.takes || !f.fits) return {};
		return {.writer = Writer::LaterPass, .drop_pass = !f.game_resolves};
	}
	const bool must_not_run = f.way == Way::InPlace && (f.pass_has_no_memory || f.passes_dropped);
	if (f.takes && f.fits) {
		const bool replaces = f.way == Way::LastPass || (f.way == Way::InPlace && !f.pass_must_run) || must_not_run;
		return {.writer = Writer::Upscaler, .drop_pass = replaces, .guides = f.guides};
	}
	if (f.way == Way::Packet) return {.writer = Writer::PlainScale}; // (put together apart from the frame: it takes no copies along)
	if (must_not_run) return {.writer = Writer::PlainScale, .drop_pass = true, .guides = f.guides};
	return {.writer = Writer::Game, .guides = f.guides};
}

} // namespace Picture::Adapters
