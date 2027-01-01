// The player's choices: loaded once from the menu file and the environment, changed by the menu (desk.h) and by the render size the game itself takes;
// and the questions that they and the title answer together.
//
// The choices are one atomic word: any thread reads them whole, without a lock, and Change edits them whole. The automatic start and the last output
// seen are atomics as well. No lock but the one round the loading, which the first who needs the choices does.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/late.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/upscale/qssr/copyFacts.h"

namespace Picture::Run {

class Choices {
public:
	Choices(Title& title, const Emulator& emulator);
	Choices(const Choices&)            = delete;
	Choices& operator=(const Choices&) = delete;

	[[nodiscard]] Control::Choices Now() const { return choices_.Now(); }
	// What Kyty does at the game's upscaler: a diagnostic mode (KYTY_NATIVE_UPSCALER), else what the player's choice needs. FSR 3.1 in this process
	// is served as the helper's networks are: Mode::Hlx too.
	[[nodiscard]] Control::Mode Mode() const;
	[[nodiscard]] bool          Upscales() const { return Mode() == Control::Mode::Hlx; } // with an upscaler of Kyty's

	// ---- The start ----
	// What the menu file and the environment ask for, as far as it goes here; the first call does it. Not before the title's files are read.
	void Load();
	[[nodiscard]] bool Loaded() const { return start_.There() != nullptr; }
	// Whether Kyty knows this game's way to be upscaled, or to have frames made between; from then on the choices are loaded.
	bool                      Offered();
	Control::AutomaticStart&  Automatic() { return automatic_; }
	[[nodiscard]] Control::UpscalerKind StoodInFor() const { return stood_in_for_.load(); } // Control::Start::stood_in_for
	// Whether Kyty picks the upscaler where the player's cannot run or he has chosen none: on the game's PSSR path, which has none of the game's (Changes::Settle).
	[[nodiscard]] bool        Picks() const;
	// The player's choice, whatever runs. Game: none, or the game's own.
	[[nodiscard]] Control::UpscalerKind Chosen() const;
	// What the menu file keeps as his choice: it, where Kyty picks or a switch does not let it run, for that passes; else what runs, which his choice is set to.
	[[nodiscard]] Control::UpscalerKind Kept() const;
	void                      ForgetSwitchedOff() { switched_off_ = Control::UpscalerKind::Game; } // (he has chosen another)
	void                      PlayerChose(Control::UpscalerKind upscaler) { player_ = static_cast<int>(upscaler); } // (while Kyty picks)
	[[nodiscard]] bool        PlayerKnown() const { return player_ >= 0; }
	void                      ForgetStandIn() { stood_in_for_ = Control::UpscalerKind::Game; }
	// Upscale::LibraryMissing. Looked for once a run: the run script unpacks before the game.
	[[nodiscard]] bool        LibraryMissing(Control::UpscalerKind upscaler) const;

	// ---- Changes ----
	template <class F>
	void Change(F change) { choices_.Change(change); } // PlayerChoices::Change
	// The sizes in the game's table of modes (Title::Written), with the level that follows from them. One step: the frames and the menu's changes both take it.
	bool TakeWritten();             // others were written in play. True: the level is another one now
	bool FollowWritten(int seen);   // a frame came at that level. True: it is the other mode's, and in use now
	void RenderAt(int level); // the title was seen rendering at this level: the size Kyty counts on, until the player asks for another
	// The Sharpening row to whoever sharpens: a Kyty upscaler does it itself (`sharpness`, in its frame message), else CAS after the game's.
	void        PassSharpenOn();
	static void SayOnlyDynamic(Control::FrameGenMode asked); // that it runs at the dynamic cadence, which is not the one of `asked`

