#include "graphics/picture/adapters/writerChoice.h"

#include "picture/check.h"

#include <initializer_list>

using namespace Picture::Adapters;

namespace {
namespace Upscale = Picture::Upscale;
constexpr Upscale::Machine kRunning {.phase = Upscale::Phase::Running};

// The rules as the five places decided them that ChooseWriter took over: the reference for every combination of facts. One is new: the game's
// pass in place never runs without its memory (they forgot it for a frame that is taken).
WriterChoice Reference(const WriterFacts& f) {
	WriterChoice c;
	if (f.way == Way::HandOver) {
		const bool taken = f.takes && f.fits;
		if (taken) c = {Writer::LaterPass, !f.game_resolves, false};
		return c;
	}
	const bool packet = f.way == Way::Packet;
	const bool no_memory = f.way == Way::InPlace && (f.pass_has_no_memory || f.passes_dropped);
	if (no_memory && !(f.takes && f.fits)) return {Writer::PlainScale, true, f.guides};
	c.guides = f.guides;
	if (!f.takes || !f.fits) {
		if (packet) c.writer = Writer::PlainScale;
		return c;
	}
	c.writer    = Writer::Upscaler;
	c.drop_pass = f.way == Way::LastPass || (!packet && !f.pass_must_run) || no_memory;
	return c;
}
} // namespace

PICTURE_TEST(WriterTable) {
	const struct {
		const char*  what;
		WriterFacts  f;
		WriterChoice want;
	} rows[] = {
	    {"nobody is there: the game's pass", {.way = Way::InPlace}, {Writer::Game}},
	    {"the same with guides", {.way = Way::InPlace, .guides = true}, {Writer::Game, false, true}},
	    {"the upscaler replaces the pass", {.way = Way::InPlace, .takes = true, .fits = true}, {Writer::Upscaler, true}},
	    {"both run, to compare", {.way = Way::InPlace, .takes = true, .fits = true, .pass_must_run = true}, {Writer::Upscaler, false}},
	    {"an image does not fit", {.way = Way::InPlace, .takes = true, .guides = true}, {Writer::Game, false, true}},
	    {"the game's upscaler has no memory", {.way = Way::InPlace, .pass_has_no_memory = true}, {Writer::PlainScale, true}},
	    {"it has none, and the upscaler is there", {.way = Way::InPlace, .takes = true, .fits = true, .pass_has_no_memory = true}, {Writer::Upscaler, true}},
	    {"the same, taken, but an image does not fit", {.way = Way::InPlace, .takes = true, .pass_has_no_memory = true}, {Writer::PlainScale, true}},
	    {"its earlier passes did not run, and the upscaler is gone", {.way = Way::InPlace, .guides = true, .passes_dropped = true}, {Writer::PlainScale, true, true}},
	    {"both were to run, and it cannot", {.way = Way::InPlace, .takes = true, .fits = true, .pass_has_no_memory = true, .pass_must_run = true},
	     {Writer::Upscaler, true}},
	    {"the last pass is never lost", {.way = Way::LastPass, .pass_has_no_memory = true}, {Writer::Game, false}},
	    {"a TAA before a last pass", {.way = Way::HandOver, .takes = true, .fits = true}, {Writer::LaterPass, true}},
	    {"it has to stay", {.way = Way::HandOver, .takes = true, .fits = true, .game_resolves = true}, {Writer::LaterPass, false}},
	    {"the last pass could not take it", {.way = Way::HandOver, .takes = true, .guides = true}, {Writer::Game}},
	    {"the last pass", {.way = Way::LastPass, .takes = true, .fits = true, .guides = true}, {Writer::Upscaler, true, true}},
	    {"the last pass with the game's scene", {.way = Way::LastPass, .guides = true}, {Writer::Game, false, true}},
	    {"a packet", {.way = Way::Packet, .takes = true, .fits = true}, {Writer::Upscaler, false}},
	    {"a packet nobody else can serve", {.way = Way::Packet, .pass_has_no_memory = true}, {Writer::PlainScale, false}},
	    {"a packet that is scaled plainly, with guides", {.way = Way::Packet, .guides = true}, {Writer::PlainScale, false, true}},
	    {"a packet that does not fit", {.way = Way::Packet, .takes = true, .guides = true}, {Writer::PlainScale, false, true}},
	};
	for (const auto& row: rows) {
		if (ChooseWriter(row.f) != row.want) std::printf("  %s\n", row.what);
		CHECK(ChooseWriter(row.f) == row.want);
	}
}

PICTURE_TEST(WriterEveryCombination) {
	for (unsigned way = 0; way < 4; way++) {
		for (unsigned bits = 0; bits < 128; bits++) {
			const auto  bit = [bits](unsigned i) { return (bits >> i & 1u) != 0; };
			WriterFacts f {static_cast<Way>(way), bit(0), bit(1), bit(2), bit(3), bit(4), bit(5), bit(6)};
			CHECK(ChooseWriter(f) == Reference(f));
			// Whatever the facts: a pass is dropped only when something else writes, now or at the last pass.
			const auto c = ChooseWriter(f);
			CHECK(!c.drop_pass || c.writer != Writer::Game);
			CHECK(f.way != Way::InPlace || !(f.pass_has_no_memory || f.passes_dropped) || c.drop_pass);
			CHECK(f.way != Way::Packet || c.writer != Writer::Game);
		}
	}
}

PICTURE_TEST(WriterAdmission) {
	const AdmissionFacts good {.chosen = true, .checked = true, .run = kRunning};
	CHECK(Admit(good) == Admission::Takes);
	const auto with = [&good](auto change) {
		AdmissionFacts f = good;
		change(f);
		return Admit(f);
	};
	CHECK(with([](auto& f) { f.chosen = false; }) == Admission::No);
	CHECK(with([](auto& f) { f.checked = false; }) == Admission::No);
	CHECK(with([](auto& f) { f.in_window = false; }) == Admission::No);
	CHECK(with([](auto& f) { f.size_fits = false; }) == Admission::TooLarge);
	CHECK(with([](auto& f) { f.in_window = f.size_fits = false; }) == Admission::No); // (in the game's turn no larger images are asked for)
	for (const auto phase: {Upscale::Phase::Starting, Upscale::Phase::Draining, Upscale::Phase::Stopping, Upscale::Phase::Failed}) {
		CHECK(with([phase](auto& f) { f.run.phase = phase; }) == Admission::No);
	}
}

PICTURE_TEST(WriterAdmissionStarts) {
	AdmissionFacts f {.chosen = true, .checked = true, .run = {}};
	CHECK(Admit(f) == Admission::Starts);
	f.starts_later = true;
	CHECK(Admit(f) == Admission::No);
	f.starts_later = false;
	// Nothing is started that would not be used.
	for (auto change: {+[](AdmissionFacts& a) { a.chosen = false; }, +[](AdmissionFacts& a) { a.checked = false; },
	                   +[](AdmissionFacts& a) { a.run.phase = Upscale::Phase::Failed; }}) {
		AdmissionFacts g = f;
		change(g);
		CHECK(Admit(g) == Admission::No);
	}
}
