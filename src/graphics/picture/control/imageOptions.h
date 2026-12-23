// Which image options a game offers: one pure function from what the title can do (TitleCaps), what the player chose (ImageSettings), the display and
// the memory budget to a Plan: for every row of the catalog whether it shows, when a change takes effect, and for every option whether it can be
// chosen, or the reason why not (the codes: optionRows.h).
//
// A row whose options make no sense in a state is hidden. An option that another row blocks stays, greyed, and its reason names that row.
// An option that can be chosen may carry a note, a code from the same list ("untested": the upscaler profile was not checked on this title ID).
//
// It decides what the Home menu and Decky's game page offer, not what runs: the engine applies rules of its own (nativeUpscaler.cpp,
// pssrUnlockInstall.h, the run script), which the rules here must agree with.
#pragma once
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/optionRows.h"
#include "graphics/picture/control/optionValues.h"
#include "loader/renderResolution.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Picture::Control {

// The render-size backends (the Home menu's RrBackend, in its order).
enum class Backend : uint8_t { None, Live, Table, Step, Mode, Bounds, Tier };

struct TitleCaps {
	std::string      title_id;
	Backend          backend             = Backend::None;
	bool             backend_unavailable = false; // another version than the one the backend's controls were found in
	bool             backend_live        = false; // the backend changes the size during play (with the upscaler in use)
	bool             profile             = false; // an upscaler profile for this executable (the upscaler rows)
	bool             profile_untested    = false; // that profile was not checked on this title ID (run script KYTY_MENU_PROFILE_UNTESTED)
	bool             despeckle_route     = false; // the composite route's scene clean-up applies (NativeUpscaler::DespeckleApplies)
	std::vector<int> outputs_kyty;                // output heights a Kyty upscaler takes here (1800, 1440)
	std::vector<int> outputs_game;                // output heights checked with the game's own upscaler (1080)
	bool             output_live        = false;  // the Upscale to row applies while the game runs (the engine's own target)
	int              output_now         = 0;      // output_live: the size the engine writes at now; it goes on under a size not taken here
	bool             output_caps_render = false;  // the engine keeps the render size at or below the output chosen
	                                              // (loader/renderDrsBounds' upscale target): never "below_render"
	bool             pssr_path       = false;     // the executable has a PSSR path Kyty opens (loader/pssrUnlock.h)
	bool             pssr_live       = false;     // and the live render scale runs on it (KYTY_PSSR_LIVE, LiveRenderScale::Pssr)
	bool             fg_guides       = false;     // the profile gives depth and motion (FSR 3 frame generation, MAKO FG in Kyty)
	bool             hudless         = false;     // the profile gives a HUD-less frame (MAKO FG's HUD mask)
	bool             mako_package    = false;     // the MAKO FG program or model package is on this PC
	bool             mako_program    = false;     // MAKO FG's own program is on this PC (KYTY_MAKO_FG_HOST, or downloaded)
	bool             mako_at_start   = false;     // KYTY_FRAMEGEN=mako at start (MAKO FG's own program can run only then)
	bool             mako_live       = false;     // MAKO FG can start during play: Kyty's MAKO runtime and a title profile (G67)
	bool             mako_dynamic    = false;     // this Kyty runs MAKO FG at the dynamic cadence (KYTY_MAKO_DYNAMIC; gaps.md G52)
	bool             fg_dynamic_only = false;     // the profile sets framegen_cadence: dynamic_only (none today; G37)
	bool             hlx_full        = true;      // HLX FSR 4.1.2 Full's DLL is in the HelixSR release
	bool             hlx_dlss        = true;      // HLX DLSS's network is built on this PC (dlls/hlx-dlss/helixsr.dll)
	std::string      hlx_missing;                 // the run script could not set HLX up: its reason code (KYTY_HLX_MISSING)
	bool             own_stretches      = false;  // the game's own TAA does not upscale: its last pass stretches the picture (NativeUpscaler::GameStretches)
	bool             sdr_composite_only = false;  // the profile's composite route has no HDR pass (upscale_composite.hdr)
	bool             hlx_backend_row = false;     // the HLX helper has its Vulkan route (the HLX DLSS backend row)
	bool             preset_rows     = false;     // no backend, but render preset patches for the next start (gaps.md G15)
	int              ps5_h           = 0;         // the game's own render height now (0 unknown)
	int              output_h        = 2160;      // the title's output height
	bool             pro_mode_ok     = false;     // PS5 Pro mode (--trinity) started a game on the native path: none yet (G28)
};

