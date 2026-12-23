// Experimental native upscaler boundary for games with FidelityFX FSR 3.1 on the PS5 AGC backend, BC-250 only.
// Where the boundary is in a given executable comes from its title profile (KYTY_UPSCALER_PROFILE, written by
// tools/upscaler-scan when the game is added). Nothing replaces the game's work before the runtime self-check has matched the live bindings.
//
// At the game's own FSR3 dispatch boundary (the four named host jobs verified at AgcCbDispatch, the
// same contract as experiments/fsr3-fg YOTEI_FSR3_HOST_INTERFACE_FINDINGS.md), the translator inserts:
//
//   [accumulate dispatch] -> pack dispatches -> boundary EOP + CPU-held gate -> unpack dispatch -> rest
//
// Pack/unpack are native GFX1013 compute shaders (upscaler/pack.s, unpack.s) that read and write the
// game's images through the game's OWN T# descriptors, so the texture unit does the tiling, DCC and
// HTILE work exactly as for the game's FSR3 passes. Staging is linear, typed, in a KFD buffer Kyty
// owns (exportable as a DMA-BUF). The gate is host memory, never GPU-visible, so the gfx ring stays
// free while the CPU holds the rest of the frame (an external upscaler can run there).
//
// KYTY_NATIVE_UPSCALER=probe|roundtrip|passthrough selects the mode; unset: off. No game file, guest
// shader or guest memory outside the named FSR3 output is written; probe writes only Kyty's staging.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "graphics/picture/control/settings.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/gpu/touchedRegisters.h"

namespace Picture::Adapters::Hud {
struct DisplayTarget;
}