	// ---- With what the title is ----
	[[nodiscard]] Control::ChangeFacts Facts() const; // for Control::ChangeTo and the like
	[[nodiscard]] bool                 UpscalesAtLastPass() const; // the upscaler works there, not at the TAA
	// One that works in the game's own frame (Upscale::Server::InFrame) takes the place of a PSSR packet, or makes the picture for a last pass whose TAA Kyty knows
	// exactly. Why it can do neither with the choices of now; None: it can.
	[[nodiscard]] Control::Cause       NoPlaceInFrame() const;
	// The same for its library: Kyty's copy, its checks, and how the last run with it ended. Not on RECORD, which goes by copy_off_ (Mode).
	[[nodiscard]] Control::Cause       AgainstInFrame() const;
	[[nodiscard]] std::string          UntestedInFrame() const; // the version of its library, where nobody has tested that with Kyty
	void                               CopyIs(const Upscale::Qssr::CopyFacts& facts); // told at the start of the game (run/start.h, TakeQssr)
	[[nodiscard]] Control::Cause       Against(Control::UpscalerKind upscaler) const; // why it cannot start in this run: all that is known before it is tried. Not on RECORD
	// The run that did not end in order after which it may start all the same: "" for none, the player's word (TryAgain) or KYTY_QSSR_AGAIN.
	[[nodiscard]] std::string          Although() const;
	void                               TryAgain();
	void                               InFrameRan() { in_frame_ran_ = true; } // it has started in this run
	// That word where it still counts, for the menu file and the next start: until it has run, or another run did not end in order.
	[[nodiscard]] std::string          AlthoughKept() const;
	// Such a one at a last pass that shows SDR: how those colours are encoded is not something it can be told yet.
	[[nodiscard]] bool                 RefusesSdr() const;
	// The height of the picture that Kyty's upscaler would make with these settings, as far as the game's frames have shown their output; 4K where none has come.
	// What a start lays its images out for is the word on it (Upscaler::MakeRoom): this is for the time before a frame.
	[[nodiscard]] int                  LinesWith(const Control::Settings& s) const;
	// ... and with the one it would be laid out to take: a size that is fixed, else the largest there is, for the game may go to it.
	[[nodiscard]] Control::Sizes       SizesWith(const Control::Settings& s) const;
	// Whether a height of the Render resolution row, applied now, is that size: the table is mapped, or the upscaler follows the game to it (Frames::FollowRenderSize).
	[[nodiscard]] bool                 RowSizesUpscaler() const { return title_.Profile().render_sizes || title_.FollowsSize() || title_.WritesInPlay(); }
	// On the packets' route: the game's pictures are, or have just been, larger than the "Upscale to" of `of`, so the upscaler makes the whole output with it
	// (Upscale::OutputNote::KeptForRender). It is said of these choices alone: another size, of the picture or of the render size, is tried anew. Who says it takes it back
	// too (Upscaler::OutputFreed).
	void                               OutputKept(const Control::Settings& of, bool kept);
	[[nodiscard]] bool                 KeepsOutput(const Control::Settings& s) const;
	// The height that the game's own upscaling pass writes, where Kyty's takes that pass's place and "Upscale to" therefore changes nothing: the pass writes less than 4K.
	// 0: another way, or no frame has shown it yet.
	[[nodiscard]] int                  PassLines() const;
	[[nodiscard]] bool                 TableMapped() { return Offered() && title_.Profile().render_sizes; }
	[[nodiscard]] int                  LevelOf(Titles::Preset preset) const; // kNoLevel: dynamic. Relative to the present upscaler's output
	[[nodiscard]] int                  RestartForSize() const; // Titles::RestartForSize; 0 for a title without such presets
	// "Upscale to" below 4K is chosen, and nothing fixes a render size that would leave room for it: the picture is written at the game's size, which is another
	// one. Only once a frame has shown that.
	[[nodiscard]] bool                 OutputUnused() const;

	// ---- The game's output, as its frames have it ----
	void               OutputIs(Size size) { output_.store((size.w << 16u) | (size.h & 0xffffu)); }
	[[nodiscard]] Size LastOutput() const; // {0, 0}: not seen yet
	[[nodiscard]] Size Output() const;     // 4K then
	[[nodiscard]] Size Target() const;     // that of the upscaler: "Upscale to" with a fixed size at 4K, else the game's

private:
	[[nodiscard]] Control::Start    LoadNow();
	[[nodiscard]] bool              AtLastPassWith(const Control::Settings& s) const;
	[[nodiscard]] Control::Settings Sized(Control::Settings s) const;

	Title&                   title_;
	std::mutex               written_; // TakeWritten, FollowWritten
	const Emulator&          emulator_;
	Control::PlayerChoices   choices_;
	Control::AutomaticStart  automatic_;
	std::atomic<Control::UpscalerKind> stood_in_for_ {Control::UpscalerKind::Game};
	std::atomic<Control::UpscalerKind> switched_off_ {Control::UpscalerKind::Game}; // Control::StartChoices::refused, his choice all the same
	std::atomic<uint32_t>    output_ {0}; // (w << 16) | h
	struct SizeChoice {
		int         level, output_h;
		friend bool operator==(const SizeChoice&, const SizeChoice&) = default;
	};
	std::atomic<SizeChoice>  kept_ {}; // OutputKept; all 0: nothing ("Upscale to" is 0 for 4K, which nothing keeps)
	std::atomic<int>         player_ {-1}; // his choice while Kyty picks; < 0: not taken from the start yet
	mutable std::mutex       copy_mutex_; // for what follows
	Upscale::Qssr::CopyFacts copy_;
	bool                     tried_again_ = false;
	std::atomic<bool>        in_frame_ran_ {false};
	std::atomic<bool>        copy_off_ {true}; // AgainstInFrame has something
	Late<Control::Start>     start_;
	mutable std::array<Late<const bool>, static_cast<size_t>(Control::UpscalerKind::Count)> library_missing_;
};

} // namespace Picture::Run
