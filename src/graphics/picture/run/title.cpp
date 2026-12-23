#include "graphics/picture/run/title.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/calibration/findings.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/titles/profileReader.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/startPlan.h"
#include "loader/pssrUnlock.h"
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

void ReadTitleFiles() { (void)Plan(); } // (which asks the profile)

void KeepCheckResult() {
	const TitleProfile& P = Prof();
	WriteCheckResult(g_switches.title.runtime_results.value_or(CheckResultPath(P.path)), {.sha256 = P.sha256, .title = P.title}, g_check.Result());
}

void InputNotReadable() {
	std::thread(KeepCheckResult).detach();
}

bool RuntimeVerified() {
	return g_check.Passed();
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

// ---- PSSR packets (picture/adapters/pssr) ----
Pssr::Mode PssrMode() { return g_switches.pssr.mode; }
// Whether the packets are this game's way to the upscaler; then its TAA is not, for the whole run. On the base console the loader decides,
// by the executable; Pro mode (--trinity) is never turned on from here.
bool PssrSession() {
	return PssrMode() == Pssr::Mode::HlxHdr && (Loader::PssrUnlock::Enabled() || (Loader::SystemContentIsTrinityMode() && Prof().pssr.pro_packets));
}
bool PssrRoute() { return Loader::PssrUnlock::Enabled() || PssrSession(); }

// What the title's TAA holds beside the four images (Facts::ExactInputs): the upscaler gets it, and takes only exact frames. Null: nothing is
// known, or the switch is off. From dmorazasanchez's fork (68c0ce0f5, a195117ee, db9e8a254).
const Picture::Facts::ExactInputs* ExactInputsHere() {
	const auto& taa = Prof().taa;
	return g_switches.taa.exact_inputs && taa && taa->exact && !PssrSession() ? &*taa->exact : nullptr;
}

} // namespace NativeUpscaler
