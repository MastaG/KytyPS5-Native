// Every environment switch of the upscaler, read once at the start of the process and handed down as values: the lower layers read none.
//
// Grouped by who gets them. A comment names the variable, then what it does; the value beside the field is the one without it. What a player
// chooses is in StartChoices (settings.h); the rest is for tests and for finding out about a title.
#pragma once
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/imageOptionsCatalog.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/titles/drsWatch.h"
#include "graphics/picture/upscale/helperProcess.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace Picture::Control {

// KYTY_NATIVE_UPSCALER. The three in the middle replace the player's choice and only show that images are read and written right.
enum class Mode {
	Off,
	Probe,       // copy the inputs out, change nothing
	Roundtrip,   // copy the game's result out and back
	Passthrough, // write the colour input as the result
	Hlx,         // an upscaler runs. As a switch: HLX FSR 4 is the choice at the start
};
const char* Name(Mode mode); // for log lines

struct TitleSwitches {
	std::string profile;         // KYTY_UPSCALER_PROFILE: this title's profile; without it there is none, and no upscaler
	std::string profile_folder;  // KYTY_UPSCALER_PROFILE_DIR, KYTYPS5_UPSCALER_PROFILE_DIR: where tools/upscaler-scan leaves them;
	                             // else ~/.config/KytyPS5-Native/upscaler-profiles
	// Files; without these they are beside the profile. An empty name: none.
	std::optional<std::string> calibration;     // KYTY_UPSCALER_CALIBRATION: the measurement of the game's TAA
	std::optional<std::string> runtime_results; // KYTY_UPSCALER_RUNTIME_RESULTS: what the input check found
	std::string start_plan;                // KYTY_RENDER_PRESET_PATCH: the render size plan of this start (titles/startPlan.h)
	bool        start_plan_scaled = false; // KYTY_RENDER_PRESET_SCALED=1: that plan was made for the output of this start, not for 4K
	bool        written_size      = false; // KYTY_UPSCALER_RR_COMPOSITE=1: the render mode table's size counts as a start preset (WrittenSize)
	bool        player_preset     = false; // KYTY_RENDER_PRESET_PLAYER=1: the start preset is applied whichever upscaler is chosen
	bool        slow_reads        = false; // KYTY_UPSCALER_PROCMEM: guest reads may fall back to /proc/self/mem (GuestBacking)
};

struct HelperSwitches {
	Upscale::HelperPaths    paths;                 // KYTY_HLX_HOME, KYTY_HLX_PROTON, XDG_RUNTIME_DIR, KYTY_HLX_SOCKET
	std::optional<uint32_t> flags;                 // KYTY_NATIVE_UPSCALER_HLX_FLAGS: FidelityFX's creation flags, instead of ours
	bool                    prerecord     = false; // KYTY_HLX_PRERECORD=1: the helper records a frame before its input is there
	bool                    early_start   = false; // KYTY_HLX_EARLY_START=1: and submits it at once, to wait for that input on the GPU
	bool                    early_release = false; // KYTY_HLX_EARLY_RELEASE=1: the game's work behind the frame is let go at its submission
	bool                    defer_free    = true;  // KYTY_HLX_DEFER_FREE=0: shared images are freed a second after their last use, not when the GPU has proven it
	bool                    realtime      = false; // KYTY_HLX_RT=1: the thread that hands frames over runs SCHED_FIFO
	bool                    vulkan        = false; // KYTYPS5_HLX_BACKEND, KYTY_HLX_BACKEND=vulkan: HLX DLSS without vkd3d
	bool                    fit_images    = true;  // KYTY_UPSCALER_FIT=0: images as large as the title may need, not as the frame needs
	bool                    patient       = true;  // KYTY_HLX_PATIENCE=0: an upscaler ends at its first late answer, also when its program lives, and does not come back
	bool                    room_guard    = true;  // KYTY_HLX_MEMORY_GUARD=0: an upscaler starts even where it does not fit, and stays when the system runs short
};

struct GameFsr3Switches {
	bool lend_memory = true; // KYTY_NATIVE_UPSCALER_RECLAIM=0: its working memory stays while Kyty's upscaler runs. So it does without `skip`
	bool skip        = true; // KYTY_NATIVE_UPSCALER_SKIP_FSR3=0: it runs all the same, underneath
};

