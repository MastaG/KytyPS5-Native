// The answers to the five headers of graphics/picture/run/ in a build without the upscaler (KYTY_NATIVE_UPSCALER off, and the tests that link the whole
// emulator): there is none. In the order of the headers, as nativeUpscaler.cpp.
#include "graphics/native_gpu/nativeUpscaler.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "graphics/presentation/postFx.h"

namespace Picture::Run {

// ---- run/record.h: the translator ----
Translation::Translation() {}
Translation::~Translation() {}
void Translation::Translated() {}
void BufferEnds() {}
bool Enabled() { return false; }
bool TaaWanted() { return false; }
void TaaCapture(uint64_t, uint64_t, const uint32_t*, uint32_t, bool) {}
void TaaNoteIndirect(uint64_t, bool) {}
void NoteKeepTaaShader(uint64_t, bool) {}
bool DepthTargetWanted() { return false; }
void NoteDepthTarget(uint64_t, uint32_t, uint32_t, uint32_t) {}
bool TaaBoundaryBeforeDispatch() { return false; }
bool TaaRasterShaderMatch(uint64_t) { return false; }
bool TaaRasterConsumerMatch(uint64_t) { return false; }
void TaaRasterCapture(uint64_t, const uint32_t*, uint32_t, uint64_t) {}
bool TakeRasterBoundary(uint64_t, uint64_t, const uint32_t*, uint32_t, uint64_t, uint64_t, uint32_t, uint32_t, Boundary*) { return false; }
bool TakeBoundary(uint64_t, uint64_t, bool, Boundary*) { return false; }
bool SkipFsr3Dispatch(uint64_t) { return false; }
uint32_t CompositeUserData() { return 0; }
bool CompositeDrawCount(uint32_t) { return false; }
bool TakeComposite(uint64_t, uint64_t, const uint32_t*, uint32_t, Boundary*, uint64_t*) { return false; }
bool TakeEffectsPass(uint64_t, const uint32_t*, uint32_t, EffectsDraw*) { return false; }
bool ToneCurveWanted() { return false; }
bool TakeToneTable(uint64_t, const uint32_t*, uint32_t, ToneDispatch*) { return false; }
bool PssrPacket(uint64_t, const uint32_t*, uint32_t, bool, bool, bool, Boundary*) { return false; }
void PssrObserveDispatch(uint64_t, uint64_t) {}
uint64_t RefDoneAddr(uint64_t) { return 0; }
uint64_t EarlyCopiesDoneAddr(uint64_t) { return 0; }
uint64_t EffectsDrawDoneAddr(uint64_t) { return 0; }
uint64_t StallStampAddr(uint64_t, unsigned) { return 0; }
UpscaleCalls UpscaleCallsBy() { return UpscaleCalls::None; }
bool StartsUpscaleCall(uint64_t) { return false; }
uint32_t UpscaleCallPackets(uint64_t*, uint32_t) { return 0; }
uint32_t UpscaleCallCount() { return 0; }
bool FgHudlessWanted() { return false; }
bool FgHudlessShaderMatch(uint64_t) { return false; }
bool FgHudlessDraw(uint64_t, const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
bool FgHudlessReplayDraw(uint64_t, const Adapters::Hud::DisplayTarget&, const uint32_t*, uint32_t, std::vector<uint32_t>&, uint32_t*) { return false; }
bool FgHudlessDisplayWanted(uint64_t) { return false; }
bool FgHudlessDisplayCopy(const Adapters::Hud::DisplayTarget&, std::vector<uint32_t>&) { return false; }
bool FgHdrReplayWanted() { return false; }
bool FgHdrUiSnapshot(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, bool, std::vector<uint32_t>&) { return false; }
bool FgHdrUiBlendReplay(const uint32_t*, uint32_t, std::vector<uint32_t>&, uint64_t*) { return false; }
bool FgHdrReplayDraw(const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
bool FgWatchDisplay() { return false; }
bool FgNoteDisplayWrite(uint64_t) { return false; }
bool FgDisplayRecorded() { return false; }
void FgPssrDisplayDraw(uint64_t, uint64_t, uint32_t) {}
uint32_t PassthroughHookMask() { return 0; }
void PassthroughDepthNote(bool, uint64_t, const uint32_t*, const uint32_t*) {}
uint32_t PassthroughHookShader(uint64_t) { return 0; }
uint32_t PassthroughHookDisplayBits(const uint64_t*) { return 0; }
bool PassthroughHookPacket(uint64_t) { return false; }

// ---- run/marks.h: the label tracker ----
void GpuComplete(uint64_t, bool) {}
void OutputComplete(uint64_t, bool) {}
bool EarlyStartWanted() { return false; }
bool BoundaryGated(uint64_t) { return false; }
void BoundarySubmitted(uint64_t, int) {} // (never given a fence here: no boundary is noted without EarlyStartWanted)
void FgNoteFlip(int) {}

// ---- run/present.h: VideoOut and the presenter ----
FrameGenMode FrameGen() { return FrameGenMode::Off; }
bool FrameGenRuns() { return false; }
FrameGen::Machine FrameGenNow() { return {}; }
float UpscalerMs() { return 0; }
std::string GameUpscalerLabel() { return ""; }
FrameGen::Grant FgAllowed() { return {}; }
bool FgHold(const FrameGen::Grant&) { return false; }
void FgLetGo() {}
void FgWorked() {}
void FgWorks() {}
void FgBroke(FrameGen::Trouble) {}
void FgUnusable(FrameGen::Unfit) {}
FrameGen::Hud::Wish FgHudMoves() { return FrameGen::Hud::Wish::Off; }
void FgLost(const FrameGen::Grant&, FrameGen::Ended) {}
void FgFramesAre(Size) {}
void FgScreenIs(Size) {}
bool FgHasHudless() { return false; }
uint32_t FgDepthFlags() { return 0; }
int FgBufferFd(uint64_t*, uint64_t*) { return -1; }
bool FgTake(uint64_t, FgFrame*, uint64_t) { return false; }
void FgRelease(int) {}
void FgAddDisplayBuffer(uint64_t, uint64_t) {}
uint64_t FgFlipGuides(uint64_t, int) { return 0; }
void NoteTitleHdr(bool) {}

// ---- run/desk.h: the Home menu ----
bool TitleSupported() { return false; }
bool CompositeSdrOnly() { return false; }
bool GameStretches() { return false; }
Picture::Control::OwnMade GameMade() { return {}; }
bool FgDynamicOnly() { return false; }
bool PssrRoute() { return false; }
Settings CurrentSettings() { return {}; }
void ApplySettings(const Control::Change&) {}
bool UpscalerAvailable(UpscalerKind u) { return u == UpscalerKind::Game; } // (the menu's cycle over them ends there)
bool UpscalerLibraryMissing(UpscalerKind u) { return Upscale::Of(u).comes != Upscale::Library::WithTheHelper; }
UpscalerKind ChosenUpscaler() { return UpscalerKind::Game; }
UpscalerKind KeptUpscaler() { return UpscalerKind::Game; }
bool PicksUpscaler() { return false; }
void TryUpscalerAgain() {}
std::string QssrAgain() { return {}; }
InFrameOffer UpscalerInFrame() { return {}; }
int PresetLevel(Preset) { return -1; }
std::pair<uint32_t, uint32_t> LevelSize(int) { return {0, 0}; }
std::pair<uint32_t, uint32_t> OutputSize() { return {0, 0}; }
std::pair<uint32_t, uint32_t> TargetSize() { return {0, 0}; }
int PassLines() { return 0; }
int MadeLines() { return 0; }
bool OutputUnused() { return false; }
PacketSize PacketRenderSize() { return {}; }
int SceneLines() { return 0; }
bool RenderTableMapped() { return false; }
bool RenderTableOutOfReach() { return false; }
RenderResolutionInfo RenderResolutionState() { return {}; }
void RenderResolutionSet(int, int, bool) {}
void RenderResolutionReprobe() {}
int RenderSizeRestart() { return 0; }
bool UpscalerCanChange() { return false; }
void ModeSizesChanged() {}
int Sharpen() { return Libs::Graphics::PostFx::SharpenStep(); }
void SetSharpen(int step) { Libs::Graphics::PostFx::SetSharpenStep(step, false); }
int Despeckle() { return 0; }
void SetDespeckle(int) {}
bool DespeckleApplies(UpscalerKind) { return false; }
Control::ToneCurve ToneCurveChosen() { return Control::ToneCurve::Game; }
void SetToneCurve(Control::ToneCurve) {}
bool ToneCurveOffered() { return false; }
bool GameSharpens() { return false; }
void SetFrameGen(FrameGenMode) {}
int FrameGenCostMiB(FrameGenMode) { return -1; }
Control::MemBudget MenuBudget(const Control::ImageSettings*) { return {}; }
bool UpscalerFitsItsImages() { return true; }
uint32_t MenuBudgetChanges() { return 0; }
std::string Status() { return "Not available in this build."; }
void FallbackTick() {}
void ClearRefusal() {}

// ---- run/start.h: the start of a game and its own threads ----
void ReadTitleFiles() {}
void PreparePssr() {}
void ShaderCreated(uint64_t) {}
void CaptureHost(uint64_t, uint64_t, uint64_t) {}
void TakeQssr(const std::filesystem::path&) {}
void GameWillEnd() {}
void GameEnds() {}
void EndsWithTheGpuIdle() {}
void GameEndedWithTheGpuIdle() {}
int CheckQssr(const Loader::SymbolDatabase&, Gpu::CallWalk, bool) { return std::puts("Not available in this build."), 1; }

} // namespace Picture::Run
