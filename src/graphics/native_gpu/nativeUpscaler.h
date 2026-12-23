// Experimental native upscaler boundary for games with FidelityFX FSR 3.1 on the PS5 AGC backend, BC-250 only.
// Where the boundary is in a given executable comes from its title profile (KYTY_UPSCALER_PROFILE, written by
// tools/upscaler-scan when the game is added; built in: Ghost of Yotei PPSA26344 02.002.000, where it was first
// verified). Nothing replaces the game's work before the runtime self-check has matched the live bindings.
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

#include "graphics/native_gpu/upscaler/hudlessCopy.h"
#include "graphics/picture/gpu/touchedRegisters.h"

namespace NativeUpscaler {

struct Boundary {
	uint64_t              id       = 0;
	uint64_t              gate     = 0; // host address of the CPU-held gate dword
	uint32_t              gate_ref = 0; // released when *gate == gate_ref
	std::vector<uint32_t> before;       // PM4 before the gate (pack dispatches)
	std::vector<uint32_t> after;        // PM4 after the gate (COND_EXEC-guarded unpack); may be empty
	bool                  skip_dispatch = false; // HLX replaces the title's FSR3: drop the accumulate dispatch itself
	bool                  reads_later   = false; // (composite route) the title's draw after the boundary reads HLX's output
	uint64_t              retire_id     = 0;     // (KYTY_NATIVE_PSSR=hlx-hdr) a tracker point after `after`: OutputComplete(id)
	bool                  reads_images  = false; // no gate, but `before` reads the helper's images (guides from the early copies)
	uint64_t              early_copies  = 0;     // (composite route) no gate, but `before` writes the helper's images: this TAA invocation's copies
};

// What the translator restores from its own shadow of the title's state after the inserted work.
using Picture::Gpu::kTouchedSh;

// ---- User settings (in-game menu "Upscaling"), live and persisted per title in _Upscaling/<title>.json ----
// Hlx = HLX FSR 4, HlxDlss = HLX DLSS Model E (the Wine helper); Fsr3 = FidelityFX FSR 3.1 in this process (nativeFsr3.h);
// HlxFull = HLX FSR 4 Full (HelixSR's full FSR 4.1.2 network: the same helper and wire as Hlx, its own DLL from the
// release's HelixSR Scaler folder, dlls/hlx-full/). Appended, so the values of the others stay.
enum class UpscalerKind : int { Game = 0, Hlx = 1, HlxDlss = 2, Fsr3 = 3, HlxFull = 4, Count };
enum class Preset : int { Dynamic = 0, Dlaa, UltraQuality, Quality, Balanced, Performance, UltraPerformance, Custom, Count };
// Render levels: 128x72 steps from 3840x2160. 0..15 are the title's own table (down to 1920x1080); 16..24 continue
// the same steps below it (1792x1008 .. 768x432) through level 15's entry.
constexpr int kLevelLowest = 24;
struct Settings {
	UpscalerKind upscaler = UpscalerKind::Game;
	Preset       preset   = Preset::Dynamic;
	int          level    = -1; // -1: the title's own dynamic resolution
	int          output_h = 0;  // HLX's output resolution: 1800 (3200x1800) or 1440 (2560x1440); 0 the title's (4K)
	// FSR 3.1.4 (Kyty)'s RCAS sharpening in tenths: 0 off, 1..10 = 0.1..1.0; -1 what the title passes its own upscaler (a
	// TAA title: none). Per game (the menu file), live.
	int          sharpness = -1;
};
// True when the running executable is the one its title profile describes (checked in guest memory).
bool                          TitleSupported();
// The title's own dynamic-resolution table is mapped (Kyty's presets then fix its render size: ApplyLevel).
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
const char*                   PresetName(Preset p);
const char*                   UpscalerName(UpscalerKind u);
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
// The translator, at a DISPATCH_INDIRECT while a TAA profile is loaded: counted for the diagnostic (not captured).
void TaaNoteIndirect(uint64_t shader, bool compute_ring);
// Raster TAA input capture. The matching consumer's boundary executes before its dispatch.
void TaaRasterCapture(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output);
bool TaaBoundaryBeforeDispatch();
bool TaaRasterShaderMatch(uint64_t shader);
bool TaaRasterConsumerMatch(uint64_t shader);
// Replace a raster resolve before its draw, using a descriptor observed at its actual consumer. Until that
// descriptor is available (or whenever its layout changes), the original draw and consumer route remain active.
bool TakeRasterBoundary(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t have,
                        uint64_t output, uint64_t history, uint32_t w, uint32_t h, Boundary* boundary);
// A TAA that reads no depth (taa.depth null): the translator reports each draw's depth target (DB_Z_WRITE_BASE,
// DB_DEPTH_SIZE_XY, DB_Z_INFO) while depth writes are on; the TAA takes the latest one of its size.
bool DepthTargetWanted();
void NoteDepthTarget(uint64_t base, uint32_t w, uint32_t h, uint32_t z_info);
// From the translator at a DISPATCH_DIRECT: true when it is a verified accumulate boundary.
bool TakeBoundary(uint64_t packet, uint64_t shader, bool compute_ring, Boundary* out);
// The user data pair a profiled scene/UI composite reads its scene through (replaced by TakeComposite), and whether a
// draw of `count` vertices can be that composite.
uint32_t CompositeUserData();
bool     CompositeDrawCount(uint32_t count);
// Startup TAA presets: upscale the post-processed scene at its final UI composite.
// Returns a boundary to execute before that draw and a private replacement for PS user data CompositeUserData():+1.
bool TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have,
                   Boundary* out, uint64_t* replacement_ud);
