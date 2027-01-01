// Which image options a game offers: one pure function from what the title can do (TitleCaps), what the player chose (ImageSettings), the display and
// the memory budget to a Plan: for every row of the catalog whether it shows, when a change takes effect, and for every option whether it can be
// chosen, or the reason why not (the codes: optionRows.h).
//
// A row whose options make no sense in a state is hidden. An option that another row blocks stays, greyed, and its reason names that row.
// One that is off for nothing but other choices (OptionState::unusable is empty) is kept in the menu file and does nothing until they allow it.
// An option that can be chosen may carry a note, a code from the same list ("untested": the upscaler profile was not checked on this title ID),
// or a cause with its detail (Because::QssrUntested).
//
// It decides what the Home menu and Decky's game page offer, not what runs: the engine applies rules of its own (nativeUpscaler.cpp,
// pssrUnlockInstall.h, the run script), which the rules here must agree with.
#pragma once
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/optionRows.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/memory/room.h"
#include "loader/renderResolution.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Picture::Control {

// How the title's render size can be chosen (loader/): not at all, by the live scale, a table of sizes, a step of one, the size of a graphics
// mode, the bounds of its dynamic resolution, or one of its fixed tiers. (The Home menu's RrBackend, in its order.)
enum class Backend : uint8_t { None, Live, Table, Step, Mode, Bounds, Tier };

// What this title can do here, as found at start. "Profile": the upscaler profile of this executable.
struct TitleCaps {
	std::string title_id;

	Backend backend             = Backend::None;
	bool    backend_live        = false; // it changes the size during play (with the upscaler in use)
	bool    backend_unavailable = false; // it was made for another version of the game
	bool    preset_rows         = false; // without a backend: patches that set a render height at the next start
	int     ps5_h               = 0;     // the render height as on a PS5, now (0: not known)
	bool    size_by_packets     = false; // the game's PSSR runs: its packets say the render size, and neither a backend nor ps5_h is taken for it
	bool    size_moves          = false; // with that: some packets are smaller
	std::vector<int> render_heights;     // the heights that Fixed offers

	bool        profile            = false;
	bool        profile_untested   = false; // not checked on this title ID (another region's copy)
	bool        despeckle_route    = false; // the clean-up of black specks applies (NativeUpscaler::DespeckleApplies)
	bool        tone_table         = false; // the pass that makes the game's tone table is known (NativeUpscaler::ToneCurveOffered)
	bool        own_fsr3           = false; // the game upscales with FSR 3 of its own, and tells it how much to sharpen (NativeUpscaler::GameSharpens)
	bool        own_stretches      = false; // the game's own TAA does not upscale: its last pass stretches the picture (NativeUpscaler::GameStretches)
	std::string own_upscaler;               // the name of the game's own: "TAA (game)" (NativeUpscaler::GameUpscalerLabel); empty: not known
	bool        sdr_composite_only = false; // Kyty's upscalers have no HDR pass here (upscale_composite.hdr)
	std::array<bool, static_cast<size_t>(UpscalerKind::Count)> library_missing {}; // by upscaler: its own is not on this PC (Upscale::LibraryMissing)
	bool        built_at_start     = false; // one of them that is built on this PC (Upscale::Library::BuiltHere) is so at the next start of the game, once it is chosen
	std::string not_built_why;              // not so: the reason code; "": that its files are missing
	bool        vulkan_built       = true;  // what it needs on Vulkan is there too
	std::string hlx_missing;                // HLX could not be set up: the run script's reason code
	bool        hlx_backend_row    = false; // the HLX helper has its Vulkan route
	// One that works in the game's own frame (Upscale::Server::InFrame):
	bool        in_frame_on       = false; // its switch: without it the row does not have it
	int         render_now_h = 0;          // the height in use, of a size that is set in play (0: not known)
	Cause       in_frame_place;            // why this start of the game has no place for it (Run::Choices::NoPlaceInFrame); None: it has
	Cause       in_frame_copy;             // what is the matter with its library (AgainstInFrame)
	std::string in_frame_untested;         // the version of its library, where nobody has tested that with Kyty
	uint32_t    in_frame_last_pass = 0; // its place is the game's last pass, which takes a scene of this format: with images of Kyty's (LastPassImagesMiB), and only in HDR
	bool        picks_upscaler    = false; // on the game's PSSR path Kyty picks one where the player has chosen none (control/upscalerPick.h)

