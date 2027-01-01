#include "graphics/picture/control/switches.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Control {

const char* Name(Mode mode) {
	switch (mode) {
		case Mode::Off: break;
		case Mode::Probe: return "probe";
		case Mode::Roundtrip: return "roundtrip";
		case Mode::Passthrough: return "passthrough";
		case Mode::Hlx: return "hlx";
	}
	return "off";
}

namespace {
namespace Pssr = Adapters::Pssr;

class Variables {
public:
	explicit Variables(GetVariable get): get_(get) {}

	[[nodiscard]] bool        IsSet(const char* name) const { return get_(name) != nullptr; }
	[[nodiscard]] bool        Is(const char* name, const char* value) const { return IsSet(name) && std::strcmp(get_(name), value) == 0; }
	// The two kinds of plain switch. On: off unless the value begins with 1. NotOff: on unless it begins with 0.
	[[nodiscard]] bool On(const char* name) const { return IsSet(name) && get_(name)[0] == '1'; }
	[[nodiscard]] bool NotOff(const char* name) const { return !IsSet(name) || get_(name)[0] != '0'; }

	[[nodiscard]] std::optional<std::string> Text(const char* name) const {
		return IsSet(name) ? std::optional<std::string>(get_(name)) : std::nullopt;
	}
	[[nodiscard]] std::string TextOr(const char* name, const std::string& without) const { return Text(name).value_or(without); }
	[[nodiscard]] std::string FirstOf(const char* name, const char* other) const { // an empty one counts as not set
		const std::string text = TextOr(name, "");
		return text.empty() ? TextOr(other, "") : text;
	}
	// 10, 0x10 or 010 with base 0.
	[[nodiscard]] std::optional<uint64_t> Number(const char* name, int base = 10) const {
		return IsSet(name) ? std::optional<uint64_t>(std::strtoull(get_(name), nullptr, base)) : std::nullopt;
	}

private:
	const GetVariable get_;
};

Mode ReadMode(const Variables& v, std::optional<std::string>* unknown) {
	const auto text = v.Text("KYTY_NATIVE_UPSCALER");
	if (!text) return Mode::Off;
	for (const Mode mode: {Mode::Off, Mode::Probe, Mode::Roundtrip, Mode::Passthrough, Mode::Hlx}) {
		if (*text == Name(mode)) return mode;
	}
	*unknown = *text;
	return Mode::Off;
}

QssrSwitches ReadQssr(const Variables& v) {
	QssrSwitches s;
	s.on    = Catalog::kQssrOn ? v.NotOff("KYTY_QSSR") : v.On("KYTY_QSSR");
	s.store = v.NotOff("KYTY_QSSR_STORE");
	s.untested = v.NotOff("KYTY_QSSR_UNTESTED");
	s.pssr  = v.NotOff("KYTY_QSSR_PSSR");
	s.taa   = v.NotOff("KYTY_QSSR_TAA");
	s.pick  = v.NotOff("KYTY_QSSR_PICK");
	s.meters = v.On("KYTY_QSSR_AUTO_EXPOSURE");
	if (v.TextOr("KYTY_QSSR_RESIZE", "") == "kyty") s.resize = QssrResize::Kyty;
	s.again = v.TextOr("KYTY_QSSR_AGAIN", "");
	if (const auto data = v.TextOr("XDG_DATA_HOME", ""); data.starts_with('/')) { // (one that is not absolute counts as not set: the XDG rule)
		s.folder = data + "/KytyPS5-Native/qssr";
	} else if (const auto home = v.TextOr("HOME", ""); !home.empty()) {
		s.folder = home + "/.local/share/KytyPS5-Native/qssr";
	}
	return s;
}

// Why a switch does not allow this upscaler; None: none is against it.
Cause NotAllowed(const Variables& v, UpscalerKind upscaler) {
	return upscaler == UpscalerKind::Qssr ? QssrNotAllowed(ReadQssr(v)) : Cause {};
}

StartChoices ReadStart(const Variables& v, Mode mode) {
	StartChoices s;
	const auto   allowed = [&](UpscalerKind upscaler) {
        const Cause why     = NotAllowed(v, upscaler);
        const bool  refuses = why.code != Because::None;
        if (refuses) s.refused = upscaler, s.refused_why = why;
        return !refuses;
	};
	if (const auto key = v.Text("KYTY_UPSCALER")) {
		const auto asked = UpscalerOfKey(*key); // (auto: the game's own, at first)
		s.upscaler       = allowed(asked) ? asked : UpscalerKind::Game;
		s.automatic      = *key == "auto";
	}
	if (s.automatic) {
		const auto then = UpscalerOfKey(v.TextOr("KYTY_UPSCALER_AUTO", ""));
		if (then != UpscalerKind::Game && allowed(then)) s.automatic_upscaler = then;
	}
	if (const auto lines = v.Text("KYTY_UPSCALE_OUTPUT")) s.output_h = Titles::ReducedOutput(std::atoi(lines->c_str()));
	if (const auto key = v.Text("KYTY_UPSCALE_PRESET")) s.preset = PresetOfKey(*key);
	s.row = v.Text("KYTY_RENDER_RESOLUTION");
	if (const auto key = v.Text("KYTY_FRAMEGEN")) {
		s.framegen_when_slow = *key == "auto";
		s.framegen           = FrameGenOfKey(*key);
	}
	if (const auto text = v.Text("KYTY_NATIVE_UPSCALER_DRS_INDEX")) {
		const int level = std::atoi(text->c_str());
		if (level >= 0 && level <= Titles::kLevelLowest) s.level = level;
	}
	s.hlx_by_mode = mode == Mode::Hlx;
	return s;
}

TitleSwitches ReadTitle(const Variables& v) {
	TitleSwitches s;
	s.profile        = v.TextOr("KYTY_UPSCALER_PROFILE", "");
	s.profile_folder = v.FirstOf("KYTY_UPSCALER_PROFILE_DIR", "KYTYPS5_UPSCALER_PROFILE_DIR");
	if (s.profile_folder.empty()) s.profile_folder = v.TextOr("HOME", "/tmp") + "/.config/KytyPS5-Native/upscaler-profiles";
	s.calibration       = v.Text("KYTY_UPSCALER_CALIBRATION");
	s.runtime_results   = v.Text("KYTY_UPSCALER_RUNTIME_RESULTS");
	s.start_plan        = v.TextOr("KYTY_RENDER_PRESET_PATCH", "");
	s.start_plan_scaled = v.On("KYTY_RENDER_PRESET_SCALED");
	s.written_size      = v.Is("KYTY_UPSCALER_RR_COMPOSITE", "1");
	s.player_preset     = v.Is("KYTY_RENDER_PRESET_PLAYER", "1");
	s.slow_reads        = v.IsSet("KYTY_UPSCALER_PROCMEM");
	return s;
}

bool OnVulkan(const Variables& v) { // (as the helper reads them: vk/hlx_vulkan.cpp)
	return v.FirstOf("KYTYPS5_HLX_BACKEND", "KYTY_HLX_BACKEND") == "vulkan";
}

HelperSwitches ReadHelper(const Variables& v) {
	HelperSwitches s;
	s.paths = {.home            = v.Text("KYTY_HLX_HOME"),
	           .proton          = v.Text("KYTY_HLX_PROTON"),
	           .runtime_dir     = v.Text("XDG_RUNTIME_DIR"),
	           .external_socket = v.Text("KYTY_HLX_SOCKET")};
	if (const auto flags = v.Number("KYTY_NATIVE_UPSCALER_HLX_FLAGS", 0)) s.flags = static_cast<uint32_t>(*flags);
	s.prerecord     = v.On("KYTY_HLX_PRERECORD");
	s.early_start   = v.On("KYTY_HLX_EARLY_START");
	s.early_release = v.On("KYTY_HLX_EARLY_RELEASE");
	s.defer_free    = v.NotOff("KYTY_HLX_DEFER_FREE");
	s.realtime      = v.On("KYTY_HLX_RT");
	s.vulkan        = OnVulkan(v);
	s.fit_images    = v.NotOff("KYTY_UPSCALER_FIT");
	s.patient       = v.NotOff("KYTY_HLX_PATIENCE");
	s.room_guard    = v.NotOff("KYTY_HLX_MEMORY_GUARD");
	return s;
}

TaaSwitches ReadTaa(const Variables& v) {
	TaaSwitches s;
	s.early_guides = v.NotOff("KYTY_HLX_EARLY_GUIDES");
	s.keep_always  = v.On("KYTY_UPSCALER_COMPOSITE_KEEP_TAA");
	s.keep_by_pass = v.On("KYTY_UPSCALER_KEEP_TAA_HASHES");
	s.follow_size  = !v.Is("KYTY_UPSCALER_LIVE_FOLLOW", "0");
	s.any_size     = v.NotOff("KYTY_UPSCALER_ANY_SIZE");
	s.exact_inputs = v.FirstOf("KYTY_UPSCALER_EXACT_INPUTS", "KYTY_PPSA38500_TEMPORAL") != "0";
	s.steady_effects = v.NotOff("KYTY_UPSCALER_EFFECTS_FROM_TAA");
	s.jitter_order = v.NotOff("KYTY_TAA_JITTER_ORDER");
	s.jitter_round = static_cast<uint32_t>(std::min<uint64_t>(Facts::JitterOrder::kLongest, v.Number("KYTY_TAA_JITTER_ROUND").value_or(0)));
	s.fade_pattern = v.NotOff("KYTY_FADE_PATTERN_ORDER");
	s.noise_order  = v.NotOff("KYTY_NOISE_ORDER");
	s.glint_rank   = static_cast<uint32_t>(std::min<uint64_t>(4, v.Number("KYTY_HLX_GLINT_RANK").value_or(0)));
	if (const auto text = v.Text("KYTY_HLX_JITTER_CAL_SIZE")) {
		Size size;
		std::sscanf(text->c_str(), "%ux%u", &size.w, &size.h);
		if (size.w != 0) s.jitter_measured_at.w = size.w;
		if (size.h != 0) s.jitter_measured_at.h = size.h;
	}
	return s;
}

Pssr::Mode PssrModeOf(const std::string& text) { // anything unknown: Off
	for (const auto mode: {Pssr::Mode::Probe, Pssr::Mode::Linear, Pssr::Mode::HlxHdr}) {
		if (text == Pssr::ModeName(mode)) return mode;
	}
	return Pssr::Mode::Off;
}

PssrSwitches ReadPssr(const Variables& v) {
	PssrSwitches      s;
	const std::string mode = v.TextOr("KYTY_NATIVE_PSSR", "");
	s.mode           = mode.empty() && v.Is("KYTY_PSSR_BASE", "1") ? Pssr::Mode::HlxHdr : PssrModeOf(mode);
	s.repair_shadows = v.Is("KYTY_PSSR_CB_SIL", "1");
	s.tonemap        = v.Is("KYTY_PSSR_TONEMAP_BRIDGE", "1");
	s.live_fov       = v.TextOr("KYTY_PSSR_FG_LIVE_FOV", "").empty() || v.Is("KYTY_PSSR_FG_LIVE_FOV", "1");
	return s;
}

FrameGenSwitches ReadFrameGen(const Variables& v) {
	FrameGenSwitches s;
	s.hudless_display = v.NotOff("KYTY_FRAMEGEN_HUDLESS");
	s.memory_guard    = v.NotOff("KYTY_FRAMEGEN_MEMORY_GUARD");
	s.trim_planes     = v.On("KYTY_FRAMEGEN_TRIM_CAL_PLANES");
	const auto lines  = v.Number("KYTY_MAKO_FG_GUIDE_LINES").value_or(0);
	if (lines >= 360 && lines <= 2160) s.mako_lines = static_cast<uint32_t>(lines);
	return s;
}

Titles::DrsSwitches ReadDrs(const Variables& v) {
	Titles::DrsSwitches s;
	s.watch = v.Number("KYTY_NATIVE_UPSCALER_DRS_WATCH", 0);
	s.dump  = static_cast<unsigned>(v.Number("KYTY_NATIVE_UPSCALER_DRS_DUMP").value_or(0));
	float least = 0, most = 0;
	if (std::sscanf(v.TextOr("KYTY_NATIVE_UPSCALER_DRS", "").c_str(), "%f,%f", &least, &most) == 2 && least > 0.2f && most <= 1.0f && least <= most) {
		s.scale = {least, most};
	}
	Size size;
	if (std::sscanf(v.TextOr("KYTY_NATIVE_UPSCALER_RENDER", "").c_str(), "%ux%u", &size.w, &size.h) == 2 && size.w >= 640 && size.h >= 360 &&
	    size.w <= 3840 && size.h <= 2160) {
		s.render = size;
	}
	return s;
}

Diagnostics ReadDiagnostics(const Variables& v) {
	Diagnostics s;
	s.ab_seconds     = std::strtod(v.TextOr("KYTY_NATIVE_UPSCALER_AB", "").c_str(), nullptr);
	s.stall          = v.On("KYTY_NATIVE_UPSCALER_STALL");
	s.dump_folder    = v.TextOr("KYTY_NATIVE_UPSCALER_DUMP_DIR", "");
	s.dump_when      = v.TextOr("KYTY_NATIVE_UPSCALER_DUMP_WHEN", "");
	s.dump_count     = std::min(8u, static_cast<unsigned>(v.Number("KYTY_NATIVE_UPSCALER_DUMP_COUNT").value_or(0)));
	s.dump_every     = std::max(1u, static_cast<unsigned>(v.Number("KYTY_NATIVE_UPSCALER_DUMP_EVERY").value_or(s.dump_every)));
	s.fill_staging   = v.IsSet("KYTY_NATIVE_UPSCALER_STAGING_FILL");
	s.fsr3_resources = v.IsSet("KYTY_NATIVE_UPSCALER_FSR3_RESOURCES");
	s.log_shaders    = v.IsSet("KYTY_NATIVE_UPSCALER_LOG_SHADERS");
	s.log_render     = v.IsSet("KYTY_NATIVE_UPSCALER_LOG_RENDER");
	s.log_keep_taa   = v.On("KYTY_UPSCALER_KEEP_TAA_LOG");
	s.find_size      = v.IsSet("KYTY_NATIVE_UPSCALER_FIND_SIZE");
	s.find_image     = v.Number("KYTY_NATIVE_UPSCALER_FIND_IMAGE", 0).value_or(0);
	s.table_of       = v.Number("KYTY_NATIVE_UPSCALER_LOG_TABLE", 0).value_or(0);
	s.floats_at      = v.Number("KYTY_NATIVE_UPSCALER_EXPOSURE_PROBE", 0);
	if (const auto range = v.Text("KYTY_UPSCALER_RES_SCAN")) {
		const size_t to = range->find(':');
		s.find_size_in  = {std::strtoull(range->c_str(), nullptr, 16), to == std::string::npos ? 0 : std::strtoull(range->c_str() + to + 1, nullptr, 16)};
	}
	return s;
}
} // namespace