// From the translator at every DISPATCH_DIRECT: true for the title's prepare_inputs, prepare_reactivity and
// luma_instability dispatches of an invocation HLX replaces (KYTY_NATIVE_UPSCALER_SKIP_FSR3=1, hlx mode).
bool SkipFsr3Dispatch(uint64_t packet);
// From the translator at libPsml's R_PSSR NOP (`body`: its `count` body dwords, the Request and, version 2, the
// Extension; graphics/guest_gpu/pssr.h). KYTY_NATIVE_PSSR (upscaler/pssrBridge.h): unset, nothing but a first-packet
// log line; probe, a bounded log line per packet kind; linear, also a boundary (no gate) that writes a spatial upscale of
// the colour into the output through the title's T#s when the packet passes the linear checks; hlx-hdr, a gated HLX
// boundary for packets that pass HlxContract (PPSA38500 in Pro mode), the spatial write otherwise. `barrier`: the translator
// can emit its full barrier (fence). True when *out holds work to emit.
bool PssrPacket(uint64_t packet, const uint32_t* body, uint32_t count, bool compute_ring, bool cond_exec, bool barrier,
                Boundary* out);
// (KYTY_NATIVE_PSSR=hlx-hdr, KYTY_FRAME_LEDGER=stamp) Before the first translated stream: the control buffer, never on the translation thread.
void PreparePssr();
// (KYTY_NATIVE_PSSR=hlx-hdr) From the label tracker at a boundary's retire_id point (`reached` false: abandoned).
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

