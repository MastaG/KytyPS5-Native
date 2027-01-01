// What the translator asks of a game's run, on the thread that translates its command buffers, or scans those that run as the game wrote them (RECORD).
// None of it waits, allocates GPU memory, reads a file or starts a program.
//
// At a pass or a packet of the game's that asks for its picture to be upscaled, work goes into the game's commands:
//
//   [the game's passes] -> its images copied -> an end mark, and a gate that the CPU holds -> the upscaler's picture copied back -> [the rest]
//
// The copies are compute programs that read and write the game's images through the game's own descriptors, so the texture unit does the tiling, DCC and
// HTILE work exactly as for the game's passes. The gate is host memory, never visible to the GPU: the ring stays free while the CPU holds the rest of the frame.
// Where the passes are in an executable its title profile says (KYTY_UPSCALER_PROFILE, beta/title-profiles). Nothing replaces the game's work before the
// check at run time has matched the live bindings.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "graphics/picture/gpu/touchedRegisters.h"
#include "graphics/picture/run/answers.h"

namespace Picture::Adapters::Hud {
struct DisplayTarget;
}

namespace Picture::Run {

// What the translator restores from its own shadow of the title's state after the inserted work.
using Gpu::kTouchedSh;

// ---- One translation of a command buffer, or of a part of one ----
// What the functions below do on this thread between its making and Translated counts once Accept says that the commands go to the GPU. Commands can be thrown
// away instead: refused and translated once more in another way, left to Kyty's own command processor, or dropped with the rest of their buffer. What they did
// is taken back then, at the end of this object: nobody waits for their frames any more, and those of the game's wait for their passes again. One at a time on
// a thread, which is where it is made; from Translated on it can go to another. It costs nothing while no frame is met.
struct Written;
class Translation {
public:
	Translation();
	~Translation();
	Translation(Translation&& other) noexcept: written_(std::move(other.written_)) {} // (from Translated on)
	Translation& operator=(Translation&&) = delete;

	void Translated();
	void Accept() { written_ = nullptr; }

private:
	std::shared_ptr<Written> written_;
};
// No other translation of this buffer comes: a frame that was taken back and not met again since is over.
void BufferEnds();

bool Enabled(); // the running game is one that Kyty can upscale (desk.h, TitleSupported)

// ---- A game's own TAA ----
// Its title's profile is loaded: TaaCapture is wanted at every DISPATCH_DIRECT.
bool TaaWanted();
// At a DISPATCH_DIRECT (gfx ring), before TakeBoundary: `packet` its guest address, `shader` the compute program, `ud` COMPUTE_USER_DATA_0..15 (bit i of
// `ud_have`: register i was written). When the shader is the profile's TAA pass, its inputs are read through the profile's paths and queued for TakeBoundary.
void TaaCapture(uint64_t packet, uint64_t shader, const uint32_t* ud, uint32_t ud_have, bool compute_ring = false);
// At a DISPATCH_INDIRECT while a TAA profile is loaded: counted for the diagnostic (not captured).
void TaaNoteIndirect(uint64_t shader, bool compute_ring);
// At a full-screen draw (its pixel shader) or a dispatch of a TAA title: a pass that needs the game's TAA keeps it for a moment (adapters/taa/keepTaa.h).
void NoteKeepTaaShader(uint64_t shader, bool dispatch);
// A TAA that reads no depth (taa.depth null): the translator reports each draw's depth target (DB_Z_WRITE_BASE,
// DB_DEPTH_SIZE_XY, DB_Z_INFO) while depth writes are on; the TAA takes the latest one of its size.
bool DepthTargetWanted();
void NoteDepthTarget(uint64_t base, uint32_t w, uint32_t h, uint32_t z_info);
// A TAA that is a draw: its inputs are captured there, and the boundary of the pass that reads its result comes before that dispatch.
bool TaaBoundaryBeforeDispatch();
bool TaaRasterShaderMatch(uint64_t shader);
bool TaaRasterConsumerMatch(uint64_t shader);
void TaaRasterCapture(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output);
// Before that draw: replaces it. Only once the pass that reads its result has shown with which descriptor it does; until
// then, and when that changes, the work goes before that pass instead (TakeBoundary), and the draw runs.
bool TakeRasterBoundary(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t have,
                        uint64_t output, uint64_t history, uint32_t w, uint32_t h, Boundary* boundary);

// ---- Work goes in ----
// At a dispatch, or a draw that reads a TAA's result: true when a frame waits for it (its passes were seen by CaptureHost or TaaCapture) and
// `out` holds work for this place: the upscaler's, frame generation's, or a scene copied for the last pass.
bool TakeBoundary(uint64_t packet, uint64_t shader, bool compute_ring, Boundary* out);
// At every dispatch: true when it belongs to the game's own upscaling of a frame that the upscaler takes, or that must not run (the game's
// upscaler has lent its memory). Not for its last pass: that one is TakeBoundary's.
bool SkipFsr3Dispatch(uint64_t packet);
// The game's last pass, a draw that shows the scene and its UI over it, on titles where the upscaler works there (adapters/composite):
// the first of the two user data registers that TakeComposite replaces, and whether a draw of `count` vertices can be that pass.
uint32_t CompositeUserData();
bool     CompositeDrawCount(uint32_t count);
// Before a full-screen draw: true when it is that pass and `out` holds work. `replacement_ud`: what the two registers must point to for this
// draw, so that it reads the upscaler's picture; stays 0 when it shows the game's own scene.
bool TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have,
                   Boundary* out, uint64_t* replacement_ud);
