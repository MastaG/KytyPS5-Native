#include "graphics/picture/run/title.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <utility>

#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/calibration/findings.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/titles/profileReader.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/startPlan.h"

namespace Picture::Run {

namespace {
using Adapters::Composite::LastPass;
namespace Calibration = Adapters::Calibration;
} // namespace

// (Both events of the check come on the frame's thread, and what they start writes files or waits: it gets a thread of its own.)
Title::Title(const Emulator& emulator, std::function<void()> proven)
    : emulator_(emulator), switches_(Control::ReadSwitches()), proven_(std::move(proven)),
      check_({.passed  = [this] { std::thread([this] { KeepCheckResult(), proven_(); }).detach(); },
              .gave_up = [this] { std::thread([this] { KeepCheckResult(); }).detach(); }}) {
	LogSetFile(switches_.log_file.c_str());
	Titles::NumberSizesBetween(switches_.taa.any_size);
}

const Facts::TitleProfile& Title::ReadProfile() const {
	return profile_.Get([this] { return Titles::ProfileOf(switches_.title.profile, switches_.title.profile_folder, emulator_.title_id()); });
}
const Titles::StartPlan& Title::Plan() const {
	return plan_.Get([this] { return Titles::ReadStartPlan(switches_.title.start_plan, Profile().start_sizes, switches_.title.start_plan_scaled); });
}
// KYTY_UPSCALER_PROCMEM (any value; a diagnostic, slow on the translator), on titles whose final composite reads a table.
bool Title::SlowReads() const {
	return switches_.title.slow_reads && Profile().LastPassHasTable();
}

namespace {
void LogSizes(const Emulator::ModeSizes& sizes) {
	const auto& written = sizes.levels;
	LogJson("{\"event\":\"rr_composite\",\"level\":%d,\"render\":[%d,%d],\"cinematic_level\":%d,\"cinematic\":[%d,%d],\"why\":\"%s\"}", written.first, sizes.width,
	        sizes.height, written.second, sizes.cinematic_width, sizes.cinematic_height, written.why);
}
} // namespace

Titles::WrittenSize& Title::Written() const {
	if (const auto there = written_.There()) return *there;
	if (!switches_.title.written_size) return written_.Get([] { return Titles::WrittenSize({}); });
	const auto& p     = Profile();
	const auto  sizes = emulator_.mode_sizes(p.taa && p.last_pass, Plan().applied);
	if (!sizes) return no_size_yet_;
	return written_.Get([&] {
		LogSizes(*sizes);
		writes_in_play_ = sizes->live;
		return Titles::WrittenSize(sizes->levels);
	});
}
bool Title::ReadWritten() {
	const auto there = written_.There();
	if (!there || !switches_.title.written_size) return false; // (not read yet: the first look finds the new ones)
	const auto& p     = Profile();
	const auto  sizes = emulator_.mode_sizes(p.taa && p.last_pass, Plan().applied);
	if (!sizes) return false;
	LogSizes(*sizes);
	there->Rewrite(sizes->levels);
	return true;
}
Titles::Sizing Title::Sizing() const {
	return {.table = Profile().render_sizes.has_value(), .at_start = SizedAtStart(), .plan_lines = Plan().lines};
}
Titles::Sizing Title::SizingNow() const {
	auto sizing     = Sizing();
	sizing.at_start = sizing.at_start || SizedLive();
	return sizing;
}
Size Title::LiveSize() const {
	if (!Switches().taa.follow_size || Plan().applied || !Profile().last_pass) return {};
	return SizeAsked();
}

// On the base console the loader decides, by the executable; Pro mode (--trinity) is never turned on from here.
bool Title::PssrSession() const {
	return PssrMode() == Adapters::Pssr::Mode::HlxHdr && (emulator_.pssr_open() || (emulator_.pro_mode() && Profile().pssr.pro_packets));
}

bool Title::DrewLastPass(LastPass pass) {
	return last_pass_.exchange(pass) != pass;
}
bool Title::LastPassIsHdr() const {
	if (!Profile().LastPassHasHdr()) return false;
	const auto seen = last_pass_.load(std::memory_order_relaxed);
	return seen != LastPass::None ? seen == LastPass::Hdr : WasToldHdr();
}
Facts::LastPassShader Title::LastPassScene() const {
	const auto& pass = Profile().last_pass;
	return !pass ? Facts::LastPassShader {} : LastPassIsHdr() ? *pass->hdr : pass->sdr;
}

const Facts::ExactInputs* Title::ExactInputs() const {
	const auto& taa = Profile().taa;
	return switches_.taa.exact_inputs && taa && taa->exact && !PssrSession() ? &*taa->exact : nullptr;
}

std::string Title::CalibrationFile() const { // beside the profile, unless KYTY_UPSCALER_CALIBRATION names it
	if (const auto& file = switches_.title.calibration) return *file;
	std::string out = Profile().path;
	if (out.empty()) return {};
	if (out.ends_with(".json")) out.resize(out.size() - 5);
	return out + ".calibration.json";
}
Calibration::Calibrator& Title::Calibration() const {
	return calibration_.Get([this] {
		const auto&                      p = Profile();
		Calibration::Calibrator::Options o;
		if (p.calibration) {
			o.wanted = true;
			for (const auto& path: p.calibration->buffers) o.rules.blocks.push_back({true, path});
			for (const auto& path: p.calibration->tables) o.rules.blocks.push_back({false, path});
			o.rules.jitter_from_image = p.calibration->jitter_from_image;
			o.buffer_bytes            = p.calibration->buffer_bytes;
			o.file                    = {CalibrationFile(), p.sha256, p.taa->shader};
		}
		o.own_thread = p.LastPassHasTable();
		return Calibration::Calibrator(std::move(o));
	});
}
void Title::ReadCalibration() const {
	if (Profile().calibration) Calibration().ReadFile();
}
bool Title::AppliesExposure() const {
	const auto* found = Calibration().Found();
	return found != nullptr && found->exposure.has_value();
}
bool Title::MeasuredFlags(uint32_t* creation_flags) const {
	const auto* found = Calibration().Found();
	if (found != nullptr) *creation_flags = Calibration::CreationFlags(*found, Profile().ViewDepth());
	return found != nullptr;
}

void Title::KeepCheckResult() const {
	const auto& p = Profile();
	Adapters::WriteCheckResult(switches_.title.runtime_results.value_or(Adapters::CheckResultPath(p.path)), {.sha256 = p.sha256, .title = p.title}, check_.Result());
}
void Title::Complete(const Adapters::CapturedFrame& frame) {
	check_.Frame(frame, {.taa = Profile().taa.has_value(), .motion_rebuilt = Profile().RebuildsMotion()});
}
void Title::Refused(std::string why) {
	check_.Failed(Adapters::LiveCheck::Failure::Refused, std::move(why));
}
void Title::Mismatched(std::string why) {
	check_.Failed(Adapters::LiveCheck::Failure::Mismatch, std::move(why));
}

} // namespace Picture::Run