	int              output_h = 2160;            // the title's output height
	int              pass_output_h = 0;          // what a Kyty upscaler makes here whatever `output` says: it takes the place of a pass that writes this height. 0: not so
	std::vector<int> outputs_kyty;               // output heights a Kyty upscaler takes here (of RenderResolution::kReducedOutputs)
	std::vector<int> outputs_game;               // output heights checked with the game's own upscaler (1080)
	bool             output_live        = false; // the engine takes it: the size changes during play, at once
	bool             output_apply       = false; // Kyty's upscalers take another one during play: they start again for it, so with Apply
	bool             output_caps_render = false; // the engine keeps the render size at or below the output (loader/renderDrsBounds)

	bool pssr_path = false; // the executable has a PSSR path that Kyty opens (loader/pssrUnlock.h)
	int  pssr_mib  = 0;     // what the game allocates for the PSSR library on it (PssrUnlock::BlocksMiB)
	bool pssr_live = false; // and the live render scale works on it
	bool pssr_runs = false; // it is open in this start

	bool fg_guides       = false; // the profile gives depth and motion
	bool fg_dynamic_only = false; // the profile takes only the dynamic cadence
	bool hudless         = false; // the profile gives a frame without the HUD
	// What each mode asks for when it starts, the guide buffer with it: the figures of framegen/stage.h, no measured ones. -1: not known.
	std::array<int, static_cast<size_t>(FrameGenMode::Count)> framegen_mib = [] {
		std::array<int, static_cast<size_t>(FrameGenMode::Count)> none;
		none.fill(-1);
		none[0] = 0; // (Off)
		return none;
	}();
	// By generator: the files of its own (FrameGen::Description::own_files) are on this PC. One that nobody has looked for counts as missing.
	std::array<bool, std::size(FrameGen::kGenerators)> files_there {};
	bool helix_full_there = false; // so is what HelixSR needs for pictures of the full size
	bool mako_program    = false; // MAKO FG's own program is on this PC
	bool mako_at_start   = false; // MAKO FG was chosen at start: its program can run only then
	bool mako_live       = false; // Kyty's MAKO runtime can start during play
	bool mako_dynamic    = false; // and runs at the dynamic cadence
	bool lsfg_live       = false; // LSFG can start during play

	bool pro_mode_ok = false; // PS5 Pro mode starts a game on the native path (none yet)

	// The render height is the most that the game goes to, not the one it always has.
	[[nodiscard]] bool RendersUpTo() const { return size_by_packets ? size_moves : backend == Backend::Table || backend == Backend::Step || backend == Backend::Bounds; }
	// Without an upscaler profile Kyty's upscalers run on the game's PSSR path or not at all.
	[[nodiscard]] bool PssrOnly() const { return pssr_path && !profile; }
	// Another output counts for the upscaler that runs in this start, not only in the next one.
	[[nodiscard]] bool OutputInPlay() const { return output_live || output_apply; }
};

// The player's choices, and what follows from them.
struct ImageSettings {
	RenderResolution::Choice render {};    // Default shows as Game
	int                      render_h = 0; // the height the choice comes to (0: not known)
	bool                     render_follows = false; // it is a title default's share of the output: another "Upscale to" brings another height

	UpscalerKind upscaler   = UpscalerKind::Game;
	bool     picked     = false; // `upscaler` is Kyty's pick, and nobody's choice
	Source   source     = Source::Standard;
	int      sharpen    = -1; // a step (optionValues.h)
	int      despeckle  = 1;  // 0 off, 1 specks, 2 specks and glints
	int      tone_curve = 0;  // control/settings.h, ToneCurve
	FrameGenMode framegen   = FrameGenMode::Off;
	int      output     = 0;  // 0 the title's, 1800, 1440, 1080
	int      fps_cap    = -1; // -1 the game's, 0 every refresh, 1 every 2nd, 2 every 3rd, 3 (kCap40) 40 frames a second, 4 (kCapUnlocked) up to 120
	bool     hlx_vulkan = false;
	bool     helix_full = false; // HelixSR makes its pictures at the frame's size, not at half of it

	bool mako_kyty       = true; // Kyty's runtime (false: MAKO FG's own program)
	bool mako_flow       = true; // with it: FSR 3 optical flow (false: the title's motion vectors)
	bool real_draw_ahead = true;
	bool mako_hud_mask   = true;
	bool real_pace_lead  = true;

	bool     pro_mode = false;
	unsigned env_set  = 0; // the rows the env file sets (EnvSetRows): greyed, it wins
};

// What the cap "Unlocked" comes to now, chosen or not: up to 120 beside the title's 60 vblanks, or what is in the way (Vrr::UnlockedActs).
enum class Unlocked : uint8_t {
	Screen,     // no 120 Hz screen, or not known
	Output,     // the title's output is set to a lower rate by hand
	OwnRate,    // the title has 120 vblanks itself, or beside a headset's port
	FrameLimit, // (from here on the screen can do it)
	FlipGroup,  // another port's flips go out with the TV's
	FrameGen,
	Acts
};

