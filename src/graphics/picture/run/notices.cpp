#include "graphics/picture/run/notices.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/report.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/upscalers.h"
#include "graphics/picture/upscale/wire.h"

namespace Picture::Run {

namespace {
using Control::Because;
using Control::FrameGenName;
using Control::UpscalerKind;
using Control::UpscalerName;
} // namespace

Notices::Notices(const Title& title, Choices& choices, Guides& guides, HudPicture& hud, Upscaler& upscaler, Frames& frames, Changes& changes, ToneRoute& tone,
                 const Emulator& emulator)
    : title_(title), choices_(choices), guides_(guides), hud_(hud), upscaler_(upscaler), frames_(frames), changes_(changes), tone_(tone), emulator_(emulator) {}

Control::UpscalerFacts Notices::Facts() {
	const auto             up    = choices_.Now().upscaler;
	const auto             run   = upscaler_.Session().Now();
	const auto&            paths = title_.Switches().helper.paths;
	Control::UpscalerFacts f;
	f.upscaler     = up;
	f.stood_in_for = choices_.StoodInFor();
	f.picks        = choices_.Picks();
	if (f.picks) f.asked = changes_.Told().asked, f.asked_why = changes_.Told().why;
	f.not_built    = Upscale::Of(up).comes == Upscale::Library::BuiltHere && choices_.LibraryMissing(up);
	f.frame_failed = run.failed == Upscale::FailedAt::Frame;
	f.start_failed = run.failed == Upscale::FailedAt::Start;
	f.no_memory    = run.no_room;
	f.waits_for_room = upscaler_.WaitsForRoom(run);
	f.gpu_stuck    = upscaler_.Session().GpuStuckTwice();
	f.files_missing = f.start_failed && Upscale::Of(up).server == Upscale::Server::Helper && !Upscale::HelperSetUp(paths);
	f.runs         = Upscale::IsUp(run);
	f.size_moves   = upscaler_.SizeMoves();
	f.build_seconds = upscaler_.Session().BuildsForSec();
	f.pssr         = title_.PssrRoute();
	if (Upscale::Of(up).server == Upscale::Server::InFrame) {
		f.no_place = choices_.AgainstInFrame();
		if (f.no_place.code == Because::None) f.no_place = choices_.NoPlaceInFrame();
		f.why_not  = upscaler_.Session().RunsOn().why;
	}
	if (f.pssr) {
		const auto now         = frames_.Packets().Now();
		f.packets.upscaled     = title_.PssrSession();
		f.packets.in_headset   = emulator_.pssr_not_in_headset();
		auto refused              = emulator_.pssr_refused();
		f.packets.refused         = std::move(refused.why);
		f.packets.refused_seconds = refused.seconds;
		f.packets.plain_reason = now.plain_reason;
		if (now.plain_since_ms != 0) f.packets.plain_seconds = std::max(0.0, frames_.GameSec() - static_cast<double>(now.plain_since_ms) / 1e3);
		f.packets.unwritten_ms = now.unwritten_ms;
		f.packets.unfit_often  = now.unfit_often;
		f.packets.taken        = frames_.Packets().Upscaled().load();
		f.packets.own_taa_seconds = frames_.OwnTaaSeconds();
		f.packets.idle_seconds    = frames_.Idle().seconds;
		return f;
	}
	f.title_supported  = choices_.Offered();
	f.own_lent         = upscaler_.GameMemory().Away();
	f.own_waits        = upscaler_.GameMemory().Short() && Upscale::GameUpscales(run, choices_.Upscales());
	f.packets_refused  = title_.PssrMode() == Adapters::Pssr::Mode::HlxHdr && !title_.PssrSession() && frames_.Packets().Now().unwritten_ms >= 0;
	f.old_profile      = title_.Profile().outdated;
	f.input_proven     = title_.Verified();
	f.input_unreadable = title_.Check().GaveUp();
	f.hdr_refused      = title_.OnlySdrIsKnown() && title_.WasToldHdr() && choices_.Upscales();
	f.sdr_refused      = choices_.RefusesSdr();
	if (choices_.UpscalesAtLastPass()) f.refused_size = frames_.RefusedSize();
	f.jitter_refused = frames_.JitterRefused();
	f.calibration_waits = guides_.Stage().MeasureWaits();
	f.images_refused = frames_.Misfit();
	const auto idle  = frames_.Idle();
	f.idle_seconds   = idle.seconds;
	f.idle_refused   = idle.Refused();
	f.calibrating    = title_.Calibrating();
	return f;
}

// With the title's own upscaler in place of Kyty's, CAS takes the Sharpening row's step; back on Kyty's, its own sharpening.
void Notices::SharpenWith(bool title_stands_in) {
	if (title_stands_in) emulator_.set_sharpen_step(emulator_.sharpen_step(), false); // (each time: the row may have changed)
	if (title_stands_in == std::exchange(title_sharpens_, title_stands_in)) return;
	if (!title_stands_in) choices_.PassSharpenOn();
	LogJson("{\"event\":\"sharpen\",\"follows\":\"%s\"}", title_stands_in ? "the title's own upscaler (CAS)" : "Kyty's upscaler");
}
// Why Kyty has no way into this title. None: it has one, or the title's own FSR 3 has yet to run and show whether the profile is its.
Because Notices::NoProfile() const {
	if (!title_.Profile().usable) return title_.Profile().path.empty() ? Because::NoProfile : Because::ProfileUnusable;
	return title_.Running() == Title::Code::Other ? Because::ProfileOfOther : Because::None;
}
Control::WayIn Notices::WayInto() {
	const bool deciding = emulator_.pssr_undecided();
	const auto pssr     = title_.PssrRoute() ? Control::PssrWay::Open : deciding ? Control::PssrWay::NotKnownYet : Control::PssrWay::None;
	return Control::WayInto(choices_.Offered(), pssr);
}

std::string Notices::Line() {
	if (const auto way = WayInto(); way != Control::WayIn::There) {
		const Because why = way == Control::WayIn::None ? NoProfile() : Because::None;
		return why != Because::None ? Control::WithoutProfile(title_.Switches().start, choices_.Now().framegen, why).status : "";
	}
	const auto now  = choices_.Now();
	const auto out  = choices_.LastOutput();
	const bool ours = now.upscaler != UpscalerKind::Game, runs = ours && Control::UpscalerState(Facts()).AsAsked();
	return Control::StatusText({.as_asked       = runs,
	                            .upscaler_ms    = static_cast<double>(upscaler_.LastMs()),
	                            .output_unused  = ours && choices_.OutputUnused(),
	                            .sized_in_play  = title_.Profile().render_sizes.has_value(),
	                            .size_no_effect = title_.Profile().render_sizes && now.level >= 0 && out != Size {} && out != Titles::kFullOutput,
	                            .slower_shaders = runs && Upscale::Of(now.upscaler).notes_tier && !upscaler_.TierNote().empty(),
	                            .old_profile    = title_.Profile().outdated});
}

bool Notices::ToldWithoutWay() {
	const auto way = WayInto();
	if (way == Control::WayIn::There) return false;
	const Because why = way == Control::WayIn::None ? NoProfile() : Because::None;
	if (why == Because::None) return true; // (nobody can say yet)
	const auto missing = Control::WithoutProfile(title_.Switches().start, choices_.Now().framegen, why);
	if (missing.upscaler) Report("upscaler", missing.upscaler);
	if (missing.framegen) Report("framegen", missing.framegen);
	return true;
}
// Without a grant the stage says why (Guides). With one: a frame refused for its jitter has no guides either, whichever upscaler runs.
void Notices::TellGuides() {
	const bool        takes = guides_.Stage().Runs() && Guides::ReadsGuides(guides_.Chosen()) && !title_.Calibrating();
	const Because     shown = Control::WhyNoGuides(emulator_.guides_missing(takes)), why = takes && frames_.JitterRefused() ? Because::SceneUnusable : shown;
	const Control::Shortfall row {.asked = FrameGenName(choices_.Now().framegen), .why = {why}, .state = Control::FallbackState::Paused};
	Report("framegen_inputs", why != Because::None ? std::optional(row) : std::nullopt);
	Report("framegen_hud", Control::HudWithTheScene(hud_.Miss()));
}
void Notices::TellBackend() { // (a helper that does not say what it serves on is not reported)
	const bool d3d12 = Upscale::IsUp(upscaler_.Session().Now()) && upscaler_.Session().RunsOn().on == Upscale::Wire::kRunsD3d12;
	const auto row   = Control::BackendRow(choices_.Now().upscaler, title_.Switches().helper.vulkan, d3d12);
	if (row) LogBackend();
	Report("hlx_backend", row);
}
void Notices::LogBackend() {
	std::string why = upscaler_.Session().RunsOn().why;
	if (why.empty()) why = "the helper did not take its Vulkan route";
	if (why == std::exchange(backend_told_, why)) return;
	LogJson("{\"event\":\"hlx_backend\",\"asked\":\"vulkan\",\"runs\":\"d3d12\",\"why\":%s}",
	        nlohmann::json(why).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).c_str());
}

