#include "graphics/picture/control/switches.h"
#include "picture/check.h"

#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <string_view>

using namespace Picture;
using namespace Picture::Control;
using PssrMode = Picture::Adapters::Pssr::Mode;

namespace {
std::map<std::string, std::string> g_environment;

const char* Get(const char* name) {
	const auto it = g_environment.find(name);
	return it == g_environment.end() ? nullptr : it->second.c_str();
}
Switches Read(const std::map<std::string, std::string>& environment) {
	g_environment = environment;
	return ReadSwitches(Get);
}
// `name` turns `value` over with `with`, and with nothing else that is near.
struct Switch {
	const char*                          name;
	const char*                          with;
	const char*                          without; // a value that leaves it as it is
	std::function<bool(const Switches&)> value;
	bool                                 unset;
};
const Switch kSwitches[] = {
    {"KYTY_UPSCALER_RR_COMPOSITE", "1", "yes", [](const Switches& s) { return s.title.written_size; }, false},
    {"KYTY_RENDER_PRESET_SCALED", "1", "0", [](const Switches& s) { return s.title.start_plan_scaled; }, false},
    {"KYTY_RENDER_PRESET_PLAYER", "1", "0", [](const Switches& s) { return s.title.player_preset; }, false},
    {"KYTY_HLX_PRERECORD", "1", "0", [](const Switches& s) { return s.helper.prerecord; }, false},
    {"KYTY_HLX_EARLY_START", "1", "0", [](const Switches& s) { return s.helper.early_start; }, false},
    {"KYTY_HLX_EARLY_RELEASE", "1", "0", [](const Switches& s) { return s.helper.early_release; }, false},
    {"KYTY_HLX_DEFER_FREE", "0", "1", [](const Switches& s) { return s.helper.defer_free; }, true},
    {"KYTY_HLX_RT", "1", "0", [](const Switches& s) { return s.helper.realtime; }, false},
    {"KYTY_HLX_BACKEND", "vulkan", "d3d12", [](const Switches& s) { return s.helper.vulkan; }, false},
    {"KYTY_UPSCALER_FIT", "0", "1", [](const Switches& s) { return s.helper.fit_images; }, true},
    {"KYTY_HLX_PATIENCE", "0", "1", [](const Switches& s) { return s.helper.patient; }, true},
    {"KYTY_HLX_MEMORY_GUARD", "0", "1", [](const Switches& s) { return s.helper.room_guard; }, true},
    {"KYTY_NATIVE_UPSCALER_RECLAIM", "0", "1", [](const Switches& s) { return s.game_fsr3.lend_memory; }, true},
    {"KYTY_NATIVE_UPSCALER_SKIP_FSR3", "0", "1", [](const Switches& s) { return s.game_fsr3.skip; }, true},
    {"KYTY_HLX_EARLY_GUIDES", "0", "1", [](const Switches& s) { return s.taa.early_guides; }, true},
    {"KYTY_UPSCALER_COMPOSITE_KEEP_TAA", "1", "0", [](const Switches& s) { return s.taa.keep_always; }, false},
    {"KYTY_UPSCALER_KEEP_TAA_HASHES", "1", "0", [](const Switches& s) { return s.taa.keep_by_pass; }, false},
    {"KYTY_UPSCALER_LIVE_FOLLOW", "0", "1", [](const Switches& s) { return s.taa.follow_size; }, true},
    {"KYTY_UPSCALER_EFFECTS_FROM_TAA", "0", "1", [](const Switches& s) { return s.taa.steady_effects; }, true},
    {"KYTY_TAA_JITTER_ORDER", "0", "1", [](const Switches& s) { return s.taa.jitter_order; }, true},
    {"KYTY_NOISE_ORDER", "0", "1", [](const Switches& s) { return s.taa.noise_order; }, true},
    {"KYTY_TONE_CURVE", "vanilla_plus", "game", [](const Switches& s) { return s.tone_curve == ToneCurve::VanillaPlus; }, false},
    {"KYTY_FADE_PATTERN_ORDER", "0", "1", [](const Switches& s) { return s.taa.fade_pattern; }, true},
    {"KYTY_UPSCALER_EXACT_INPUTS", "0", "1", [](const Switches& s) { return s.taa.exact_inputs; }, true},
    {"KYTY_PSSR_CB_SIL", "1", "0", [](const Switches& s) { return s.pssr.repair_shadows; }, false},
    {"KYTY_PSSR_TONEMAP_BRIDGE", "1", "0", [](const Switches& s) { return s.pssr.tonemap; }, false},
    {"KYTY_PSSR_FG_LIVE_FOV", "0", "1", [](const Switches& s) { return s.pssr.live_fov; }, true},
    {"KYTY_FRAMEGEN_HUDLESS", "0", "1", [](const Switches& s) { return s.framegen.hudless_display; }, true},
    {"KYTY_FRAMEGEN_MEMORY_GUARD", "0", "1", [](const Switches& s) { return s.framegen.memory_guard; }, true},
    {"KYTY_FRAMEGEN_TRIM_CAL_PLANES", "1", "0", [](const Switches& s) { return s.framegen.trim_planes; }, false},
    {"KYTY_NATIVE_UPSCALER_STALL", "1", "0", [](const Switches& s) { return s.diagnostics.stall; }, false},
    {"KYTY_UPSCALER_KEEP_TAA_LOG", "1", "0", [](const Switches& s) { return s.diagnostics.log_keep_taa; }, false},
    {"KYTY_QSSR", Catalog::kQssrOn ? "0" : "1", Catalog::kQssrOn ? "1" : "0", [](const Switches& s) { return s.qssr.on; }, Catalog::kQssrOn},
    {"KYTY_QSSR_STORE", "0", "1", [](const Switches& s) { return s.qssr.store; }, true},
    {"KYTY_QSSR_UNTESTED", "0", "1", [](const Switches& s) { return s.qssr.untested; }, true},
    {"KYTY_QSSR_PSSR", "0", "1", [](const Switches& s) { return s.qssr.pssr; }, true},
    {"KYTY_QSSR_PICK", "0", "1", [](const Switches& s) { return s.qssr.pick; }, true},
    {"KYTY_QSSR_TAA", "0", "1", [](const Switches& s) { return s.qssr.taa; }, true},
    {"KYTY_QSSR_AUTO_EXPOSURE", "1", "0", [](const Switches& s) { return s.qssr.meters; }, false},
    // Any value is on.
    {"KYTY_UPSCALER_PROCMEM", "0", nullptr, [](const Switches& s) { return s.title.slow_reads; }, false},
    {"KYTY_NATIVE_UPSCALER_STAGING_FILL", "0", nullptr, [](const Switches& s) { return s.diagnostics.fill_staging; }, false},
    {"KYTY_NATIVE_UPSCALER_FSR3_RESOURCES", "0", nullptr, [](const Switches& s) { return s.diagnostics.fsr3_resources; }, false},
    {"KYTY_NATIVE_UPSCALER_LOG_SHADERS", "0", nullptr, [](const Switches& s) { return s.diagnostics.log_shaders; }, false},
    {"KYTY_NATIVE_UPSCALER_LOG_RENDER", "0", nullptr, [](const Switches& s) { return s.diagnostics.log_render; }, false},
    {"KYTY_NATIVE_UPSCALER_FIND_SIZE", "0", nullptr, [](const Switches& s) { return s.diagnostics.find_size; }, false},
};
} // namespace

