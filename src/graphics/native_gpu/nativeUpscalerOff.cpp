// The answers of nativeUpscaler.h in a build without the upscaler (KYTY_NATIVE_UPSCALER off, and the tests that link the whole emulator): there is none.
#include "graphics/native_gpu/nativeUpscaler.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "graphics/presentation/postFx.h"

namespace NativeUpscaler {
bool Enabled() {
	return false;
}
void CaptureHost(uint64_t, uint64_t, uint64_t) {}
bool TaaWanted() {
	return false;
}
void TaaCapture(uint64_t, uint64_t, const uint32_t*, uint32_t, bool) {}
void ShaderCreated(uint64_t) {}
void TaaNoteIndirect(uint64_t, bool) {}
UpscaleCalls UpscaleCallsBy() { return UpscaleCalls::None; }
bool     StartsUpscaleCall(uint64_t) { return false; }
uint32_t UpscaleCallPackets(uint64_t*, uint32_t) { return 0; }
bool TaaRasterConsumerMatch(uint64_t) { return false; }
void TaaRasterCapture(uint64_t, const uint32_t*, uint32_t, uint64_t) {}
bool TaaBoundaryBeforeDispatch() { return false; }
bool TaaRasterShaderMatch(uint64_t) { return false; }
bool TakeRasterBoundary(uint64_t, uint64_t, const uint32_t*, uint32_t, uint64_t, uint64_t, uint32_t, uint32_t, Boundary*) { return false; }
bool DepthTargetWanted() {
	return false;
}
void NoteDepthTarget(uint64_t, uint32_t, uint32_t, uint32_t) {}
bool TakeBoundary(uint64_t, uint64_t, bool, Boundary*) {
	return false;
}
uint32_t CompositeUserData() {
	return 0;
}
bool CompositeDrawCount(uint32_t) {
	return false;
}
bool TakeComposite(uint64_t, uint64_t, const uint32_t*, uint32_t, Boundary*, uint64_t*) {
	return false;
}
uint64_t RefDoneAddr(uint64_t, bool) {
	return 0;
}
uint64_t EarlyCopiesDoneAddr(uint64_t, bool) {
	return 0;
}
bool SkipFsr3Dispatch(uint64_t) {
	return false;
}
void ReadTitleFiles() {}
bool TitleSupported() {
	return false;
}
RenderResolutionInfo RenderResolutionState() {
	return {};
}
void     RenderResolutionSet(int, int, bool) {}
void     RenderResolutionReprobe() {}
bool     RenderTableMapped() {
	return false;
}
Settings CurrentSettings() {
	return {};
}
void        ApplySettings(const Settings&) {}
int Sharpen() {
	return Libs::Graphics::PostFx::SharpenStep();
}
void SetSharpen(int step) {
	Libs::Graphics::PostFx::SetSharpenStep(step, false);
}
int Despeckle() {
	return 1;
}
void SetDespeckle(int) {}
bool DespeckleApplies(UpscalerKind) {
	return false;
}
bool CompositeSdrOnly() {
	return false;
}
bool GameStretches() {
	return false;
}
bool FullAskedMissing() {
	return false;
}
bool FgDynamicOnly() {
	return false;
}
bool UpscalerAvailable(UpscalerKind u) {
	return u != UpscalerKind::HlxFull; // (Game always is: the menu's cycle ends)
}
bool HlxDlssBuilt() {
	return true;
}
int PresetLevel(Preset) {
	return -1;
}
std::pair<uint32_t, uint32_t> LevelSize(int) {
	return {0, 0};
}
std::pair<uint32_t, uint32_t> TargetSize() {
	return {0, 0};
}
std::pair<uint32_t, uint32_t> OutputSize() {
	return {0, 0};
}
bool PssrRoute() { return false; }
bool OutputUnused() { return false; }
std::string Status() {
	return "Not available in this build.";
}
void FallbackTick() {}
void ClearRefusal() {}
void GpuComplete(uint64_t, bool) {}
bool PssrPacket(uint64_t, const uint32_t*, uint32_t, bool, bool, bool, Boundary*) {
	return false;
}
void PreparePssr() {}
void OutputComplete(uint64_t, bool) {}
bool EarlyStartWanted() {
	return false;
}
bool BoundaryGated(uint64_t) {
	return false;
}
void BoundarySubmitted(uint64_t, int) {} // (never given a fence here: no boundary is noted without EarlyStartWanted)
FrameGenMode FrameGen() {
	return FrameGenMode::Off;
}
bool FgHasHudless() {
	return false;
}
uint32_t FgDepthFlags() {
	return 1u;
}
void        SetFrameGen(FrameGenMode) {}
bool FrameGenRuns() { return false; }
int FrameGenCostMiB(FrameGenMode) { return -1; }
Picture::FrameGen::Grant FgAllowed() { return {}; }
bool FgHold(const Picture::FrameGen::Grant&) { return false; }
void FgLetGo() {}
void FgWorked() {}
void FgWorks() {}
void FgBroke(const char*) {}
void FgLost(const Picture::FrameGen::Grant&) {}
void FgFramesAre(Picture::Size) {}
std::string FrameGenStatus() {
	return {};
}
int FgBufferFd(uint64_t*, uint64_t*) {
	return -1;
}
void FgNoteFlip(int) {}
uint64_t FgFlipBoundary(int) {
	return 0;
}
int  RenderSizeRestart() {
	return 0;
}
void NoteTitleHdr(bool) {}
void FgAddDisplayBuffer(uint64_t, uint64_t) {}
bool FgHudlessWanted() {
	return false;
}
bool FgHudlessShaderMatch(uint64_t) { return false; }
void FgPssrDisplayDraw(uint64_t, uint64_t, uint32_t) {}
void PssrObserveDispatch(uint64_t, uint64_t) {}
void NoteKeepTaaShader(uint64_t, bool) {}
bool FgHudlessReplayDraw(uint64_t, const Picture::Adapters::Hud::DisplayTarget&, const uint32_t*, uint32_t, std::vector<uint32_t>&, uint32_t*) { return false; }
bool FgHdrUiSnapshot(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, bool, std::vector<uint32_t>&) { return false; }
bool FgHdrReplayDraw(const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
bool FgHdrUiBlendReplay(const uint32_t*, uint32_t, std::vector<uint32_t>&, uint64_t*) { return false; }
bool FgHdrReplayWanted() { return false; }
bool FgHudlessDisplayWanted(uint64_t) {
	return false;
}
bool FgHudlessDisplayCopy(const Picture::Adapters::Hud::DisplayTarget&, std::vector<uint32_t>&) {
	return false;
}
bool FgHudlessDraw(uint64_t, const uint32_t*, uint32_t, std::vector<uint32_t>&) {
	return false;
}
bool FgWatchDisplay() {
	return false;
}
bool FgNoteDisplayWrite(uint64_t) {
	return false;
}
uint64_t FgFlipGuides(uint64_t, int) {
	return 0;
}
bool FgTake(uint64_t, FgFrame*, uint64_t) {
	return false;
}
void FgRelease(int) {}
uint32_t PassthroughHookMask() {
	return 0;
}
void PassthroughDepthNote(bool, uint64_t, const uint32_t*, const uint32_t*) {}
uint32_t PassthroughHookShader(uint64_t) {
	return 0;
}
bool PassthroughHookDisplay(uint64_t) {
	return false;
}
uint32_t PassthroughHookDisplayBits(const uint64_t*) {
	return 0;
}
bool PassthroughHookPacket(uint64_t) {
	return false;
}
bool FgDisplayRecorded() {
	return false;
}
} // namespace NativeUpscaler
