#include "graphics/picture/run/title.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/calibration/findings.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/pssrRoute.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/titles/drsWatch.h"
#include "graphics/picture/titles/profileReader.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/startPlan.h"
#include "graphics/picture/titles/titleCheck.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "loader/renderModeTable.h"
#include "loader/systemContent.h"

namespace NativeUpscaler {

// ---- What is known of the title (graphics/picture/titles/profileReader.h) ----
const TitleProfile& Prof() {
	static const TitleProfile p = [] {
		std::string id;
		Loader::SystemContentParamSfoGetString("TITLE_ID", &id);
		return Titles::ProfileOf(g_switches.title.profile, g_switches.title.profile_folder, id);
	}();
	return p;
}
// The plan this start's render size comes from.
const Titles::StartPlan& Plan() {
	static const auto plan = Titles::ReadStartPlan(g_switches.title.start_plan, Prof().start_sizes, g_switches.title.start_plan_scaled);
	return plan;
}
// KYTY_UPSCALER_PROCMEM (any value; a diagnostic, slow on the translator), on titles whose final composite reads a table. Asked at a
// failed read, not before: the profile needs the title id.
bool GuestProcMemWhenBusy() {
	static const bool on = Prof().LastPassHasTable() && g_switches.title.slow_reads;
	return on;
}

// The sizes the render mode table wrote at this start, when the title's env file asks for them (KYTY_UPSCALER_RR_COMPOSITE=1): the composite
// route then works at one of them. Decided at the first question, which comes after the loader has patched the executable.
Titles::WrittenSize& Written() {
	static auto& size = *[] {
		if (!g_switches.title.written_size) return new Titles::WrittenSize({});
		const TitleProfile& P       = Prof();
		const auto          table   = Loader::RenderModeTable::State();
		const auto          written = Titles::LevelsWritten(P.taa && P.last_pass, Plan().applied, table);
		LogJson("{\"event\":\"rr_composite\",\"level\":%d,\"render\":[%d,%d],\"cinematic_level\":%d,\"cinematic\":[%d,%d],\"why\":\"%s\"}", written.first,
		        table.width, table.height, written.second, table.cin_width, table.cin_height, written.why);
		return new Titles::WrittenSize(written);
	}();
	return size;
}
// The render size is fixed for this start: by a startup render preset plan, or by the render mode table.
bool StartupSized() {
	return Plan().applied || Written().Now() > 0;
}
Titles::Sizing Sizing() {
	return {.table = Prof().render_sizes.has_value(), .at_start = StartupSized(), .plan_lines = Plan().lines};
}

bool CompositeHdr() {
	if (!Prof().LastPassHasHdr()) return false;
	const int seen = g_composite_seen.load(std::memory_order_relaxed);
	return seen >= 0 ? seen == 1 : g_title_hdr.load(std::memory_order_relaxed);
}
// How the scene is that the last pass in use shows. A title without a known last pass: the defaults.
Picture::Facts::LastPassShader LastPassScene() {
	const auto& pass = Prof().last_pass;
	return !pass ? Picture::Facts::LastPassShader {} : CompositeHdr() ? *pass->hdr : pass->sdr;
}

namespace {
// ---- A TAA found in the game's files but never studied (picture/adapters/calibration) --------------------------------
// While it is measured the game's own TAA runs, and nothing is upscaled or made between.
std::string CalibrationPath() { // beside the profile, unless KYTY_UPSCALER_CALIBRATION names it
	if (const auto& file = g_switches.title.calibration) return *file;
	std::string out = Prof().path;
	if (out.empty()) return {};
	if (out.ends_with(".json")) out.resize(out.size() - 5);
	return out + ".calibration.json";
}
} // namespace

Calibration::Calibrator& TheCalibration() {
	static auto& calibration = *[] { // (never freed: its thread runs until the process ends)
		const TitleProfile&              P = Prof();
		Calibration::Calibrator::Options o;
		if (P.calibration) {
			o.wanted = true;
			for (const auto& path: P.calibration->buffers) o.rules.blocks.push_back({true, path});
			for (const auto& path: P.calibration->tables) o.rules.blocks.push_back({false, path});
			o.rules.jitter_from_image = P.calibration->jitter_from_image;
			o.buffer_bytes            = P.calibration->buffer_bytes;
			o.file                    = {CalibrationPath(), P.sha256, P.taa->shader};
		}
		o.own_thread = P.LastPassHasTable();
		return new Calibration::Calibrator(std::move(o));
	}();
	return calibration;
}
void ReadCalibration() {
	if (Prof().calibration) TheCalibration().ReadFile();
}
bool Calibrating() { return Prof().calibration && TheCalibration().Measuring(); }
bool CalibratedExposure() { // the TAA writes colour x exposure, so the upscaler's output is scaled likewise
	const auto* found = TheCalibration().Found();
	return found != nullptr && found->exposure.has_value();
}
bool CalibratedHlxFlags(uint32_t* flags) {
	const auto* found = TheCalibration().Found();
	if (found != nullptr) *flags = Calibration::CreationFlags(*found, Prof().ViewDepth());
	return found != nullptr;
}

// On the game thread, at a dispatch from the profile's verified return address (CaptureHost).
void CheckTitle() {
	const bool ours = Titles::IsProfiledTitle(Prof());
	if (ours) {
		EnsureSettings();
		if (const auto& at = g_switches.diagnostics.floats_at) Titles::ProbeFloats(*at);
	}
	g_title_state = ours ? 1 : -1;
}

void ReadTitleFiles() { (void)Plan(); } // (which asks the profile)

// A TAA is seen only once the game draws in 3D. Its profile is for this title and version (the run script chose it), so the settings are there from
// the start; nothing is replaced before the pass has been found and checked.
bool TitleSupported() {
	if (Prof().taa) {
		EnsureSettings();
		return true;
	}
	return g_title_state.load(std::memory_order_acquire) == 1;
}

namespace {
void KeepCheckResult() {
	const TitleProfile& P = Prof();
	WriteCheckResult(g_switches.title.runtime_results.value_or(CheckResultPath(P.path)), {.sha256 = P.sha256, .title = P.title}, g_check.Result());
}
} // namespace

// Frame generation `fg` once the title is slow. `frames` counts its frames (TAA route: those of the check; PSSR route: the packets handed to
// the upscaler). On a thread of its own: it waits.
void FrameGenWhenSlow(FrameGenMode fg, const std::atomic<int>& frames) {
	const auto fps = g_automatic.WaitUntilSlow(frames, {.now = MonoSec, .sleep = [](int s) { std::this_thread::sleep_for(std::chrono::seconds(s)); }});
	if (!fps) return;
	SetFrameGen(fg);
	LogJson("{\"event\":\"auto\",\"framegen\":\"%s\",\"real_fps\":%.1f}", FrameGenName(fg), *fps);
}
void InputProven() {
	std::thread([] {
		KeepCheckResult();
		const FrameGenMode fg = g_automatic.TakeFrameGen(); // (before the upscaler: a choice of the player's from here on stands)
		if (const auto up = g_automatic.TakeUpscaler()) {
			Settings s = CurrentSettings();
			s.upscaler = *up;
			ApplySettings(s);
			LogJson("{\"event\":\"auto\",\"upscaler\":\"%s\"}", UpscalerName(s.upscaler));
		}
		if (fg == FrameGenMode::Off) return;
		if (g_automatic.FrameGenWhenSlow()) {
			FrameGenWhenSlow(fg, g_check.GoodFrames());
		} else {
			SetFrameGen(fg);
			LogJson("{\"event\":\"auto\",\"framegen\":\"%s\"}", FrameGenName(fg));
		}
	}).detach();
}
void InputNotReadable() {
	std::thread(KeepCheckResult).detach();
}

bool RuntimeVerified() {
	return g_check.Passed();
}
bool UpscalerAhead() {
	const auto run  = g_session.Now();
	const bool busy = Upscale::Busy(run, GetMode() == Mode::Hlx); // (a start that failed is over)
	if (!busy || !Upscale::MayStart(run)) return busy;
	// Still to be asked for. Not one that cannot come here, or not in this scene: frame generation would wait for it for ever.
	if (PssrSession()) return FgChoice().maker == Guides::Maker::None || PssrFrameGen(); // (Pssr::Reason::Settings)
	return !InputUnusable() && !(CompositeSdrOnly() && g_title_hdr.load()) && !(CompositeRouteWanted() && g_render_size.RefusedSize() != Picture::Size {});
}
bool InputUnusable() { // (a check that gave up can still pass later)
	return (g_check.GaveUp() && !g_check.Passed()) || (JitterRefused() && !Calibrating());
}
void NoteFailure(bool mismatch, std::string why) {
	using Failure = Picture::Adapters::LiveCheck::Failure;
	g_check.Failed(mismatch ? Failure::Mismatch : Failure::Refused, std::move(why));
}
// A complete frame: every image its passes bind is the one its description names.
void NoteInvocation(const Snapshot& s) {
	g_check.Frame(s, {.taa = Prof().taa.has_value(), .motion_rebuilt = Prof().RebuildsMotion()});
}

void NoteTitleHdr(bool hdr) {
	g_title_hdr.store(hdr, std::memory_order_relaxed);
}

} // namespace NativeUpscaler