namespace NativeUpscaler {

// The work that is put into the game's commands at one of its passes: `before`, a gate, `after`.
struct Boundary {
	uint64_t              id       = 0;     // the frame; 0: work that nothing waits for
	uint64_t              gate     = 0;     // host address of the word that the CPU opens when the upscaler has answered; 0: no gate
	uint32_t              gate_ref = 0;     // open when *gate == gate_ref
	std::vector<uint32_t> before;           // PM4: images copied, or the whole work without a gate
	std::vector<uint32_t> after;            // PM4: the upscaler's picture copied back, if it has made one; may be empty
	bool                  skip_dispatch = false; // the game's pass is dropped
	bool                  reads_later   = false; // the draw that follows reads the upscaler's image itself (TakeComposite)
	uint64_t              retire_id     = 0;     // not 0: OutputComplete(retire_id) is wanted once the GPU has passed `after`
	bool                  reads_images  = false; // without a gate, but `before` reads the upscaler's images
	uint64_t              early_copies  = 0;     // without a gate, but `before` writes them: the frame (EarlyCopiesDoneAddr)
};

// What the translator restores from its own shadow of the title's state after the inserted work.
using Picture::Gpu::kTouchedSh;

// ---- User settings (the Home menu), live; the menu file keeps them for the next start, as keys (picture/control/optionValues.h) ----
using Picture::Control::FrameGenMode;
using Picture::Control::FrameGenName;
using Picture::Control::IsMako;
using Picture::Control::Settings;
using Picture::Control::UpscalerKind;
using Picture::Control::UpscalerName;
using Picture::Titles::Preset;
using Picture::Titles::PresetName;
// Once, when the title id is known and before the first picture: reads the title's profile and the plan of this start, so that no thread of the game's
// frames has to.
void                          ReadTitleFiles();
// True when the running executable is the one its title profile describes (checked in guest memory).
bool                          TitleSupported();
// The title's own dynamic-resolution table is mapped (Kyty's presets then fix its render size: titles/resolutionTable.h).
bool                          RenderTableMapped();
// The Home menu's Render resolution rows on a mapped table (loader/renderResolution.h; KYTY_RENDER_RESOLUTION at start).
// The level override applies at the 4K output only, once the title's FSR3 hook has run; the game clamps it to the
// best level its current graphics mode allows. Scale needs that best level: a probe asks for level 0 for a few frames
// and reads back the size the game takes (at start, at a Scale choice, and from RenderResolutionReprobe).
struct RenderResolutionInfo {
	int  kind = 0, value = 0;          // the choice in effect (RenderResolution::Kind, its value)
	int  mode_best_h = 0;              // the current mode's best height as last seen (a probe, or its clamp); 0 unknown
	int  game_lo_h = 0, game_hi_h = 0; // heights the game chose itself lately (no override); 0 unknown
	int  now_h = 0;                    // the render height now; 0 unknown
	bool probing = false;
};
RenderResolutionInfo          RenderResolutionState();
// `now`: apply it now and make it the choice in effect (the game's own FSR3 at the 4K output: the level override alone
// changes, no helper restarts); otherwise only logged (the menu file has it for the next start).
void                          RenderResolutionSet(int kind, int value, bool now);
void                          RenderResolutionReprobe(); // Scale in effect: find the mode's best level again
Settings                      CurrentSettings();
void                          ApplySettings(const Settings& s);
// The composite route's clean-up of the title's scene before the upscaler (the menu's Despeckle row, live; the menu file's
// KYTY_HLX_DESPECKLE at start): 0 off (the raw scene), 1 the 8-neighbour clamp (default), 2 also bright pairs (glints).
// The Sharpening row (live; PostFx::SharpenStep holds it): -1 Game, 0 Off, 1..10. A Kyty upscaler in use sharpens
// with its own (FSR 3.1.4 (Kyty)'s RCAS, the HLX helper's FSR 4 / DLSS sharpening) and CAS is off; else CAS. Never both.
int                           Sharpen();
void                          SetSharpen(int step);
int                           Despeckle();
void                          SetDespeckle(int mode);
// Whether Despeckle does anything with upscaler `u`: an upscaler other than the title's own, on a title whose profile
// names its final composite (PPSA38500).
bool                          DespeckleApplies(UpscalerKind u);
bool                          CompositeSdrOnly(); // the profile's composite route has no HDR pass (Kyty's upscalers: SDR only)
bool                          GameStretches(); // the game's own TAA keeps the render size; its last pass stretches the picture to the output
bool                          FullAskedMissing(); // HLX FSR 4.1.2 Full asked at start, its DLL missing: Lite runs (G47 A3)
bool                          FgDynamicOnly();    // the profile takes FSR 3.1.4 FG in the dynamic mode only (G37)
// Whether the upscaler's files are on this PC: false for HlxFull without dlls/hlx-full (a HelixSR release without it),
// true for the others (their own checks: HLX DLSS's one-time setup, the status line).
bool                          UpscalerAvailable(UpscalerKind u);
bool                          HlxDlssBuilt(); // HLX DLSS's network on this PC (KYTY_HLX_HOME/dlls/hlx-dlss; true without HLX)
int                         PresetLevel(Preset p); // -1 dynamic; relative to the current upscaler's output
std::pair<uint32_t, uint32_t> LevelSize(int level);   // internal resolution of a level
std::pair<uint32_t, uint32_t> OutputSize();           // the title's output (its FSR3's)
// The upscaler's own output: HLX's output resolution setting with a fixed preset at 4K output (then scaled into
// the title's output), else OutputSize().
std::pair<uint32_t, uint32_t> TargetSize();
// The game's PSSR packets are what upscales its picture: by the image source PSSR (loader/pssrUnlock.h), or in PS5 Pro mode where they are known.
bool                          PssrRoute();
// "Upscale to" below 4K is chosen, and nothing fixes a render size that would leave room for it: the picture is written at the game's size.
bool                          OutputUnused();
// For the menu's header: what the status line and the fallbacks do not say (the upscaler's time, a setting without effect
// here); up to three sentences, or "".
std::string                   Status();
void                          FallbackTick(); // the upscaler row's fallback into ImagePipeline's store: its only reporter
void                          ClearRefusal(); // the player has been told: forgets a refused upscaler and a missing HLX FSR 4.1.2 Full

bool Enabled();
// From AgcCbDispatch: `pc` its return address, `frame` its frame address, `packet` the guest command
// buffer cursor where its DISPATCH_DIRECT goes.
void CaptureHost(uint64_t pc, uint64_t frame, uint64_t packet);
// A TAA title's profile (adapter taa_paths_v1) is loaded: the translator calls TaaCapture at every DISPATCH_DIRECT.
bool TaaWanted();
// From the translator at a DISPATCH_DIRECT (gfx ring), before TakeBoundary: `packet` its guest address, `shader` the
// compute program, `ud` COMPUTE_USER_DATA_0..15 (bit i of `ud_have`: register i was written). When the shader is the
// profile's TAA pass, its inputs are read through the profile's paths and queued for TakeBoundary.
void TaaCapture(uint64_t packet, uint64_t shader, const uint32_t* ud, uint32_t ud_have, bool compute_ring = false);
// KYTY_FRAME_LEDGER, the translator: which dispatch is the first packet of an upscale call the title data names, whatever upscaler is on.
// ByShader: a title's TAA pass; TaaCapture and TaaNoteIndirect tell the ledger when they meet it, StartsUpscaleCall answers where they are not
// asked. ByPacket: the first jobs of the FSR 3 invocations not taken yet (UpscaleCallPackets writes at most `room` of them and says how many),
// asked again only when g_upscale_calls changed. None: no dispatch (a raster TAA is a draw; on the PSSR route the PSSR packets are the calls).
enum class UpscaleCalls : uint8_t { None, ByShader, ByPacket };
UpscaleCalls UpscaleCallsBy();
bool     StartsUpscaleCall(uint64_t shader);
uint32_t UpscaleCallPackets(uint64_t* packets, uint32_t room);
inline std::atomic<uint32_t> g_upscale_calls {0};
// The game has made a shader of the code at `code` (sceAgcCreateShader): what was known of another one at that address is forgotten. Any thread.
void ShaderCreated(uint64_t code);
// The translator, at a DISPATCH_INDIRECT while a TAA profile is loaded: counted for the diagnostic (not captured).
void TaaNoteIndirect(uint64_t shader, bool compute_ring);
// Raster TAA input capture. The matching consumer's boundary executes before its dispatch.
void TaaRasterCapture(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output);
bool TaaBoundaryBeforeDispatch();
bool TaaRasterShaderMatch(uint64_t shader);
bool TaaRasterConsumerMatch(uint64_t shader);
// Before the draw of a TAA that is a draw: replaces it. Only once the pass that reads its result has shown with which descriptor it does; until
// then, and when that changes, the work goes before that pass instead (TakeBoundary), and the draw runs.
bool TakeRasterBoundary(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t have,
                        uint64_t output, uint64_t history, uint32_t w, uint32_t h, Boundary* boundary);
// A TAA that reads no depth (taa.depth null): the translator reports each draw's depth target (DB_Z_WRITE_BASE,
// DB_DEPTH_SIZE_XY, DB_Z_INFO) while depth writes are on; the TAA takes the latest one of its size.
bool DepthTargetWanted();
void NoteDepthTarget(uint64_t base, uint32_t w, uint32_t h, uint32_t z_info);
// At a dispatch, or a draw that reads a TAA's result: true when a frame waits for it (its passes were seen by CaptureHost or TaaCapture) and
// `out` holds work for this place: the upscaler's, frame generation's, or a scene copied for the last pass.
bool TakeBoundary(uint64_t packet, uint64_t shader, bool compute_ring, Boundary* out);
// The game's last pass, a draw that shows the scene and its UI over it, on titles where the upscaler works there (picture/adapters/composite):
// the first of the two user data registers that TakeComposite replaces, and whether a draw of `count` vertices can be that pass.
uint32_t CompositeUserData();
bool     CompositeDrawCount(uint32_t count);
// Before a full-screen draw: true when it is that pass and `out` holds work. `replacement_ud`: what the two registers must point to for this
// draw, so that it reads the upscaler's picture; stays 0 when it shows the game's own scene.
bool TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have,
                   Boundary* out, uint64_t* replacement_ud);