Cause QssrNotAllowed(const QssrSwitches& qssr) {
	if (!qssr.on) return Catalog::kQssrOn ? Cause {Because::OffBy, "KYTY_QSSR=0"} : Cause {Because::StillATest, "KYTY_QSSR=1"};
	if (!qssr.store) return {Because::OffBy, "KYTY_QSSR_STORE=0"}; // (nobody looks at the copy then)
	if (!qssr.pssr && !qssr.taa) return {Because::OffBy, "KYTY_QSSR_PSSR=0"}; // (which of the two a game has shows later: Choices::NoPlaceInFrame)
	return {};
}

Switches ReadSwitches(GetVariable get) {
	const Variables v(get);
	Switches        s;
	s.log_file = v.TextOr("KYTY_NATIVE_UPSCALER_LOG", "");
	s.mode     = ReadMode(v, &s.unknown_mode);
	s.start    = ReadStart(v, s.mode);
	if (const auto text = v.Text("KYTY_HLX_DESPECKLE")) s.despeckle = text->starts_with('0') ? 0 : text->starts_with('2') ? 2 : 1;
	s.title                 = ReadTitle(v);
	s.helper                = ReadHelper(v);
	s.game_fsr3.skip        = v.NotOff("KYTY_NATIVE_UPSCALER_SKIP_FSR3");
	s.game_fsr3.lend_memory = v.NotOff("KYTY_NATIVE_UPSCALER_RECLAIM") && s.game_fsr3.skip; // (it cannot run without)
	s.taa                   = ReadTaa(v);
	s.pssr                  = ReadPssr(v);
	s.framegen              = ReadFrameGen(v);
	s.qssr                  = ReadQssr(v);
	s.drs                   = ReadDrs(v);
	s.tone_curve            = v.Is("KYTY_TONE_CURVE", "vanilla_plus") ? ToneCurve::VanillaPlus : ToneCurve::Game;
	s.diagnostics           = ReadDiagnostics(v);
	return s;
}
namespace {
const char* OfThisProcess(const char* name) { return std::getenv(name); }
} // namespace