PICTURE_TEST(SwitchesOnAndOff) {
	const Switches none = Read({});
	for (const auto& s: kSwitches) {
		CHECK(s.value(none) == s.unset);
		const Switches with = Read({{s.name, s.with}});
		for (const auto& other: kSwitches) {
			const bool lent = std::string_view(s.name) == "KYTY_NATIVE_UPSCALER_SKIP_FSR3" && std::string_view(other.name) == "KYTY_NATIVE_UPSCALER_RECLAIM";
			CHECK(other.value(with) == (&other == &s || lent ? !other.unset : other.unset)); // (an FSR 3 that runs keeps its memory)
		}
		if (s.without != nullptr) CHECK(s.value(Read({{s.name, s.without}})) == s.unset);
	}
}

PICTURE_TEST(SwitchesUnset) {
	const auto s = Read({});
	CHECK(s.log_file.empty() && s.mode == Mode::Off && !s.unknown_mode && !s.despeckle);
	const auto& c = s.start;
	CHECK(!c.upscaler && !c.automatic && c.automatic_upscaler == UpscalerKind::Hlx && !c.output_h && !c.preset && !c.row && !c.framegen);
	CHECK(!c.framegen_when_slow && !c.level && !c.hlx_by_mode);
	CHECK(s.title.profile.empty() && s.title.profile_folder == "/tmp/.config/KytyPS5-Native/upscaler-profiles");
	CHECK(!s.title.calibration && !s.title.runtime_results && !s.helper.flags);
	CHECK(!s.helper.paths.home && !s.helper.paths.proton && !s.helper.paths.runtime_dir && !s.helper.paths.external_socket);
	CHECK((s.taa.glint_rank == 0) && (s.taa.jitter_measured_at == Size {1920, 1080}) && s.pssr.mode == PssrMode::Off && s.framegen.mako_lines == 0);
	CHECK(!s.drs.watch && s.drs.dump == 0 && !s.drs.scale && !s.drs.render);
	const auto& d = s.diagnostics;
	CHECK(d.ab_seconds == 0 && d.dump_folder.empty() && d.dump_count == 0 && d.dump_every == 60 && d.find_image == 0 && d.table_of == 0);
	CHECK(!d.find_size_in && !d.floats_at);
}