// At every dispatch: true when it belongs to the game's own upscaling of a frame that the upscaler takes, or that must not run (the game's
// upscaler has lent its memory). Not for its last pass: that one is TakeBoundary's.
bool SkipFsr3Dispatch(uint64_t packet);
// At a PSSR packet, a NOP that libPsml writes (`body`: its `count` words, graphics/guest_gpu/pssr.h). True when `out` holds work that writes its
// output: the upscaler's or plain scaling's, by KYTY_NATIVE_PSSR (Pssr::Mode in picture/adapters/pssr/packetCheck.h). `cond_exec`: it lies in
// a conditional range; `barrier`: the translator can emit its full barrier here.
bool PssrPacket(uint64_t packet, const uint32_t* body, uint32_t count, bool compute_ring, bool cond_exec, bool barrier,
                Boundary* out);
// Before the first translated stream, for what the translator must not do: makes the memory that the work at a packet needs, and reads what an
// earlier start of the game has found out about its TAA.
void PreparePssr();
// From the label tracker at Boundary::retire_id's point; `reached` false: it was given up, and the GPU may never have got there.
void OutputComplete(uint64_t id, bool reached);
// From the label tracker once the boundary EOP has passed (`reached`) or was abandoned (drain/stop).
void GpuComplete(uint64_t id, bool reached);
// KYTY_HLX_EARLY_START (with KYTY_HLX_PRERECORD; dmorazasanchez's): whether the shadow notes which CS holds each boundary
// (EarlyStartWanted), whether a boundary is gated (its rest held for HLX), and the fence of the CS that holds boundary
// `id` as a sync_file, or -1 (BoundarySubmitted takes the fd in either case).
bool EarlyStartWanted();
bool BoundaryGated(uint64_t id);
void BoundarySubmitted(uint64_t id, int fence_fd);
// KYTY_NATIVE_UPSCALER_STALL=1 (diagnostic): where the translator writes the GPU clock at a gated boundary's end
// (`which` 0) and where the frame resumes after the gate (1), to measure the whole stall; 0 when off.
uint64_t StallStampAddr(uint64_t id, unsigned which);
// KYTY_HLX_DEFER_FREE=1: where the translator has the GPU write (RELEASE_MEM at end of pipe) the id of the last
// boundary whose reads of HLX's shared textures are finished, one dword per ring (`compute`); 0 when off. A call
// records `id` as that ring's latest reader: the helper's imports are freed only after the GPU has written it.
uint64_t RefDoneAddr(uint64_t id, bool compute);
// The same for a boundary without a gate whose copies write the helper's images (Boundary::early_copies).
uint64_t EarlyCopiesDoneAddr(uint64_t id, bool compute);