struct TaaSwitches {
	bool     early_guides  = true;  // KYTY_HLX_EARLY_GUIDES=0: depth and motion are copied at the last pass, not at the TAA
	bool     keep_always   = false; // KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1: the game's TAA runs, the upscaler takes its result
	bool     keep_by_pass  = false; // KYTY_UPSCALER_KEEP_TAA_HASHES=1: the same while one of the profile's passes runs
	bool     follow_size   = true;  // KYTY_UPSCALER_LIVE_FOLLOW=0: another render size than the preset's is not followed
	bool     any_size      = true;  // KYTY_UPSCALER_ANY_SIZE=0: before the last pass only at a render size that is a step of 128x72 (titles/renderSize.h)
	bool     exact_inputs  = true;  // KYTY_UPSCALER_EXACT_INPUTS=0 (or its former name, below): no mask, no live camera and looser checks on the route before the last pass
	bool     steady_effects = true; // KYTY_UPSCALER_EFFECTS_FROM_TAA=0: the game's TAA is dropped, and its glow is made from the raw scene (adapters/composite/effectsPass.h)
	bool     jitter_order  = true;  // KYTY_TAA_JITTER_ORDER=0: the game's own order of its jitters stays (loader/taaJitterOrder.h)
	uint32_t jitter_round  = 0;     // KYTY_TAA_JITTER_ROUND=1..72, for a trial: so many steps in that order, whatever the sizes; 0: by them (adapters/taa/jitterRound.h)
	bool     fade_pattern  = true;  // KYTY_FADE_PATTERN_ORDER=0: the pattern of see-through objects that fade stays in its place (loader/fadePattern.h)
	bool     noise_order   = true;  // KYTY_NOISE_ORDER=0: the title's noise changes in its own order (loader/noiseOrder.h)
	uint32_t glint_rank    = 0;     // KYTY_HLX_GLINT_RANK=1..4: the colour is capped at a pixel's n-th brightest neighbour; 0: not at all
	Size     jitter_measured_at {1920, 1080}; // KYTY_HLX_JITTER_CAL_SIZE=<w>x<h>: the render size the image-measured jitter scale is for
};

struct PssrSwitches {
	// KYTY_NATIVE_PSSR=probe|linear|hlx-hdr: what happens to the game's PSSR packets. KYTY_PSSR_BASE=1 alone is hlx-hdr.
	Adapters::Pssr::Mode mode           = Adapters::Pssr::Mode::Off;
	bool                 repair_shadows = false; // KYTY_PSSR_CB_SIL=1: checkerboard shadows at depth edges
	bool                 tonemap        = false; // KYTY_PSSR_TONEMAP_BRIDGE=1: HLX DLSS gets a compressed picture (adapters/pssr/packetCheck.h)
	bool                 live_fov       = true;  // KYTY_PSSR_FG_LIVE_FOV, set to anything but 1: the profile's field of view is
	                                             // taken, not the scene's own
};

struct FrameGenSwitches {
	bool     hudless_display = true;  // KYTY_FRAMEGEN_HUDLESS=0: no copy of the display before the game draws its UI there
	bool     memory_guard    = true;  // KYTY_FRAMEGEN_MEMORY_GUARD=0: it takes its memory unasked and does not pause for lack of it (framegen/stage.h)
	bool     trim_planes     = false; // KYTY_FRAMEGEN_TRIM_CAL_PLANES=1: no room for the TAA's measurement once that is done
	uint32_t mako_lines      = 0;     // KYTY_MAKO_FG_GUIDE_LINES=360..2160: the most lines of MAKO FG's guides; 0: as FSR 3's
};

enum class QssrResize : uint8_t { Kyty, Own };
struct QssrSwitches {
	bool        on    = Catalog::kQssrOn; // KYTY_QSSR; without it what beta/image-options.json says ("switches")
	bool        store = true;  // KYTY_QSSR_STORE=0: Kyty takes no copy of the library out of a game and uses none
	bool        pssr  = true;  // KYTY_QSSR_PSSR=0: not for the packets of a game's PSSR
	bool        taa   = true;  // KYTY_QSSR_TAA=0: not at the last pass of a game with a TAA
	QssrResize  resize = QssrResize::Own; // KYTY_QSSR_RESIZE=kyty: with "Upscale to" below the output Kyty stretches its picture, not a filter of its own
	bool        pick  = true;  // KYTY_QSSR_PICK=0: on a game's PSSR path nothing runs while the player has chosen no upscaler, and nothing takes the place of one that cannot run
	bool        meters = false; // KYTY_QSSR_AUTO_EXPOSURE=1, for a trial on the PSSR path: without the game's exposure image, it meters the picture itself
	std::string again;         // KYTY_QSSR_AGAIN=<time>: it starts although the run that began then did not end in order (the log has the time, event qssr_mark)
	std::string folder;        // of the copy: KytyPS5-Native/qssr in XDG_DATA_HOME, else in ~/.local/share. Empty: there is no such place
};