struct ImageSettings {
	RenderResolution::Choice render {};       // Default shows as Game
	int                      render_h  = 0;   // the height the choice comes to (0 unknown)
	Upscaler                 upscaler  = Upscaler::Game;
	Source                   source    = Source::Standard;
	int                      sharpen   = -1;  // -1 Game, 0 Off, 1..10
	int                      despeckle = 1;   // 0 off, 1 specks, 2 specks and glints
	FrameGen                 framegen  = FrameGen::Off;
	int                      output    = 0;   // 0 the title's (4K), 1800, 1440, 1080
	int                      fps_cap   = -1;  // -1 the game's, 0 every refresh, 1 every 2nd, 2 every 3rd
	bool                     hlx_vulkan = false;
	bool                     fit        = false; // KYTY_UPSCALER_FIT
	// The MAKO FG variant row (makoVariant.h): flow = kyty && flow, game = kyty && !flow, program = !kyty.
	bool                     mako_kyty       = true; // Kyty's runtime (false: MAKO FG's own program)
	bool                     mako_flow       = true;  // with Kyty's runtime: FSR 3 optical flow (false: the title's motion vectors)
	bool                     mako_draw_ahead = true; // KYTY_MAKO_FG_DRAW_AHEAD, _HUD_MASK, _PACE_LEAD (on by default)
	bool                     mako_hud_mask   = true;
	bool                     mako_pace_lead  = true;
	bool                     pro_mode        = false; // KYTYPS5_TRINITY=1 (the env file; Pro console mode row)
	unsigned                 env_set    = 0;  // bit (1 << RowKey): the env file sets that row (greyed, it wins)
};

struct DisplayState {
	bool hdr        = false;
	int  refresh_hz = 0; // 0: not known (the status line names the cap in words)
};

struct MemBudget {
	int budget_mib = -1; // what the title leaves for Kyty's additions; < 0: not known (no memory rule)
};

struct OptionState {
	bool        ok = true;
	std::string reason;          // a code (above); empty when ok
	std::string note;            // a code (above) on an option that is ok: shown with it, does not grey it (untested)
	int         mib  = -1;       // Kyty's additions with this option (upscaler, source, framegen, output rows); -1 none
	When        when = When::Live;
};
struct Value { // a step of a row whose options are the title's (render_value, lowest): filled by the caller
	std::string value, label;
};
struct RowPlan {
	bool                     visible  = false;
	When                     when     = When::Live;
	int                      selected = -1; // index of the chosen option (rows with catalog options)
	std::string              reason;        // the whole row: set_by_env, no_hook (another version)
	std::vector<OptionState> options;       // one per catalog option
	std::vector<Value>       values;        // render_value, lowest
};
struct Plan {
	std::array<RowPlan, kRowCount> rows {};
	std::vector<Fallback>          fallbacks; // what runs other than asked (the caller fills it: KYTY_FALLBACKS, Fallbacks())
	int  upscaler_mib = 0, framegen_mib = 0, source_mib = 0; // Kyty's additions for the settings (known parts)
	int  kyty_mib     = 0;
	bool mib_partial  = false; // a part is not measured
	int  budget_mib   = -1;
	int  output_h     = 2160;  // the upscaled image's height
	[[nodiscard]] const RowPlan& Row(RowKey k) const { return rows[static_cast<size_t>(k)]; }
	[[nodiscard]] RowPlan&       Row(RowKey k) { return rows[static_cast<size_t>(k)]; }
};
Plan Resolve(const TitleCaps& caps, const ImageSettings& want, const DisplayState& disp, const MemBudget& mem);

} // namespace Picture::Control
