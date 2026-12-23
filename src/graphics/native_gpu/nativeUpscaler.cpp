// Between the emulator and one game's run through graphics/picture/ (run/): what the run and the modules below it need of the emulator, filled in once.
#include "graphics/native_gpu/nativeUpscaler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/native_gpu/gemBacking.h"
#include "graphics/native_gpu/nativeShaderPatches.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/framegen/stageState.h"
#include "graphics/picture/gpu/codeCreated.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/gameRun.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/sharedImages.h"
#include "graphics/presentation/postFx.h"
#include "graphics/presentation/window/makoVariant.h"
#include "kernel/memory.h"
#include "loader/pssrUnlock.h"
#include "loader/renderDrsBounds.h"
#include "loader/renderModeTable.h"
#include "loader/renderResolution.h"
#include "loader/systemContent.h"

namespace NativeUpscaler {

extern Picture::Run::GameRun& g_run; // the one of this process

namespace {
using Libs::LibKernel::Memory::GetGemBacking;

// ---- Guest memory (graphics/picture/gpu/guestRead.h) ----
bool GuestCopy(uint64_t va, void* dst, size_t n) {
	auto* gem = GetGemBacking();
	return gem != nullptr && gem->ReadGuest(va, dst, n) == n;
}
Picture::Gpu::GuestBacking::Try GuestTryCopy(uint64_t va, void* dst, size_t n) {
	using Try = Picture::Gpu::GuestBacking::Try;
	auto* gem = GetGemBacking();
	if (gem == nullptr) return Try::NoBacking;
	bool busy = false;
	if (gem->TryReadGuest(va, dst, n, &busy) == n) return Try::Copied;
	return busy ? Try::NotNow : Try::NoBacking;
}

// Both while this file is initialised: long before the first packet, and before a thread that makes a buffer exists. The modules' own copies are
// constant-initialised, so the order in which the files are initialised does not matter.
[[maybe_unused]] const bool g_memory_given = [] {
	Picture::Gpu::SetGuestBacking({GuestCopy, GuestTryCopy, Libs::Graphics::NativeGpu::NativePatchedShaderHash, [] { return g_run.title.SlowReads(); }});
	Picture::Gpu::SetKfdOps({
	    .create = [](uint64_t bytes, bool uncached, uint32_t* handle, int* fd, uint64_t* va, uint64_t* kfd) {
		    auto* gem = GetGemBacking();
		    return gem != nullptr && gem->CreateKfdBuffer(bytes, uncached, handle, fd, va, kfd);
	    },
	    .free = [](uint32_t handle, int fd, uint64_t kfd) { GetGemBacking()->FreeKfdBuffer(handle, fd, kfd); }, // (what `create` made)
	    .drm_fd = [] { auto* gem = GetGemBacking(); return gem != nullptr ? gem->DrmFd() : -1; },
	    .gpu_id = [] { auto* gem = GetGemBacking(); return gem != nullptr ? gem->KfdGpuId() : 0u; },
	});
	return true;
}();

// ---- The loader ----
Picture::Adapters::Pssr::BaseSession PssrSessionNow() {
	const auto* s = Loader::PssrUnlock::Active();
	if (s == nullptr) return {};
	return {.on = true, .own_render_size = Loader::PssrUnlock::DynamicInputs(), .output = {s->title->output_w, s->title->output_h},
	        .render_size_ok = Loader::PssrUnlock::SessionRenderSizeOk};
}
Picture::Run::Emulator::ModeSizes ModeSizes(bool last_pass, bool start_plan) {
	const auto table = Loader::RenderModeTable::State();
	return {Picture::Titles::LevelsWritten(last_pass, start_plan, table), table.width, table.height, table.cin_width, table.cin_height};
}
} // namespace

// Constant-initialised: the run's objects are made from it while other files are initialised.
constexpr Picture::Run::Emulator kEmulator {
    .title_id =
        [] {
	        std::string id;
	        Loader::SystemContentParamSfoGetString("TITLE_ID", &id);
	        return id;
        },
    .pro_mode     = Loader::SystemContentIsTrinityMode,
    .mode_sizes   = ModeSizes,
    .pssr_session = PssrSessionNow,
    .pssr_largest_render =
        [] {
	        Picture::Size largest;
	        Loader::PssrUnlock::MaxRender(&largest.w, &largest.h);
	        return largest;
        },
    .pssr_undecided     = Loader::PssrUnlock::Deciding,
    .want_upsampling    = Loader::RenderDrsBounds::WantUpsampling,
    .writes_own_target  = [] { return Loader::RenderDrsBounds::State().target; },
    .sharpen_step       = Libs::Graphics::PostFx::SharpenStep,
    .set_sharpen_step   = Libs::Graphics::PostFx::SetSharpenStep,
    .mako_variant       = [] { return Libs::Graphics::MakoVariant::Epoch().load(std::memory_order_relaxed); },
    .wake_held          = Libs::Graphics::NativeGpu::ShadowWakeHeld,
    .graphics_waits_for = Libs::Graphics::NativeGpu::ShadowSetGfxInFence,
    .lend =
        {
            .give = [](uint64_t va, uint64_t bytes) -> uint64_t {
	            auto* gem = GetGemBacking();
	            return gem != nullptr ? gem->DemoteGuestRange(va, bytes, true) : 0;
            },
            .take = [](uint64_t va, uint64_t bytes) -> Picture::Memory::LentMemory::Ops::Taken {
	            auto* gem = GetGemBacking();
	            if (gem == nullptr) return {};
	            const uint32_t blocks = gem->PromoteGuestRange(va, bytes);
	            return {blocks, gem->GuestRangeResident(va, bytes)};
            },
        },
    .call_began     = Picture::LedgerCallBegan,
    .output_written = [](const uint32_t (&output)[8]) { Picture::LedgerOutputWritten(output), Picture::StampMade(output); },
    .picture_made   = [](const Picture::Adapters::CapturedFrame& frame) { Picture::StampMade(frame); },
    .guides_missing = Picture::LedgerMissing,
    .stamps         = Picture::LedgerStampOn,
    .stamp_with     = Picture::StampInstall,
};
Picture::Run::GameRun& g_run = *new Picture::Run::GameRun(kEmulator); // (its lines above ask for it at the first failed read)

// The game's threads and the start
void PreparePssr() { g_run.frames.Prepare(); }
void ShaderCreated(uint64_t code) { Picture::Gpu::CodeCreated(code); }
void CaptureHost(uint64_t pc, uint64_t frame, uint64_t packet) { g_run.frames.CaptureHost(pc, frame, packet); }

// The translator
bool TaaWanted() { return g_run.frames.TaaWanted(); }
void TaaCapture(uint64_t packet, uint64_t shader, const uint32_t* ud, uint32_t ud_have, bool compute_ring) {
	g_run.frames.TaaDispatch({.packet = packet, .shader = shader, .ud = ud, .have = ud_have, .compute_ring = compute_ring});
}
UpscaleCalls UpscaleCallsBy() { return g_run.frames.CallsBy(); }
bool StartsUpscaleCall(uint64_t shader) { return g_run.frames.BeginsCall(shader); }
uint32_t UpscaleCallPackets(uint64_t* packets, uint32_t room) { return g_run.frames.CallPackets(packets, room); }
uint32_t UpscaleCallCount() { return g_run.frames.CallCount(); }
void TaaNoteIndirect(uint64_t shader, bool compute_ring) { g_run.frames.TaaIndirect(shader, compute_ring); }
void TaaRasterCapture(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output) { g_run.frames.TaaDraw(shader, ud, have, output); }
bool TaaBoundaryBeforeDispatch() { return g_run.title.Profile().TaaIsDraw(); }
bool TaaRasterShaderMatch(uint64_t shader) { return g_run.frames.IsDrawnTaa(shader); }
bool TaaRasterConsumerMatch(uint64_t shader) { return g_run.frames.ReadsDrawnTaa(shader); }
bool TakeRasterBoundary(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t have, uint64_t output, uint64_t history, uint32_t w, uint32_t h, Boundary* boundary) {
	return g_run.frames.TakeRasterBoundary(packet, ps, ud, have, output, history, {w, h}, boundary);
}
bool DepthTargetWanted() { return g_run.frames.DepthTargetWanted(); }
void NoteDepthTarget(uint64_t base, uint32_t w, uint32_t h, uint32_t z_info) { g_run.frames.DepthTarget(base, {w, h}, z_info); }
bool TakeBoundary(uint64_t packet, uint64_t shader, bool compute_ring, Boundary* out) { return g_run.frames.TakeBoundary(packet, shader, compute_ring, out); }
uint32_t CompositeUserData() { return Picture::Adapters::Composite::LastPassUserData(g_run.title.Profile()); }
bool CompositeDrawCount(uint32_t count) {
	const auto& pass = g_run.title.Profile().last_pass;
	return pass && std::find(pass->vertex_counts.begin(), pass->vertex_counts.end(), count) != pass->vertex_counts.end();
}
bool TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have, Boundary* out, uint64_t* replacement_ud) {
	return g_run.frames.TakeComposite(packet, ps, ud, ud_have, out, replacement_ud);
}
bool SkipFsr3Dispatch(uint64_t packet) { return g_run.frames.SkipDispatch(packet); }
bool PssrPacket(uint64_t packet, const uint32_t* body, uint32_t count, bool compute_ring, bool cond_exec, bool barrier, Boundary* out) {
	return g_run.frames.TakePacket(packet, body, count, {compute_ring, cond_exec, barrier}, out);
}
void PssrObserveDispatch(uint64_t shader, uint64_t table) { g_run.frames.PacketDispatch(shader, table); }
void NoteKeepTaaShader(uint64_t shader, bool dispatch) { g_run.frames.MayKeepTaa(shader, dispatch); }
uint64_t RefDoneAddr(uint64_t id, bool compute) {
	return g_run.upscaler.MarkUse(compute ? Picture::Upscale::Reader::Compute : Picture::Upscale::Reader::Graphics, id);
}
uint64_t EarlyCopiesDoneAddr(uint64_t id, bool compute) {
	return g_run.upscaler.MarkUse(compute ? Picture::Upscale::Reader::EarlyCompute : Picture::Upscale::Reader::EarlyGraphics, id);
}
uint64_t StallStampAddr(uint64_t id, unsigned which) { return g_run.frames.StallStampAt(id, which); }
uint32_t PassthroughHookMask() { return g_run.frames.Hooks() | (g_run.flips.Watching() ? kPtHookDisplay : 0u); } // (not for LogDisplayPass, eight log lines)
void PassthroughDepthNote(bool dispatch, uint64_t shader, const uint32_t* ctx, const uint32_t* sh) { g_run.frames.DepthNote(dispatch, shader, ctx, sh); }
uint32_t PassthroughHookShader(uint64_t addr) { return g_run.frames.HookOf(addr); }
bool PassthroughHookPacket(uint64_t packet) { return g_run.frames.WaitsFor(packet); }