struct Diagnostics {
	double                                       ab_seconds = 0;     // KYTY_NATIVE_UPSCALER_AB: upscaled and not, in turns this long
	bool                                         stall      = false; // KYTY_NATIVE_UPSCALER_STALL=1: measure how long a frame waits at its gate
	std::string                                  dump_folder;        // KYTY_NATIVE_UPSCALER_DUMP_DIR: the copied images as files, too
	unsigned                                     dump_count = 0;     // KYTY_NATIVE_UPSCALER_DUMP_COUNT: of this many frames, at most 8
	std::string                                  dump_when;          // KYTY_NATIVE_UPSCALER_DUMP_WHEN: a file; none before it is there, it is removed, and each time that many
	unsigned                                     dump_every = 60;    // KYTY_NATIVE_UPSCALER_DUMP_EVERY: one frame in this many
	bool                                         fill_staging = false;   // KYTY_NATIVE_UPSCALER_STAGING_FILL: shows what no copy has written
	bool                                         fsr3_resources = false; // KYTY_NATIVE_UPSCALER_FSR3_RESOURCES: what the game's FSR 3 binds
	bool                                         log_shaders = false;    // KYTY_NATIVE_UPSCALER_LOG_SHADERS: the shaders a TAA is looked for in
	bool                                         log_render = false;     // KYTY_NATIVE_UPSCALER_LOG_RENDER: every frame's render size
	bool                                         log_keep_taa = false;   // KYTY_UPSCALER_KEEP_TAA_LOG=1: candidates for the profile's keep list
	bool                                         find_size = false;      // KYTY_NATIVE_UPSCALER_FIND_SIZE: the TAA's constants, to find its sizes in
	uint64_t                                     find_image = 0;         // KYTY_NATIVE_UPSCALER_FIND_IMAGE: who reaches the image at this address
	uint64_t                                     table_of = 0;           // KYTY_NATIVE_UPSCALER_LOG_TABLE: the images of the shader at this address
	std::optional<std::pair<uint64_t, uint64_t>> find_size_in;           // KYTY_UPSCALER_RES_SCAN=<from>:<to>: the render size in the module's data
	std::optional<uint64_t>                      floats_at;              // KYTY_NATIVE_UPSCALER_EXPOSURE_PROBE: Titles::ProbeFloats
};

// KYTY_TONE_CURVE: the curve that brings the scene's light onto an HDR screen, where the title's profile knows the pass for it.
enum class ToneCurve : uint8_t {
	Game,
	VanillaPlus, // vanilla_plus: adapters/tone/toneCurve.h
};

struct Switches {
	std::string                log_file; // KYTY_NATIVE_UPSCALER_LOG: the log's lines go there too
	Mode                       mode = Mode::Off;
	std::optional<std::string> unknown_mode; // what KYTY_NATIVE_UPSCALER says when it is none of them
	StartChoices               start;
	std::optional<int>         despeckle; // KYTY_HLX_DESPECKLE: Choices::despeckle at the start
	TitleSwitches              title;
	HelperSwitches             helper;
	GameFsr3Switches           game_fsr3;
	TaaSwitches                taa;
	PssrSwitches               pssr;
	FrameGenSwitches           framegen;
	QssrSwitches               qssr;
	Titles::DrsSwitches        drs; // KYTY_NATIVE_UPSCALER_DRS_WATCH, _DRS_DUMP, _DRS=<least>,<most>, _RENDER=<w>x<h>
	ToneCurve                  tone_curve = ToneCurve::Game;
	Diagnostics                diagnostics;
};

// `get`: null without the variable. The former names of switches are the run script's business: it gives each its present one (kytyps5-run.sh, FORMER_NAMES). One is
// read here too, for a Kyty that is started without it, or by the script of the version before: KYTY_PPSA38500_TEMPORAL, for KYTY_UPSCALER_EXACT_INPUTS where that
// is not set. For one release, as FrameGenLines (menuFile.h).
using GetVariable = const char* (*)(const char* name);
Switches ReadSwitches(GetVariable get);
// This process's, with a line on stderr about a mode nobody knows.
Switches ReadSwitches();
// HelperSwitches::vulkan alone, of this process: the backend this start asked for.
bool HlxVulkanAsked();
// Switches::qssr alone, of this process: for the start of a game, and for a command without one.
QssrSwitches QssrOfThisProcess();
// Why its switches do not let QSSR run, on neither of its two ways; None: they do.
Cause QssrNotAllowed(const QssrSwitches& qssr);
// StartChoices::upscaler, Switches::taa and TitleSwitches::profile alone, of this process: before the game's code runs.
UpscalerKind StartUpscalerOfThisProcess();
// Whether Kyty may pick one on a game's PSSR path (upscalerPick.h) ...
bool MayPickUpscaler();
// ... and whether it does there with what this start has asked for: not where that is the game's own, a choice too, for which the path stays closed.
bool PicksUpscalerOfThisProcess();
TaaSwitches  TaaOfThisProcess();
std::string  ProfileOfThisProcess();

} // namespace Picture::Control