// ---- What frame generation reads (made by graphics/picture: framegen/roleImages.h, adapters/guideCopy.h, adapters/hud/) ----
// Each upscaling of a title's own, with any upscaler, also leaves the frame's depth and motion vectors in a buffer of Kyty's, which the
// presenter imports as a DMA-BUF. The presenter takes the set of the frame it shows and gives it back when it has read it.
#define KYTY_MAKO_DYNAMIC 1 // (the menu offers mako_dynamic only in a build that runs it: gameMenu.cpp)
FrameGenMode FrameGen(); // the player's choice, whether it runs or not
// The title's profile names the pass that draws the scene into its display, so a frame can have a picture without HUD (FgFrame::hudless_ok).
bool         FgHasHudless();
// What the title's depth is like: Picture::Adapters::kDepthInverted, kDepthInfinite.
uint32_t     FgDepthFlags();
// FSR 3 needs the title's profile, and so does MAKO FG in Kyty's runtime; MAKO FG's own program needs none, but the device it was chosen for at the
// start. Another choice is ignored.
void         SetFrameGen(FrameGenMode m);
// Why frame generation waits (memory, the upscaler starts first), as a fallback's `why`; else empty.
std::string  FrameGenStatus();
int                           FrameGenCostMiB(FrameGenMode m); // the memory a start asks for, all of it, for frames as they are now; -1: not known. Any thread
// It makes pictures now. Any thread.
bool         FrameGenRuns();
// The presenter: what frame generation may run now, and what becomes of it (Picture::FrameGen::Stage's functions of these names; the player's
// choice is read here, once a call).
Picture::FrameGen::Grant FgAllowed();
bool                     FgHold(const Picture::FrameGen::Grant& grant);
void                     FgLetGo();
void                     FgWorked();
void                     FgWorks();
void                     FgBroke(const char* why);
void                     FgLost(const Picture::FrameGen::Grant& grant); // ... and its generator has ended for good
void                     FgFramesAre(Picture::Size size);
using FgPlane = Picture::FrameGen::GuidePlane;
using FgFrame = Picture::FrameGen::GuideFrame;
// The picture without HUD, made by the translator inside the frame. graphics/picture/adapters/hud/ways.h explains the ways to it and which a
// title has; the functions that follow are their steps. Those with `ib` add commands to it and say true; the translator puts barriers round
// them and the title's registers back (compute: kTouchedSh). `ps`, `ud`, `have`: the draw's pixel shader and its user data registers.
bool FgHudlessWanted(); // now, for any way
bool FgHudlessShaderMatch(uint64_t shader); // the title's pass that draws the scene into the display, of the output it has now
// scene: before a draw into a display buffer.
bool FgHudlessDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib);
// replay: before the pass is drawn once with an empty HUD. `first_register`: of the eight it sets.
bool FgHudlessReplayDraw(uint64_t ps, const Picture::Adapters::Hud::DisplayTarget& target, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib,
                         uint32_t* first_register);