// The label tracker
void GpuComplete(uint64_t id, bool reached) {
	if (reached) g_run.flips.FramePassed(id);
	g_run.frames.InputsPassed(id, reached);
}
void OutputComplete(uint64_t id, bool reached) { g_run.frames.OutputPassed(id, reached); }
bool EarlyStartWanted() { return g_run.frames.StartsEarly(); }
bool BoundaryGated(uint64_t id) { return g_run.frames.Gated(id); }
void BoundarySubmitted(uint64_t id, int fence_fd) { g_run.frames.Submitted(id, Picture::OwnedFd(fence_fd)); }

// The menu
void ApplySettings(const Settings& s) { g_run.changes.Apply(s); }
void SetFrameGen(FrameGenMode m) { g_run.changes.SetFrameGen(m); }
void SetSharpen(int step) { g_run.changes.SetSharpen(step); }
void SetDespeckle(int mode) { g_run.changes.SetDespeckle(mode); }
void RenderResolutionSet(int kind, int value, bool now) { g_run.changes.SetRenderSize({static_cast<RenderResolution::Kind>(kind), value}, now); }
void RenderResolutionReprobe() { g_run.changes.FindBestAgain(); }
void ClearRefusal() { g_run.changes.ForgetRefusal(); }
std::string Status() { return g_run.notices.Line(); }
void FallbackTick() { g_run.notices.Tick(); }