// ---- Frame generation guides (FSR 3 frame interpolation in Kyty's presenter, window/frameGen.cpp) ----
// At each verified FSR3 boundary, with any upscaler, the title's own depth and motion vectors are copied
// (native GFX1013 compute through the title's T#s, as the upscaler inputs are) into one of kFgSets linear
// sets of a Kyty-owned GTT buffer, exported as a DMA-BUF the presenter imports. Without HLX the boundary
// has no gate: only its EOP, which marks the set complete. The presenter takes the newest complete set at
// the flip that shows that frame.
// Fsr3: one generated frame per real one, the title at half the refresh rate. Fsr3Dynamic: frames generated only for
// the vblanks the title misses (60 real frames: none; 45: 15; 30: one per real frame; 20: two).
// Mako: MAKO FG by Eugenio Segala in its own program (presentation/window/makoFrameGen.h), 2x as Fsr3, for any title
// (no profile or guides needed); only with KYTY_FRAMEGEN=mako at start, and the menu then offers Off and it alone.
enum class FrameGenMode : int { Off = 0, Fsr3 = 1, Fsr3Dynamic = 2, Mako = 3, MakoDynamic = 4, Count };
// MAKO FG, fixed 2x (mako) or the dynamic cadence (mako_dynamic: the presenter's DynamicTick drives it, gaps.md G52).
// (Defined with MakoDynamic: the menu offers mako_dynamic only in a build that runs it, gameMenu.cpp.)
#define KYTY_MAKO_DYNAMIC 1
constexpr bool IsMako(FrameGenMode m) {
	return m == FrameGenMode::Mako || m == FrameGenMode::MakoDynamic;
}
// The title may run two frames ahead of the flip that shows one (with HLX's gate, further), and dynamic mode holds a
// set from its flip until the generator has read it: 4 recycled a set still waiting for its flip every other frame.
constexpr int kFgSets = 6;
FrameGenMode FrameGen();
// Frame generation can have a HUD-less frame: the title's profile names its UI composite (taa.hudless). Without one
// the guide buffer has no HUD-less slots and FgTake never sets FgFrame::hudless_ok, so the presenter needs no HUD-less
// images.
bool         FgHasHudless();
// FidelityFX frame interpolation context flags for the title's depth: bit 0 inverted, bit 1 infinite far plane
// (FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INVERTED / _INFINITE). Yotei: inverted, finite; a TAA profile: from its HLX
// depth flags (Demon's Souls: inverted, infinite).
uint32_t     FgDepthFlags();
void         SetFrameGen(FrameGenMode m);
const char*  FrameGenName(FrameGenMode m);
// Why frame generation waits (memory, the upscaler starts first), as a fallback's `why`; else empty.
std::string  FrameGenStatus();
// The setting is on and not paused for memory: the presenter generates frames.
bool         FrameGenActive();
// Presenter, every 250 ms while the setting is on: pauses frame generation when free memory falls
// too low (the presenter then frees its memory) and resumes it when enough is free again. Returns FrameGenActive().
bool         FgMemoryTick();
struct FgPlane {
	uint64_t offset = 0;      // in the guide buffer
	uint32_t width = 0, height = 0, pitch = 0; // this frame's extent; pitch in elements (4 bytes each)
};
struct FgFrame {
	uint64_t seq = 0; // boundary invocation
	int      set = -1;
	// R32_FLOAT, R16G16_FLOAT at 1/factor of the render size (<= 720 lines: frame interpolation and its memory do
	// not need more), nearest depth of each block; the vectors' scale and the jitter are for this size.
	FgPlane  depth {}, motion {};
	uint32_t capacity_w = 0, capacity_h = 0; // largest plane any frame can have (the interpolator's sizes)
	uint32_t render_w = 0, render_h = 0, factor = 1;
	uint32_t output_w = 0, output_h = 0;
	float    jitter[2] {}, mv_scale[2] {}, near_plane = 0, far_plane = 0, fov_y = 0, frame_ms = 0;
	bool     reset = false;
	// The frame without its UI at output size, as the real frame holds it (R8G8B8A8 for an 8_8_8_8 display,
	// A2B10G10R10 for a 2_10_10_2 one), when the title's profile names its UI composite (FgHudlessDraw saved it before
	// that draw, or FgHudlessDisplayCopy after the title's own composite); else hudless_ok false.
	FgPlane  hudless {};
	bool     hudless_ok = false;
};
// The translator, before each draw into a display buffer: whether FgHudlessDraw wants to see it (frame generation on,
// a HUD-less composite in the profile, its buffer allocated).
bool FgHudlessWanted();
bool FgHudlessShaderMatch(uint64_t shader);
// (diagnostic, MAKO FG on PPSA38500's PSSR route) logs the first full-screen draws into a video-out buffer: shader hash and CB format.
void FgPssrDisplayDraw(uint64_t shader, uint64_t target, uint32_t format);
// (KYTY_PSSR_FG_LIVE_FOV, PSSR route) A gfx-ring compute dispatch: its shader and descriptor table (user data 2-3).
void PssrObserveDispatch(uint64_t shader, uint64_t table);
// keep_taa_shader_hashes: the translator notes a full-screen draw's pixel shader or a dispatch's compute shader (TAA
// titles only); a listed one keeps the title's TAA running for a short hold (CompositeKeepsTaa). `dispatch`: the shader
// is a compute dispatch's, else a draw's (KYTY_UPSCALER_KEEP_TAA_LOG=1 names it).
void NoteKeepTaaShader(uint64_t shader, bool dispatch);
// The translator, at a draw into a display buffer on the graphics ring, with the pixel shader's address and user data:
// when it is the profile's UI composite, the dispatch saving this frame's HUD-less scene into `ib` (it writes the
// compute SH registers kTouchedSh; the caller puts the title's back, after a barrier that writes GL2 back). True when
// emitted.
bool FgHudlessDraw(uint64_t ps, const uint32_t* ud, uint32_t ud_have, std::vector<uint32_t>& ib);
// Exact raster HUD-less frame: the original composite draws once with transparent UI, its display pixels are
// copied on GPU, then the original draw runs with its UI restored. Translator supplies producer/consumer barriers.
bool FgHudlessReplayDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib);
bool FgHudlessReplayCopy(uint64_t display, uint32_t w, uint32_t h, uint32_t tile, std::vector<uint32_t>& ib);
// The title's own composite into an 8_8_8_8 display it blends its UI onto afterwards (taa.hudless
// "rgba8_composite"), while HLX's composite route is not the one drawing that buffer: frame generation wants the
// display target copied after that draw, before the UI (a display-wide copy per frame).
bool FgHudlessDisplayWanted();
// The translator, after such a composite has run: the dispatch copying its colour target into this frame's HUD-less
// slot, as the real frame holds the scene (the profile's 8_8_8_8 repack). Refused (with hudless_skipped logged once)
// when the target is not what the copy can read. True when emitted.
bool FgHudlessDisplayCopy(const HudlessDisplay::DisplayTarget& target, std::vector<uint32_t>& ib);
// HDR with a UI blended into the scene before the composite (taa.hudless.hdr_ui_blend_shader_hashes; the open-world
// title blends its UI into the scene-referred intermediate with b5196ef7, then 7012ebb0 encodes PQ into the display,
// so a copy after the composite holds the UI). Frame generation on and the HDR pass in use, no switch of its own:
// - FgHdrUiSnapshot, before a draw: when `ps` is a listed UI blend and the frame's first, the dispatch copying its
//   colour target (the scene alone) into one Kyty buffer (writes kTouchedSh; the caller adds the barriers and puts
//   the title's registers back). The buffer is made once, on its own thread, at the first HDR frame that wants it.
// - FgHdrReplayDraw, before the HDR composite: user data 0-1 pointed at a copy of the composite's descriptor table
//   whose T# of that target reads the snapshot. The translator draws the composite once with it, copies the display
//   as the HUD-less frame (FgHudlessDisplayCopy), restores user data 0-1, and the title's own draw then covers the
//   display again. The T# is learned at a composite and used from the next frame on.
// Both run when FgHdrReplayWanted: frame generation's HUD-less frame wanted, the profile lists the UI blend and the HDR
// composite, the HDR pass in use; on the title's own path and on HLX's composite route alike.
bool FgHdrReplayWanted();
bool FgHdrUiSnapshot(uint64_t ps, uint64_t target, uint32_t w, uint32_t h, uint32_t format, bool dcc, std::vector<uint32_t>& ib);
bool FgHdrReplayDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib);
// Right after FgHdrUiSnapshot emitted this frame's copy: user data 0-1 pointed at a copy of the UI blend's descriptor
// table whose UI texture (T# +0x20) is an empty one, and in `cb_base` the snapshot's address for CB_COLOR0. The
// translator draws the blend once into the snapshot with them (and puts CB_COLOR0 and user data 0-1 back): the blend
// adds its full-screen dither without any UI (PPSA38500's b5196ef7 dithers every pixel, so a snapshot without it differs
// from the real frame by one float step in half the pixels, which frame generation takes for UI).
bool FgHdrUiBlendReplay(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint64_t* cb_base);
// Presenter thread: the guide buffer once allocated (a new DMA-BUF fd the caller owns), else -1.
int  FgBufferFd(uint64_t* size, uint64_t* generation);
// Presenter, at a flip: the set of boundary `want` (the boundary that flip follows, FgFlipBoundary), held until
// FgRelease; older ones are dropped. `want` 0 (unknown): the newest complete set newer than `after`.
bool FgTake(uint64_t after, FgFrame* out, uint64_t want = 0);
// The label tracker, at a flip of display buffer `index`, in GPU order: the last boundary before it is that flip's
// frame's (the title may already be a frame further on the GPU when the presenter shows the flip).
void     FgNoteFlip(int index);
// VideoOut, as it copies display buffer `index` for a flip: that flip's boundary (0: none known).
uint64_t FgFlipBoundary(int index);
// VideoOut, as the title registers a display buffer.
// A title with render presets gets its render size at start: the preset's when it starts with HLX, its own native
// one with the game's upscaler. 1: started at a preset's size, the game's upscaler is chosen now; 2: started at the
// native size, HLX is chosen now; 0: the size matches the choice. (Menu: a restart applies it.)
int  RenderSizeRestart();
// videoOut: whether the title was told its display is HDR (picks the profile's HDR final composite pass).
void NoteTitleHdr(bool hdr);
void FgAddDisplayBuffer(uint64_t addr, uint64_t size);
// The translator, before each draw: whether to report colour targets (frame generation is on, buffers are known).
bool FgWatchDisplay();
// The translator, at a draw into colour target `target`: if it lies in a display buffer, the frame of the newest
// emitted guides drew that buffer.
bool FgNoteDisplayWrite(uint64_t target); // (true: `target` is in a display buffer)
// VideoOut, at a flip of the buffer at `buffer` (index `index`): the guides of the frame whose image it holds,
// else FgFlipBoundary(index).
uint64_t FgFlipGuides(uint64_t buffer, int index);
void FgRelease(int set);
// KYTY_NATIVE_GPU_PASSTHROUGH (sk-native-poc): which draws and dispatches the translator's hooks act on, so the scan
// cuts them (nativeScanShadow.h) and the translator walks them in the stream. A superset of what the hooks match:
// a cut too many costs a stream item, one too few loses the hook. PassthroughHookMask: what to ask now (kPtHookNoCut:
// a hook acts on draws no cut stands for, such as every depth-writing draw; the buffer goes whole to the translator).
// kPtHookDepth: the depth-target route (a TAA that reads no depth): the scan notes every depth-writing draw's depth
// target and every dispatch's user data (PassthroughDepthNote) instead of the translator, with no cut.
enum : uint32_t { kPtHookShader = 1u, kPtHookDisplay = 2u, kPtHookPacket = 4u, kPtHookNoCut = 8u, kPtHookDepth = 16u };
uint32_t PassthroughHookMask();
// The scan, at a draw (`dispatch` false: the context registers `ctx`, 1024) or a dispatch (`shader` its CS, `sh` the
// SH registers, 1024) of a buffer that runs as written: what NoteDepthTarget and TaaCapture's depth donor take there.
void PassthroughDepthNote(bool dispatch, uint64_t shader, const uint32_t* ctx, const uint32_t* sh);
// A shader (PS or CS address) whose code hash the title profile names anywhere, or the PSSR route's scene pass:
// kPtShaderCut, or kPtShaderOnce where the hooks act on its first draw per boundary only (the HDR UI blend, keep-TAA).
// (kPtShaderOnce: the HDR UI blend; kPtShaderOnceB: keep-TAA; each its own first draw.)
// (kPtShaderHl: the HUD-less composite, whose hooks act at its first draw per boundary and its first into a display.)
enum : uint32_t { kPtShaderNone = 0u, kPtShaderCut = 1u, kPtShaderOnce = 2u, kPtShaderOnceB = 3u, kPtShaderHl = 4u };
uint32_t PassthroughHookShader(uint64_t addr);
// A colour target in a registered display buffer.
bool PassthroughHookDisplay(uint64_t base);
// The same for the eight colour targets of a draw at once (bit i: cb[i]), reading the display table once.
uint32_t PassthroughHookDisplayBits(const uint64_t* cb);
// Whether FgNoteDisplayWrite recorded a frame for a display buffer on this thread since the last call (clears it).
bool FgDisplayRecorded();
// A dispatch packet a boundary waits for (host-captured FSR3, TakeBoundary / SkipFsr3Dispatch by packet).
bool PassthroughHookPacket(uint64_t packet);

} // namespace NativeUpscaler