// display: whether the display is copied after this draw, and the copy (replay and hdr end with it too).
bool FgHudlessDisplayWanted(uint64_t ps);
bool FgHudlessDisplayCopy(const Picture::Adapters::Hud::DisplayTarget& target, std::vector<uint32_t>& ib);
// hdr: whether it holds; before a draw that may be the HUD's, with its first colour target; before the HUD is drawn again, empty, into `cb_base`;
// before the last pass is drawn once without HUD.
bool FgHdrReplayWanted();
bool FgHdrUiSnapshot(uint64_t ps, uint64_t target, uint32_t w, uint32_t h, uint32_t format, bool dcc, std::vector<uint32_t>& ib);
bool FgHdrUiBlendReplay(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint64_t* cb_base);
bool FgHdrReplayDraw(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib);
// (diagnostic, MAKO FG on PPSA38500's PSSR route) logs the first full-screen draws into a video-out buffer: shader hash and CB format.
void FgPssrDisplayDraw(uint64_t shader, uint64_t target, uint32_t format);
// At a dispatch on the graphics ring, with its descriptor table: the pass of a PSSR title that has the scene's projection (Pssr::SceneProjection).
void PssrObserveDispatch(uint64_t shader, uint64_t table);
// At a full-screen draw (its pixel shader) or a dispatch of a TAA title: a pass that needs the game's TAA keeps it for a moment
// (picture/adapters/taa/keepTaa.h).
void NoteKeepTaaShader(uint64_t shader, bool dispatch);
// Presenter thread: the guide buffer while there is one (a new DMA-BUF fd the caller owns), else -1. `generation`: which one; they come and go.
int  FgBufferFd(uint64_t* size, uint64_t* generation);
// Presenter, at a flip: the set of boundary `want` (the boundary that flip follows, FgFlipBoundary), held until
// FgRelease; older ones are dropped. `want` 0 (unknown): the newest complete set newer than `after`; kNoGuides: none.
bool FgTake(uint64_t after, FgFrame* out, uint64_t want = 0);
// The label tracker, at a flip of display buffer `index`, in GPU order: the last boundary before it is that flip's
// frame's (the title may already be a frame further on the GPU when the presenter shows the flip).
void     FgNoteFlip(int index);
// VideoOut, as it copies display buffer `index` for a flip: that flip's boundary (0: none known).
uint64_t FgFlipBoundary(int index);
// A title with render presets gets its render size at start: the preset's when it starts with HLX, its own native
// one with the game's upscaler. 1: started at a preset's size, the game's upscaler is chosen now; 2: started at the
// native size, HLX is chosen now; 0: the size matches the choice. (Menu: a restart applies it.)
int  RenderSizeRestart();
// videoOut: whether the title was told its display is HDR (picks the profile's HDR final composite pass).
void NoteTitleHdr(bool hdr);
// VideoOut, as the title registers a display buffer.
void FgAddDisplayBuffer(uint64_t addr, uint64_t size);
// The translator, before each draw: whether to report colour targets (there is a guide buffer, and display buffers are known).
bool FgWatchDisplay();
// The translator, at a draw into colour target `target`: if it lies in a display buffer, the frame of the newest
// emitted guides drew that buffer.
bool FgNoteDisplayWrite(uint64_t target); // (true: `target` is in a display buffer)
// VideoOut, at a flip of the buffer at `buffer` (index `index`): the guides of the frame whose image it holds,
// else FgFlipBoundary(index). (KYTY_FRAME_LEDGER=2: this and FgFlipBoundary only go to the log, the ledger decides.)
uint64_t FgFlipGuides(uint64_t buffer, int index);
void FgRelease(int set);
// KYTY_NATIVE_GPU_PASSTHROUGH: a command buffer runs as the game wrote it and is only scanned, and the scan takes out what the functions above
// have to see (nativeScanShadow.h, picture/adapters/passFilter.h). PassthroughHookMask says what to look for now: shaders, display buffers,
// packets that a frame waits for. kPtHookDepth takes nothing out: the scan notes the depth image of every draw that writes one and the user data
// of every dispatch (PassthroughDepthNote), for a TAA that names no depth.
enum : uint32_t { kPtHookShader = 1u, kPtHookDisplay = 2u, kPtHookPacket = 4u, kPtHookDepth = 8u };
uint32_t PassthroughHookMask();
// `ctx`: the context registers, for a draw; `shader`, `sh`: the compute shader and the SH registers, for a dispatch.
void PassthroughDepthNote(bool dispatch, uint64_t shader, const uint32_t* ctx, const uint32_t* sh);
// How often the passes with this shader are taken out (Picture::Adapters::Cut): never, every time, once a frame (two kinds, counted apart), once a
// frame and once a display buffer.
enum : uint32_t { kPtShaderNone = 0u, kPtShaderCut = 1u, kPtShaderOnce = 2u, kPtShaderOnceB = 3u, kPtShaderHl = 4u };
uint32_t PassthroughHookShader(uint64_t addr);
// A colour target in a registered display buffer.
bool PassthroughHookDisplay(uint64_t base);
// The same for the eight colour targets of a draw at once (bit i: cb[i]), reading the display table once.
uint32_t PassthroughHookDisplayBits(const uint64_t* cb);
// Whether FgNoteDisplayWrite recorded a frame for a display buffer on this thread since the last call (clears it).
bool FgDisplayRecorded();
// A dispatch that a frame waits for (TakeBoundary, SkipFsr3Dispatch).
bool PassthroughHookPacket(uint64_t packet);

} // namespace NativeUpscaler