void ReadTitleFiles() { g_run.title.ReadFiles(); }
void NoteTitleHdr(bool hdr) { g_run.title.ToldHdr(hdr); }
bool PssrRoute() { return g_run.title.PssrRoute(); }

// The menu's questions
bool TitleSupported() { return g_run.choices.Offered(); }
bool Enabled() { return g_run.choices.Offered(); }
bool RenderTableMapped() { return g_run.choices.TableMapped(); }
RenderResolutionInfo RenderResolutionState() {
	const auto now  = g_run.choices.Now();
	const auto seen = g_run.title.Table().Seen();
	const int  best = g_run.title.Table().BestLevel();
	return {.kind        = static_cast<int>(now.row),
	        .value       = now.row_value,
	        .mode_best_h = best >= 0 ? RenderResolution::LevelHeight(best) : 0,
	        .game_lo_h   = seen.lowest,
	        .game_hi_h   = seen.highest,
	        .now_h       = seen.now,
	        .probing     = g_run.title.Table().Finding()};
}
Settings CurrentSettings() { return g_run.choices.Now(); }
int Sharpen() { return kEmulator.sharpen_step(); }
int Despeckle() { return g_run.choices.Now().despeckle; }
bool DespeckleApplies(UpscalerKind u) { return u != UpscalerKind::Game && g_run.title.Profile().LastPassHasTable(); }
bool CompositeSdrOnly() { return g_run.title.OnlySdrIsKnown(); }
bool GameStretches() { return g_run.title.Profile().last_pass.has_value(); }
bool FullAskedMissing() { return g_run.choices.FullMissing(); }
bool FgDynamicOnly() { return g_run.title.Profile().framegen.dynamic_only; }
bool UpscalerAvailable(UpscalerKind u) { return g_run.changes.Available(u); }
bool HlxDlssBuilt() { return !Picture::Upscale::NetworkMissing(g_run.title.Switches().helper.paths, Picture::Upscale::Network::Dlss); }
int PresetLevel(Preset p) { return g_run.choices.LevelOf(p); }
namespace {
std::pair<uint32_t, uint32_t> Pair(Picture::Size size) { return {size.w, size.h}; }
} // namespace
std::pair<uint32_t, uint32_t> LevelSize(int level) { return Pair(Picture::Titles::LevelSize(level)); }
std::pair<uint32_t, uint32_t> OutputSize() { return Pair(g_run.choices.Output()); }
std::pair<uint32_t, uint32_t> TargetSize() { return Pair(g_run.choices.Target()); }
bool OutputUnused() { return g_run.choices.OutputUnused(); }
int RenderSizeRestart() { return g_run.choices.RestartForSize(); }
int FrameGenCostMiB(FrameGenMode m) { return static_cast<int>(g_run.guides.Stage().CostMiB(g_run.guides.ChoiceOf(m))); }
std::string FrameGenStatus() { return Picture::Control::FrameGenWaitsFor(g_run.guides.Stage().Now()); }