PICTURE_TEST(SwitchesMode) {
	CHECK(Read({{"KYTY_NATIVE_UPSCALER", "probe"}}).mode == Mode::Probe && Read({{"KYTY_NATIVE_UPSCALER", "passthrough"}}).mode == Mode::Passthrough);
	CHECK(Read({{"KYTY_NATIVE_UPSCALER", "roundtrip"}}).mode == Mode::Roundtrip);
	const auto hlx = Read({{"KYTY_NATIVE_UPSCALER", "hlx"}, {"KYTY_UPSCALER", "fsr3"}});
	CHECK(hlx.mode == Mode::Hlx && hlx.start.hlx_by_mode && hlx.start.upscaler == UpscalerKind::Fsr3);
	const auto unknown = Read({{"KYTY_NATIVE_UPSCALER", "fast"}});
	CHECK(unknown.mode == Mode::Off && unknown.unknown_mode == "fast");
	CHECK(Read({{"KYTY_NATIVE_UPSCALER", ""}}).unknown_mode == "" && !hlx.unknown_mode);
	const auto off = Read({{"KYTY_NATIVE_UPSCALER", "off"}});
	CHECK(off.mode == Mode::Off && !off.unknown_mode);
}

PICTURE_TEST(SwitchesStart) {
	auto c = Read({{"KYTY_UPSCALER", "auto"}, {"KYTY_FRAMEGEN", "auto"}, {"KYTY_UPSCALER_AUTO", "hlx_dlss_e"}}).start;
	CHECK(c.automatic && c.upscaler == UpscalerKind::Game && c.automatic_upscaler == UpscalerKind::HlxDlss);
	CHECK(c.framegen_when_slow && c.framegen == FrameGenMode::Fsr3);
	CHECK(Read({{"KYTY_UPSCALER", "auto"}, {"KYTY_UPSCALER_AUTO", "game"}}).start.automatic_upscaler == UpscalerKind::Hlx);
	CHECK(Read({{"KYTY_UPSCALER_AUTO", "fsr3"}}).start.automatic_upscaler == UpscalerKind::Hlx); // alone it says nothing
	c = Read({{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_UPSCALER_AUTO", "hlx_fsr4_full"}}).start; // nor beside a choice
	CHECK(!c.automatic && c.upscaler == UpscalerKind::Hlx && c.automatic_upscaler == UpscalerKind::Hlx);
	c = Read({{"KYTY_UPSCALE_OUTPUT", "1440"}, {"KYTY_UPSCALE_PRESET", "balanced"}, {"KYTY_RENDER_RESOLUTION", "scale:75"}, {"KYTY_FRAMEGEN", "mako"}}).start;
	CHECK(c.output_h == 1440 && c.preset == Preset::Balanced && c.row == "scale:75" && c.framegen == FrameGenMode::Mako && !c.framegen_when_slow);
	CHECK(Read({{"KYTY_UPSCALE_OUTPUT", "native"}}).start.output_h == 0 && Read({{"KYTY_UPSCALE_OUTPUT", "1080"}}).start.output_h == 1080 &&
	      Read({{"KYTY_UPSCALE_OUTPUT", "900"}}).start.output_h == 0);
	CHECK(!Read({{"KYTY_UPSCALE_PRESET", "best"}}).start.preset && Read({{"KYTY_FRAMEGEN", "no"}}).start.framegen == FrameGenMode::Off);
	CHECK(Read({{"KYTY_NATIVE_UPSCALER_DRS_INDEX", "24"}}).start.level == 24 && Read({{"KYTY_NATIVE_UPSCALER_DRS_INDEX", "0"}}).start.level == 0);
	CHECK(!Read({{"KYTY_NATIVE_UPSCALER_DRS_INDEX", "25"}}).start.level && !Read({{"KYTY_NATIVE_UPSCALER_DRS_INDEX", "-1"}}).start.level);
	for (const auto& [text, despeckle]: {std::pair {"0", 0}, {"1", 1}, {"2", 2}, {"on", 1}}) CHECK(Read({{"KYTY_HLX_DESPECKLE", text}}).despeckle == despeckle);
}

PICTURE_TEST(SwitchesOfTheTitleAndHelper) {
	const auto t = Read({{"HOME", "/h"}, {"KYTY_UPSCALER_PROFILE", "/p.json"}, {"KYTY_UPSCALER_CALIBRATION", ""}, {"KYTY_UPSCALER_RUNTIME_RESULTS", "/r"}}).title;
	CHECK(t.start_plan.empty() && Read({{"KYTY_RENDER_PRESET_PATCH", "/q.json"}}).title.start_plan == "/q.json");
	CHECK(t.profile == "/p.json" && t.profile_folder == "/h/.config/KytyPS5-Native/upscaler-profiles");
	CHECK(t.calibration == "" && t.runtime_results == "/r"); // an empty name is one: no file
	CHECK(Read({{"KYTY_UPSCALER_PROFILE_DIR", ""}, {"KYTYPS5_UPSCALER_PROFILE_DIR", "/b"}}).title.profile_folder == "/b");
	CHECK(Read({{"KYTY_UPSCALER_PROFILE_DIR", "/a"}, {"KYTYPS5_UPSCALER_PROFILE_DIR", "/b"}}).title.profile_folder == "/a");
	const auto h = Read({{"KYTY_HLX_HOME", "/hlx"}, {"KYTY_HLX_PROTON", ""}, {"XDG_RUNTIME_DIR", "/run"}, {"KYTY_HLX_SOCKET", "/s"},
	                     {"KYTY_NATIVE_UPSCALER_HLX_FLAGS", "0x58"}}).helper;
	CHECK(h.paths.home == "/hlx" && h.paths.proton == "" && h.paths.runtime_dir == "/run" && h.paths.external_socket == "/s" && h.flags == 0x58u);
	CHECK(Read({{"KYTYPS5_HLX_BACKEND", "d3d12"}, {"KYTY_HLX_BACKEND", "vulkan"}}).helper.vulkan == false);
	::setenv("KYTY_HLX_BACKEND", "vulkan", 1);
	const bool asked = HlxVulkanAsked();
	::unsetenv("KYTY_HLX_BACKEND");
	CHECK(asked && !HlxVulkanAsked());
}

// What the loader asks before the game's code runs.
PICTURE_TEST(SwitchesOfThisProcess) {
	const auto with = [](const char* name, const char* value, const auto& ask) {
		::setenv(name, value, 1);
		const auto answer = ask();
		::unsetenv(name);
		return answer;
	};
	for (const char* name: {"KYTY_TAA_JITTER_ORDER", "KYTY_UPSCALER_PROFILE", "KYTY_UPSCALER"}) ::unsetenv(name);
	const auto order = [] { return TaaOfThisProcess().jitter_order; };
	CHECK(order() && !with("KYTY_TAA_JITTER_ORDER", "0", order) && with("KYTY_TAA_JITTER_ORDER", "1", order) && with("KYTY_TAA_JITTER_ORDER", "", order));
	CHECK(ProfileOfThisProcess().empty() && with("KYTY_UPSCALER_PROFILE", "/p.json", ProfileOfThisProcess) == "/p.json");
	CHECK(StartUpscalerOfThisProcess() == UpscalerKind::Game && with("KYTY_UPSCALER", "hlx_fsr4", StartUpscalerOfThisProcess) == UpscalerKind::Hlx);
	CHECK(with("KYTY_UPSCALER", "auto", StartUpscalerOfThisProcess) == UpscalerKind::Game && with("KYTY_UPSCALER", "game", StartUpscalerOfThisProcess) == UpscalerKind::Game);
}

PICTURE_TEST(SwitchOfTheJitterRound) {
	const auto round = [](const char* text) { return Read({{"KYTY_TAA_JITTER_ROUND", text}}).taa.jitter_round; };
	CHECK(Read({}).taa.jitter_round == 0 && round("19") == 19 && round("33") == 33 && round("1000") == 72 && round("") == 0 && round("0") == 0 && round("many") == 0);
}

// A former name counts where the present one is not set, whoever starts Kyty: without the run script, or by one from before.
PICTURE_TEST(SwitchesByAFormerName) {
	const auto exact = [](const std::map<std::string, std::string>& environment) { return Read(environment).taa.exact_inputs; };
	CHECK(!exact({{"KYTY_PPSA38500_TEMPORAL", "0"}}) && exact({{"KYTY_PPSA38500_TEMPORAL", "1"}}));
	CHECK(exact({{"KYTY_PPSA38500_TEMPORAL", "0"}, {"KYTY_UPSCALER_EXACT_INPUTS", "1"}}) && !exact({{"KYTY_PPSA38500_TEMPORAL", "1"}, {"KYTY_UPSCALER_EXACT_INPUTS", "0"}}));
	CHECK(!exact({{"KYTY_PPSA38500_TEMPORAL", "0"}, {"KYTY_UPSCALER_EXACT_INPUTS", ""}}));
}

PICTURE_TEST(SwitchesOfQssr) {
	const auto folder = [](const std::map<std::string, std::string>& environment) { return Read(environment).qssr.folder; };
	CHECK(folder({{"XDG_DATA_HOME", "/d"}, {"HOME", "/h"}}) == "/d/KytyPS5-Native/qssr");
	CHECK(folder({{"XDG_DATA_HOME", "d"}, {"HOME", "/h"}}) == "/h/.local/share/KytyPS5-Native/qssr" && folder({{"HOME", "/h"}}) == folder({{"XDG_DATA_HOME", ""}, {"HOME", "/h"}}));
	CHECK(folder({}).empty() && folder({{"HOME", ""}}).empty());
	const auto resize = [](const char* text) { return Read({{"KYTY_QSSR_RESIZE", text}}).qssr.resize; };
	CHECK(Read({}).qssr.resize == QssrResize::Own && resize("kyty") == QssrResize::Kyty);
	for (const char* its_own: {"own", "", "0", "Kyty"}) CHECK(resize(its_own) == QssrResize::Own);
}

PICTURE_TEST(SwitchesWithNumbers) {
	const auto rank = [](const char* text) { return Read({{"KYTY_HLX_GLINT_RANK", text}}).taa.glint_rank; };
	CHECK(rank("2") == 2 && rank("9") == 4 && rank("x") == 0);
	const auto measured = [](const char* text) { return Read({{"KYTY_HLX_JITTER_CAL_SIZE", text}}).taa.jitter_measured_at; };
	CHECK((measured("2560x1440") == Size {2560, 1440}) && (measured("2560") == Size {2560, 1080}) && (measured("0x0") == Size {1920, 1080}));
	const auto lines = [](const char* text) { return Read({{"KYTY_MAKO_FG_GUIDE_LINES", text}}).framegen.mako_lines; };
	CHECK(lines("360") == 360 && lines("2160") == 2160 && lines("359") == 0 && lines("2161") == 0 && lines("-720") == 0);
	const auto pssr = [](const char* mode, const char* base) { return Read({{"KYTY_NATIVE_PSSR", mode}, {"KYTY_PSSR_BASE", base}}).pssr.mode; };
	CHECK(pssr("", "1") == PssrMode::HlxHdr && pssr("", "0") == PssrMode::Off && pssr("linear", "1") == PssrMode::Linear);
	CHECK(pssr("probe", "") == PssrMode::Probe && pssr("hlx-hdr", "") == PssrMode::HlxHdr);
	for (const char* unknown: {"0", "off", "hlx"}) CHECK(pssr(unknown, "") == PssrMode::Off);
	for (const char* no: {"", "0", "10", "on", " 1"}) { // (these two are on with 1 alone)
		const auto s = Read({{"KYTY_PSSR_CB_SIL", no}, {"KYTY_PSSR_TONEMAP_BRIDGE", no}}).pssr;
		CHECK(!s.repair_shadows && !s.tonemap);
	}
	const auto d = Read({{"KYTY_NATIVE_UPSCALER_AB", "2.5"}, {"KYTY_NATIVE_UPSCALER_DUMP_COUNT", "20"}, {"KYTY_NATIVE_UPSCALER_DUMP_EVERY", "0"},
	                     {"KYTY_NATIVE_UPSCALER_DUMP_DIR", "/d"}, {"KYTY_NATIVE_UPSCALER_FIND_IMAGE", "0x10"}, {"KYTY_NATIVE_UPSCALER_LOG_TABLE", "0x20"},
	                     {"KYTY_UPSCALER_RES_SCAN", "10:ff"}, {"KYTY_NATIVE_UPSCALER_EXPOSURE_PROBE", "0x30"}}).diagnostics;
	CHECK(d.ab_seconds == 2.5 && d.dump_count == 8 && d.dump_every == 1 && d.dump_folder == "/d" && d.find_image == 0x10 && d.table_of == 0x20);
	CHECK((d.find_size_in == std::pair<uint64_t, uint64_t> {0x10, 0xff}) && d.floats_at == 0x30);
	CHECK((Read({{"KYTY_UPSCALER_RES_SCAN", "10"}}).diagnostics.find_size_in == std::pair<uint64_t, uint64_t> {0x10, 0}));
}

PICTURE_TEST(SwitchesDrs) {
	const auto s = Read({{"KYTY_NATIVE_UPSCALER_DRS_WATCH", "1"}, {"KYTY_NATIVE_UPSCALER_DRS_DUMP", "3"}, {"KYTY_NATIVE_UPSCALER_DRS", "0.5,0.5"},
	                     {"KYTY_NATIVE_UPSCALER_RENDER", "640x360"}}).drs;
	CHECK(s.watch == 1 && s.dump == 3 && (s.scale == std::pair {0.5f, 0.5f}) && (s.render == Size {640, 360}));
	CHECK((Read({{"KYTY_NATIVE_UPSCALER_DRS", "0.3,1"}}).drs.scale == std::pair {0.3f, 1.0f}));
	CHECK((Read({{"KYTY_NATIVE_UPSCALER_RENDER", "3840x2160"}}).drs.render == Size {3840, 2160}));
	for (const char* scale: {"0.2,0.5", "0.5,1.01", "0.6,0.5", "0.5"}) CHECK(!Read({{"KYTY_NATIVE_UPSCALER_DRS", scale}}).drs.scale);
	for (const char* size: {"639x360", "640x359", "3841x2160", "3840x2161", "1920"}) CHECK(!Read({{"KYTY_NATIVE_UPSCALER_RENDER", size}}).drs.render);
}
