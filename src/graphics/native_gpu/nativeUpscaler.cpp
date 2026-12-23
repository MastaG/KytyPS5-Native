// Between the emulator and one game's run through graphics/picture/ (run/): what the run and the modules below it need of the emulator, filled in once.
#include "graphics/native_gpu/nativeUpscaler.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/native_gpu/gemBacking.h"
#include "graphics/native_gpu/nativeShaderPatches.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/presentation/postFx.h"
#include "graphics/presentation/window/makoVariant.h"
#include "kernel/memory.h"
#include "loader/pssrUnlock.h"
#include "loader/renderDrsBounds.h"
#include "loader/renderModeTable.h"
#include "loader/systemContent.h"

namespace NativeUpscaler {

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
	Picture::Gpu::SetGuestBacking({GuestCopy, GuestTryCopy, Libs::Graphics::NativeGpu::NativePatchedShaderHash, [] { return g_title.SlowReads(); }});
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
constexpr Picture::Run::Emulator kEmulatorHere {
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
constinit const Picture::Run::Emulator& kEmulator = kEmulatorHere;

void ReadTitleFiles() { g_title.ReadFiles(); }
void NoteTitleHdr(bool hdr) { g_title.ToldHdr(hdr); }
bool PssrRoute() { return g_title.PssrRoute(); }

} // namespace NativeUpscaler