// On the PSSR route, and the game smooths its picture itself: a setting or a scene of its own decides so (the counters of the route: pssr_packet).
void Notices::LogOwnWay(bool own) {
	if (own == std::exchange(own_way_told_, own)) return;
	const auto facts = Facts().packets;
	LogJson("{\"event\":\"pssr_not_used\",\"on\":%d,\"own_taa_seconds\":%.1f,\"idle_seconds\":%.1f}", own ? 1 : 0, facts.own_taa_seconds, facts.idle_seconds);
}

// The upscaler gets no frame: whether the game does not ask, or asks for something it does not get (the adapter's counters: taa_dispatches).
void Notices::LogIdle(bool idle) {
	if (idle == std::exchange(idle_told_, idle)) return;
	const auto now = frames_.Idle();
	LogJson("{\"event\":\"upscaler_idle\",\"on\":%d,\"seconds\":%.1f,\"flips\":%u,\"asked\":%u}", idle ? 1 : 0, now.seconds, now.flips, now.asked);
}

// The round of the jitters goes by who makes the picture, and of what size. What is known of the old round ends before the game gets the new one.
void Notices::FollowJitterRound(bool title_stands_in) {
	const uint32_t own = emulator_.own_jitter_round();
	if (own == 0) return;
	const uint32_t forced = title_.Switches().taa.jitter_round;
	const auto     now    = title_stands_in ? Adapters::Taa::UpscaledSizes {} : frames_.Upscaled();
	const auto     steps  = title_stands_in ? jitter_round_.GamesOwn(own) : jitter_round_.Upscaling(now, own, forced);
	if (!steps) return;
	frames_.JitterRoundBegins(*steps);
	if (title_stands_in) return emulator_.set_jitter_round(*steps, "for the game's own TAA");
	const auto text = [](Size size) { return std::to_string(size.w) + "x" + std::to_string(size.h); };
	emulator_.set_jitter_round(*steps, "for Kyty's upscaler, " + text(now.render) + " to " + text(now.output) +
	                                        (forced != 0 ? " (KYTY_TAA_JITTER_ROUND)" : ""));
}