// Frame generation: the presenter
FrameGenMode FrameGen() { return g_run.choices.Now().framegen; }
bool FrameGenRuns() { return g_run.guides.Stage().Now().state == Picture::FrameGen::State::Running; }
Picture::FrameGen::Grant FgAllowed() { return g_run.guides.Stage().Allowed(g_run.guides.Chosen()); }
bool FgHold(const Picture::FrameGen::Grant& grant) { return g_run.guides.Stage().Hold(grant); }
void FgLetGo() { g_run.guides.Stage().LetGo(); }
void FgWorked() { g_run.guides.Stage().Worked(); }
void FgWorks() { g_run.guides.Stage().Works(); }
void FgBroke(const char* why) { g_run.guides.Stage().Broke(why); }
void FgLost(const Picture::FrameGen::Grant& grant) { g_run.guides.Stage().Lost(grant); }
void FgFramesAre(Picture::Size size) { g_run.guides.Stage().FramesAre(size); }
bool FgHasHudless() { return Picture::Adapters::Hud::HasWay(g_run.title.Profile()); }
uint32_t FgDepthFlags() { return g_run.guides.DepthFlags(); }
int FgBufferFd(uint64_t* size, uint64_t* generation) { return g_run.guides.Images().File(size, generation); }
bool FgTake(uint64_t after, FgFrame* out, uint64_t want) { return g_run.guides.Take(after, want, out, g_run.flips.Passed()); }
void FgRelease(int set) { g_run.guides.Release(set); }

