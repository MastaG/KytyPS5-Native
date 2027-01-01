// What the Home menu asks of a game's run: the choices, their changes, and what the player is told. The menu's thread. Changes are live; the menu file keeps
// them for the next start, as keys (control/optionValues.h).
#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/statusLine.h"
#include "graphics/picture/run/answers.h"

namespace Picture::Run {

using Control::FrameGenMode;
using Control::FrameGenName;
using Control::IsMako;
using Control::Settings;
using Control::UpscalerKind;
using Control::UpscalerName;
using Titles::Preset;
using Titles::PresetName;

// ---- The title ----
// True when the running executable is the one its title profile describes (checked in guest memory).
bool TitleSupported();
bool CompositeSdrOnly(); // the profile's composite route has no HDR pass (Kyty's upscalers: SDR only)
bool GameStretches();    // by the profile: the game's own TAA keeps the render size; its last pass stretches the picture to the output
Control::OwnMade GameMade(); // what that TAA has really had and written last; 0: it has not run, or cannot be read
bool FgDynamicOnly();    // the profile takes FSR 3.1.6 FG in the dynamic mode only (G37)
// The game's PSSR packets are what upscales its picture: by the Upscaling mode PS5 Pro (loader/pssrUnlock.h), or in PS5 Pro mode where they are known.
bool PssrRoute();

// ---- The upscaler ----
Settings CurrentSettings();
void     ApplySettings(const Control::Change& asked); // what is not set in it stays as it is
// Whether it can be chosen: false without its library, unless that is made on this PC before the next start of a game (HLX DLSS's).
bool     UpscalerAvailable(UpscalerKind u);
bool     UpscalerLibraryMissing(UpscalerKind u); // Upscale::LibraryMissing
// The upscaler that was asked for at the start and whose library is missing (Upscale::Description::stand_in runs, G47 A3). Game: none.
UpscalerKind ChosenUpscaler(); // the player's choice (Choices::Chosen). CurrentSettings has what runs in its place, or what Kyty has picked where this is Game
UpscalerKind KeptUpscaler();   // Choices::Kept: the one for the menu file
bool         PicksUpscaler();  // Choices::Picks
void         TryUpscalerAgain(); // Changes::TryAgain
std::string  QssrAgain();        // Choices::AlthoughKept: KYTY_QSSR_AGAIN of the menu file, "": no line

// One that works in the game's own frame, for its line in the row (Upscale::Server::InFrame).
struct InFrameOffer {
	bool           on = false;  // its switch
	Control::Cause place, copy; // why this start of the game has no place for it (Choices::NoPlaceInFrame), and what is the matter with its library
	std::string    untested {};   // the version of its library, where nobody has tested that with Kyty
	uint32_t       last_pass = 0; // its place is the game's last pass, which takes a scene of this format: with images of Kyty's, and only in HDR
};
InFrameOffer UpscalerInFrame();

// ---- Sizes ----
int                           PresetLevel(Preset p); // -1 dynamic; relative to the current upscaler's output
std::pair<uint32_t, uint32_t> LevelSize(int level);  // internal resolution of a level
std::pair<uint32_t, uint32_t> OutputSize();          // the title's output (its FSR3's)
// The upscaler's own output: HLX's output resolution setting with a fixed preset at 4K output (then scaled into
// the title's output), else OutputSize().
std::pair<uint32_t, uint32_t> TargetSize();
// The height of the pass whose place Kyty's upscaler takes, where that is below 4K and "Upscale to" does not change it (Choices::PassLines). 0: not so.
int                           PassLines();
// The height of the last picture Kyty's upscaler made; 0: it has made none yet, or none runs.
int                           MadeLines();
// "Upscale to" below 4K is chosen, and nothing fixes a render size that would leave room for it: the picture is written at the game's size, which is another
// one. Only once a frame has shown that.
bool                          OutputUnused();
// The height that the title's PSSR packets are rendered at now (Run::Frames::PacketLines).
struct PacketSize {
	int  lines      = 0;     // 0: none has come, or they have stopped
	bool goes_below = false; // it is the most, and some are smaller
	int  now        = 0;     // the last packet's
	bool varies     = false; // it goes with the load
};
PacketSize                    PacketRenderSize();
// The height of the last picture of the game that was read on its way through its own FSR 3 or TAA. 0: none has been, or none for
// a second of the game's time.
int                           SceneLines();
// The title's own dynamic-resolution table is mapped (Kyty's presets then fix its render size: titles/resolutionTable.h).
bool                          RenderTableMapped();
// The profile knows that table, and this start does not get at it: Kyty holds it through the title's own FSR 3, which does not run on the title's PSSR route.
bool                          RenderTableOutOfReach();
// The Render resolution rows on a mapped table (loader/renderResolution.h; KYTY_RENDER_RESOLUTION at start).
// The level override applies at the 4K output only, once the title's FSR3 hook has run; the game clamps it to the
// best level its current graphics mode allows. Scale needs that best level: a probe asks for level 0 for a few frames
// and reads back the size the game takes (at start, at a Scale choice, and from RenderResolutionReprobe).
RenderResolutionInfo          RenderResolutionState();
// `now`: apply it now and make it the choice in effect (at the 4K output: the level override changes, and an upscaler of Kyty's
// starts again for that size); otherwise only logged (the menu file has it for the next start).
void                          RenderResolutionSet(int kind, int value, bool now);
void                          RenderResolutionReprobe(); // Scale in effect: find the mode's best level again
// A title with render presets gets its render size at start: the preset's when it starts with HLX, its own native
// one with the game's upscaler. 1: started at a preset's size, the game's upscaler is chosen now; 2: started at the
// native size, HLX is chosen now; 0: the size matches the choice. (A restart applies it.)
int                           RenderSizeRestart();
bool                          UpscalerCanChange(); // Changes::CanChange
void                          ModeSizesChanged(); // the loader has changed the sizes in the game's table of modes, in play (loader/renderModeTable.h)

// ---- The picture ----
// The Sharpening row (PostFx::SharpenStep holds it): -1 Game, 0 Off, 1..10. A Kyty upscaler in use sharpens
// with its own (FSR 3.1.6 (Kyty)'s RCAS, the HLX helper's FSR 4 / DLSS sharpening) and CAS is off; else CAS. Never both.
int  Sharpen();
void SetSharpen(int step);
// The composite route's clean-up of the title's scene before the upscaler (the menu file's KYTY_HLX_DESPECKLE at start): 0 off (the raw scene), 1 the
// 8-neighbour clamp (default), 2 also bright pairs (glints).
int  Despeckle();
void SetDespeckle(int mode);
// Whether Despeckle does anything with upscaler `u`: an upscaler other than the title's own, on a title whose profile
// names its final composite (PPSA38500).
bool DespeckleApplies(UpscalerKind u);
// The curve that brings the scene's light onto an HDR screen: from the next frame on. Offered: the title's profile knows the pass that makes its tone table.
Control::ToneCurve ToneCurveChosen();
void               SetToneCurve(Control::ToneCurve curve);
bool               ToneCurveOffered();
// The title has FSR 3 of its own, whose sharpening a Kyty upscaler does in its place (Sharpening: Game).
bool GameSharpens();

// ---- Frame generation (its choice: present.h, FrameGen) ----
// FSR 3 needs the title's profile, and so does MAKO FG in Kyty's runtime; MAKO FG's own program needs none, but the device it was chosen for at the
// start. Another choice is ignored.
void SetFrameGen(FrameGenMode m);
int  FrameGenCostMiB(FrameGenMode m); // the memory a start asks for, all of it, for frames as they are now; -1: not known. Any thread

// ---- Memory ----
// What there is for the options that would start now. While the menu is open it asks for each of its pictures: that keeps the figures fresh (menuRoom.h).
// `staged`: with its Render resolution row applied.
Control::MemBudget MenuBudget(const Control::ImageSettings* staged = nullptr);
bool               UpscalerFitsItsImages(); // Control::MemBudget::fit, for who does not ask what memory there is
uint32_t           MenuBudgetChanges(); // another one than before: worth another picture

// ---- What the player is told ----
// For the menu's header: what the status line and the fallbacks do not say (the upscaler's time, a setting without effect
// here); up to three sentences, or "".
std::string Status();
void        FallbackTick(); // the upscaler row's fallback into Control's store: its only reporter
void        ClearRefusal(); // the player has been told: forgets a refused upscaler, and one that another stands in for

} // namespace Picture::Run