// Before a full-screen draw that may be the pass that puts the scene and its effects together (adapters/composite/effectsPass.h). True: this draw gets `out`.
bool TakeEffectsPass(uint64_t ps, const uint32_t* ud, uint32_t ud_have, EffectsDraw* out);
// Before a dispatch on the graphics ring that may make the game's tone table (toneRoute.h). True: this dispatch gets `out`. Wanted: false for most titles.
bool ToneCurveWanted();
bool TakeToneTable(uint64_t shader, const uint32_t* ud, uint32_t ud_have, ToneDispatch* out);
// At a PSSR packet, a NOP that libPsml writes (`body`: its `count` words, graphics/guest_gpu/pssr.h). True when `out` holds work that writes its
// output: the upscaler's or plain scaling's, by KYTY_NATIVE_PSSR (Pssr::Mode in adapters/pssr/packetCheck.h). `cond_exec`: it lies in
// a conditional range; `barrier`: the translator can emit its full barrier here.
bool PssrPacket(uint64_t packet, const uint32_t* body, uint32_t count, bool compute_ring, bool cond_exec, bool barrier,
                Boundary* out);
// At a dispatch on the graphics ring, with its descriptor table: the pass of a PSSR title that has the scene's projection (Pssr::SceneProjection), or its own
// TAA, which runs although the PSSR route is open.
void PssrObserveDispatch(uint64_t shader, uint64_t table);

// ---- Where the GPU writes that it is done; 0: nowhere ----
// The id of a boundary goes there (RELEASE_MEM at end of pipe) behind the last of its work that uses the upscaler's shared images: they are freed only after that
// (upscale/sharedImages.h; not with KYTY_HLX_DEFER_FREE=0).
uint64_t RefDoneAddr(uint64_t id);
// The same for a boundary without a gate whose copies write those images (Boundary::early_copies).
uint64_t EarlyCopiesDoneAddr(uint64_t id);
// And for EffectsDraw::images_of, behind that draw.
uint64_t EffectsDrawDoneAddr(uint64_t id);
// KYTY_NATIVE_UPSCALER_STALL=1 (diagnostic): the GPU's clock at a gated boundary's end (`which` 0) and where the frame resumes after the gate (1), to measure
// the whole stall.
uint64_t StallStampAddr(uint64_t id, unsigned which);