// Which frame a flip shows
void FgAddDisplayBuffer(uint64_t addr, uint64_t size) { g_run.flips.AddBuffer(addr, size); }
uint64_t FgFlipGuides(uint64_t buffer, int index) { return g_run.flips.FrameOf(buffer, index); }
void FgNoteFlip(int index) { g_run.flips.FlipPassed(index); }
bool FgWatchDisplay() { return g_run.flips.Watching(); }
namespace {
thread_local bool t_display_recorded = false; // FgDisplayRecorded: the translator asks it apart
} // namespace
bool FgNoteDisplayWrite(uint64_t target) {
	const auto drawn   = g_run.flips.DrawInto(target);
	t_display_recorded = t_display_recorded || drawn.noted;
	return drawn.display;
}
bool FgDisplayRecorded() { return std::exchange(t_display_recorded, false); }
uint32_t PassthroughHookDisplayBits(const uint64_t* cb) {
	uint64_t targets[8];
	std::copy_n(cb, 8, targets);
	return g_run.flips.InDisplay(targets);
}
void FgPssrDisplayDraw(uint64_t ps, uint64_t target, uint32_t format) { g_run.flips.LogDisplayPass(ps, target, format); }

// The picture without HUD: the translator
bool FgHudlessWanted() { return g_run.hud.Wanted(); }
bool FgHudlessShaderMatch(uint64_t ps) { return g_run.hud.IsPass(ps); }
bool FgHudlessDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) { return g_run.hud.CopyScene(ps, ud, have, ib); }
bool FgHudlessReplayDraw(uint64_t ps, const Picture::Adapters::Hud::DisplayTarget& target, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib,
                         uint32_t* first_register) {
	return g_run.hud.EmptyHud(ps, target, ud, have, ib, first_register);
}
bool FgHudlessDisplayWanted(uint64_t ps) { return g_run.hud.CopiesDisplay(ps); }
bool FgHudlessDisplayCopy(const Picture::Adapters::Hud::DisplayTarget& target, std::vector<uint32_t>& ib) { return g_run.hud.CopyDisplay(target, ib); }
bool FgHdrReplayWanted() { return g_run.hud.HdrWanted(); }
bool FgHdrUiSnapshot(uint64_t ps, uint64_t target, uint32_t w, uint32_t h, uint32_t format, bool dcc, std::vector<uint32_t>& ib) {
	return g_run.hud.SaveScene(ps, {.base = target, .size = {w, h}, .format = format, .dcc = dcc}, ib);
}
bool FgHdrUiBlendReplay(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint64_t* cb_base) {
	return (*cb_base = g_run.hud.EmptyHdrHud(ud, have, ib)) != 0;
}
bool FgHdrReplayDraw(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) { return g_run.hud.ReplaceScene(ud, have, ib); }

} // namespace NativeUpscaler