bool HlxVulkanAsked() { return OnVulkan(Variables(OfThisProcess)); }
QssrSwitches QssrOfThisProcess() { return ReadQssr(Variables(OfThisProcess)); }
TaaSwitches TaaOfThisProcess() { return ReadTaa(Variables(OfThisProcess)); }
std::string ProfileOfThisProcess() { return ReadTitle(Variables(OfThisProcess)).profile; }
UpscalerKind StartUpscalerOfThisProcess() { return ReadStart(Variables(OfThisProcess), Mode::Off).upscaler.value_or(UpscalerKind::Game); }
bool MayPickUpscaler() {
	const auto qssr = QssrOfThisProcess();
	return qssr.on && qssr.pick;
}
bool PicksUpscalerOfThisProcess() {
	const auto asked = Variables(OfThisProcess).TextOr("KYTY_UPSCALER", "");
	return MayPickUpscaler() && (asked.empty() || UpscalerOfKey(asked) != UpscalerKind::Game);
}

Switches ReadSwitches() {
	Switches s = ReadSwitches(OfThisProcess);
	if (s.unknown_mode) std::fprintf(stderr, "[native upscaler] unknown KYTY_NATIVE_UPSCALER=%s: off\n", s.unknown_mode->c_str());
	if (s.start.refused_why.code != Because::None) std::fprintf(stderr, "[native upscaler] %s is not used: %s\n", UpscalerName(s.start.refused), WhyText(s.start.refused_why).c_str());
	return s;
}

} // namespace Picture::Control