// ---- The frame ledger (KYTY_FRAME_LEDGER) ----
// Which dispatch is the first packet of an upscale call the title data names, whatever upscaler is on.
// ByShader: a title's TAA pass; TaaCapture and TaaNoteIndirect tell the ledger when they meet it, StartsUpscaleCall answers where they are not
// asked. ByPacket: the first jobs of the FSR 3 invocations not taken yet (UpscaleCallPackets writes at most `room` of them and says how many),
// asked again only when UpscaleCallCount has changed. None: no dispatch (a raster TAA is a draw; on the PSSR route the PSSR packets are the calls).
UpscaleCalls UpscaleCallsBy();
bool         StartsUpscaleCall(uint64_t shader);
uint32_t     UpscaleCallPackets(uint64_t* packets, uint32_t room);
uint32_t     UpscaleCallCount();

// ---- Frame generation's picture without HUD ----
// Made inside the frame. adapters/hud/ways.h explains the ways to it and which a title has; the functions that follow are their steps. Those with `ib` add
// commands to it and say true; the translator puts barriers round them and the title's registers back (compute: kTouchedSh). `ps`, `ud`, `have`: the draw's
// pixel shader and its user data registers.
bool FgHudlessWanted(); // now, for any way
bool FgHudlessShaderMatch(uint64_t shader); // the title's pass that draws the scene into the display, of the output it has now
// scene: before a draw into a display buffer.
bool FgHudlessDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib);
// replay: before the pass is drawn once with an empty HUD. `first_register`: of the eight it sets.
bool FgHudlessReplayDraw(uint64_t ps, const Adapters::Hud::DisplayTarget& target, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib,
                         uint32_t* first_register);
// display: whether the display is copied after this draw, and the copy (replay and hdr end with it too).
bool FgHudlessDisplayWanted(uint64_t ps);
bool FgHudlessDisplayCopy(const Adapters::Hud::DisplayTarget& target, std::vector<uint32_t>& ib);
// hdr: whether it holds; before a draw that may be the HUD's, with its first colour target; before the HUD is drawn again, empty, into `cb_base`;
// before the last pass is drawn once without HUD.
bool FgHdrReplayWanted();
bool FgHdrUiSnapshot(uint64_t ps, uint64_t target, uint32_t w, uint32_t h, uint32_t format, bool dcc, std::vector<uint32_t>& ib);
bool FgHdrUiBlendReplay(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint64_t* cb_base);
bool FgHdrReplayDraw(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib);

// ---- Which frame a display buffer shows ----
// Before each draw: whether to report colour targets (there is a guide buffer, and display buffers are known).
bool FgWatchDisplay();
// At a draw into colour target `target`: if it lies in a display buffer (true), the frame of the newest emitted guides drew that buffer.
bool FgNoteDisplayWrite(uint64_t target);
// Whether FgNoteDisplayWrite recorded a frame for a display buffer on this thread since the last call (clears it).
bool FgDisplayRecorded();
// (diagnostic, frame generation on the PSSR route) logs the first full-screen draws into a video-out buffer: shader hash and CB format.
void FgPssrDisplayDraw(uint64_t shader, uint64_t target, uint32_t format);

// ---- KYTY_NATIVE_GPU_PASSTHROUGH ----
// A command buffer runs as the game wrote it and is only scanned, and the scan takes out what the functions above have to see (nativeScanShadow.h,
// adapters/passFilter.h). PassthroughHookMask says what to look for now: shaders, display buffers, packets that a frame waits for. kPtHookDepth takes nothing
// out: the scan notes the depth image of every draw that writes one and the user data of every dispatch (PassthroughDepthNote), for a TAA that names no depth.
uint32_t PassthroughHookMask();
// `ctx`: the context registers, for a draw; `shader`, `sh`: the compute shader and the SH registers, for a dispatch.
void PassthroughDepthNote(bool dispatch, uint64_t shader, const uint32_t* ctx, const uint32_t* sh);
uint32_t PassthroughHookShader(uint64_t addr); // kPtShader...: how often the passes with this shader are taken out
// Which of a draw's eight colour targets lie in a registered display buffer (bit i: cb[i]).
uint32_t PassthroughHookDisplayBits(const uint64_t* cb);
// A dispatch that a frame waits for (TakeBoundary, SkipFsr3Dispatch).
bool PassthroughHookPacket(uint64_t packet);

} // namespace Picture::Run