// The display, and what the title has asked of it so far: both change during play.
struct DisplayState {
	bool hdr        = false;
	int  refresh_hz = 0;     // the rate the title has: 60, 120 in its 120 Hz mode, or one set by hand; 0: not known
	int  own_cap    = -1;    // the cap the title set itself, as ImageSettings::fps_cap; -1: none so far
	// At a fixed refresh rate and with KYTY_FRAMEGEN_PACE=0 frame generation at 2x lets the game's next frame wait for the one it shows.
	bool game_waits = false;
	// The game's time step follows the cap (loader/timeStep.h): no cap makes it run too fast.
	bool keeps_speed = false;
	bool takes_40    = false; // the screen can show 40 frames a second evenly though the title's vblanks cannot count them (Vrr::Takes40)
	Unlocked unlocked    = Unlocked::Screen;
	int      pictures_hz = 0; // the most pictures a second that get to the screen, with a frame limit (Vrr::PictureHz); 0: not known
};

// What the game leaves for Kyty's additions now. Not a number of the game: it changes with the scene, the settings and the system beside it, so it has
// to be read (run/menuRoom.h). An upscaler or frame generation without room waits, and starts by itself, so it turns none of them off, but for an upscaler that would live inside Kyty. The player reads that before, by the
// rule the start itself goes by (Upscaler::RoomFor, framegen/stage; optionRoom.h).
struct Sizes { // what an upscaler's memory is counted by
	int render_h = 2160, output_h = 2160;
};
struct MemBudget {
	int  budget_mib = -1; // < 0: not known. For all of them together, with an upscaler of Kyty's: what they hold already is in it
	int  own_mib    = 0;  // of that, what the game's own upscaler has: not there for the others when that one is chosen
	Sizes now {};                 // of an upscaler that starts now. The rows may have other sizes for the next start
	Sizes staged {};              // ... once the Render resolution row is applied with it
	int   kept_output   = 0;      // "Upscale to" at which the game's render size makes an upscaler take the whole output (Choices::LinesWith), so any smaller one too; 0: none
	bool  render_counts = false;  // a height of that row is one of these sizes; elsewhere room is kept for the largest
	bool  fit           = true;   // KYTY_UPSCALER_FIT=0: no size counts
	std::array<Memory::Took, static_cast<size_t>(UpscalerKind::Count)> took {}; // by each upscaler, when it last ran here
	// What runs now, or starts: it fits, whatever is left beside it.
	UpscalerKind upscaler = UpscalerKind::Game;
	FrameGenMode framegen = FrameGenMode::Off;
};

struct OptionState {
	bool        ok = true;
	bool        hidden = false; // the row does not have it (its switch is off)
	std::string reason;    // why it is off (a code); empty when ok
	std::vector<std::string> memory {}; // what the memory there is now means for an option that is ok, or which sizes would make room for one that has none (codes); empty: nothing
	std::string note;      // a code on an option that is ok: shown with it, does not grey it
	int         mib  = -1; // what Kyty adds in all with this option (MiB); -1: nothing of its own, or a part is not measured
	When        when = When::Live;
	std::string unusable;  // why no other choice of the player's brings it back (a code), whatever `reason` says; empty: one does, or it is ok
};
struct Value { // a step of a row whose options are the title's (render_value, lowest): the caller fills them in
	std::string value, label;
};
struct RowPlan {
	bool                     visible  = false;
	When                     when     = When::Live;
	int                      selected = -1; // index of the chosen option; -1 for a row of Values
	std::string              reason;        // why the whole row is greyed (a code)
	std::vector<OptionState> options;       // one per option of the catalog
	std::vector<Value>       values;
};
struct Plan {
	std::array<RowPlan, kRowCount> rows {};
	std::vector<Fallback>          fallbacks; // what runs other than asked: the caller fills it in

	// What Kyty adds to the game's memory with these settings.
	int  upscaler_mib = 0, framegen_mib = 0, source_mib = 0, kyty_mib = 0; // (kyty_mib: the sum)
	bool mib_partial  = false;                                             // a part is not measured
	int  budget_mib   = -1;

	int output_h = 2160; // the upscaled picture's height

	[[nodiscard]] const RowPlan& Row(RowKey k) const { return rows[static_cast<size_t>(k)]; }
	[[nodiscard]] RowPlan&       Row(RowKey k) { return rows[static_cast<size_t>(k)]; }
};

// What one of Kyty's upscalers adds (MiB), as the menu says it; -1: not known.
int  UpscalerAddsMiB(const TitleCaps& caps, UpscalerKind upscaler, int render_h, int output_h, bool fit);
Plan Resolve(const TitleCaps& caps, const ImageSettings& want, const DisplayState& disp, const MemBudget& mem);

} // namespace Picture::Control