// What Kyty changes in the title's code for its upscalers follows who makes the picture. Each way out of a tick comes here: else the title's own TAA would go on with steps,
// places and a pattern that are meant for an upscaler.
void Notices::FollowPicture(bool by_title) {
	FollowJitterRound(by_title);
	emulator_.picture_by_kyty(!by_title);
}

void Notices::Tick() {
	const std::unique_lock lock(ticks_, std::try_to_lock);
	if (!lock) return;
	const double time = MonoSec();
	if (last_ >= 0 && time - last_ < 0.5) return;
	last_ = time;
	Report("tone_curve", tone_.NotAsAsked());
	if (ToldWithoutWay()) return FollowPicture(true);
	if (title_.PssrRoute()) choices_.Load(); // (the upscaler the settings choose, before the first packet)
	auto up = choices_.Now().upscaler;
	// The engine's own TAA upsampling follows the upscaler asked for: on with Kyty's, so it writes at the output size.
	if (const auto& taa = title_.Profile().taa; taa && !taa->upscaling_shaders.empty()) emulator_.want_upsampling(up != UpscalerKind::Game);
	TellGuides();
	TellBackend();
	Report("output", Upscale::IsUp(upscaler_.Session().Now()) && choices_.KeepsOutput(choices_.Now()) ? std::optional(Control::KeptOutputRow(choices_.Now().output_h)) : std::nullopt);
	// (a helper that ended is being cleared away, 5 s at most: how it ended, the reason to give, is known after that. One that works in the game's frame has said why before
	// it stops, and that can take for ever: while the GPU owes it a frame. Nothing else can start until then.)
	const auto run   = upscaler_.Session().Now();
	const bool stops = run.failed != Upscale::FailedAt::None && Upscale::StopAhead(run);
	if (run.failed != Upscale::FailedAt::None) {
		// (nor is what runs instead, until the game's own upscaler has its memory back or there was none for it)
		if ((stops && Upscale::Of(run.kind).server != Upscale::Server::InFrame) || (upscaler_.GameMemory().Away() && !upscaler_.GameMemory().Short())) return FollowPicture(true);
	}
	auto facts = Facts();
	if (!stops && changes_.Settle(facts)) facts = Facts();
	else if (facts.picks) facts.asked = changes_.Told().asked, facts.asked_why = changes_.Told().why; // (it may have learned why)
	const auto state = Control::UpscalerState(facts);
	Report("upscaler", Control::UpscalerRow(state, changes_.Refused(), facts));
	LogIdle(!facts.pssr && facts.idle_seconds >= Control::kLastsSeconds);
	LogOwnWay(facts.pssr && Control::GoesItsOwnWay(facts.packets));
	const bool title_stands_in = state.runs.value == Control::UpscalerKey(UpscalerKind::Game) && !state.starting && !state.between;
	SharpenWith(title_stands_in); // (between: the next scene's picture is Kyty's at once)
	up = choices_.Now().upscaler;
	FollowPicture(up == UpscalerKind::Game || title_stands_in);
}

} // namespace Picture::Run
