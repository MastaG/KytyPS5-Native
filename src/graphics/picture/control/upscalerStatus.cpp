#include "graphics/picture/control/upscalerStatus.h"

#include <cstdio>
#include <cstring>
#include <utility>

namespace Picture::Control {

namespace {
enum class Lasts { Until, Waits, Starts, Between }; // until another choice; it ends by itself; the same, and it is the first start; the same, with the next scene
// Fills the answer that was asked of it.
class Answer {
public:
	explicit Answer(const UpscalerFacts& f): f_(f), instead_(f.pssr || f.own_lent ? Runs {kPlain, kPlainScaling} : RunsAs(UpscalerKind::Game)) {
		a_.asked = UpscalerName(StandIn() ? f.stood_in_for : f.upscaler);
	}
	UpscalerAnswer AsAsked() const { return a_; }
	UpscalerAnswer Instead(Cause why, Lasts lasts = Lasts::Until) const { return With(instead_, std::move(why), lasts); }
	UpscalerAnswer Instead(Because why, Lasts lasts = Lasts::Until) const { return Instead(Cause {why}, lasts); }
	UpscalerAnswer NoPlace() const { return Instead(f_.no_place, f_.no_place.code == Because::QssrChecking ? Lasts::Waits : Lasts::Until); }
	UpscalerAnswer Nothing(Because why) const { return With({kSwitchedOff, "Off"}, {why}, Lasts::Until); }
	UpscalerAnswer GamesOwn(Cause why, Lasts lasts = Lasts::Waits) const { return With(RunsAs(UpscalerKind::Game), std::move(why), lasts); } // (on the PSSR route too)
	UpscalerAnswer GamesOwn(Because why, Lasts lasts = Lasts::Waits) const { return GamesOwn(Cause {why}, lasts); }
	UpscalerAnswer NotYet(Because why) const { return With({kNothingYet, "no upscaler yet"}, {why}, Lasts::Starts); }
	// Both routes: the upscaler's program is gone, or was never there. Nothing: it is there, or on its way.
	std::optional<UpscalerAnswer> IsGone() const {
		const auto gone = WhyGone(f_);
		return gone ? std::optional(Instead(gone->why, gone->passes ? Lasts::Waits : Lasts::Until)) : std::nullopt;
	}
	// Both routes: it runs, and not at the size the game renders at now.
	std::optional<UpscalerAnswer> OtherSize() const {
		if (f_.size_moves) return Instead(Because::SizeMoves, Lasts::Waits);
		return f_.build_seconds >= kLastsSeconds ? std::optional(Instead(Because::NewSize, Lasts::Waits)) : std::nullopt;
	}
	// It runs, but as another one.
	UpscalerAnswer AsStandIn() const {
		return StandIn() ? With(RunsAs(Upscale::Of(f_.stood_in_for).stand_in), {Because::NotInFiles}, Lasts::Until) : a_;
	}

private:
	[[nodiscard]] bool StandIn() const { return f_.stood_in_for != UpscalerKind::Game; }
	UpscalerAnswer With(Runs runs, Cause why, Lasts lasts) const {
		UpscalerAnswer a = a_;
		a.state          = lasts == Lasts::Until ? FallbackState::Off : why.code == Because::None ? FallbackState::Starting : FallbackState::Paused;
		a.runs           = std::move(runs);
		a.why            = std::move(why);
		a.starting       = lasts == Lasts::Starts;
		a.between        = lasts == Lasts::Between;
		return a;
	}

	const UpscalerFacts& f_;
	const Runs           instead_;
	UpscalerAnswer       a_;
};

// Why plain scaling has written the packets for a while (the codes: nativeUpscaler.cpp, PssrPacket).
UpscalerAnswer PlainScaling(const Answer& answer, const char* reason) {
	const auto is = [reason](const char* code) { return std::strcmp(reason, code) == 0; };
	if (is("memory")) return answer.Instead(Because::Memory, Lasts::Waits);
	if (is("contract") || is("refused")) return answer.Instead(Because::PssrUnusable);
	if (is("settings")) return answer.Instead(Because::PssrNotWithFramegen);
	if (is("layout") || is("unavailable")) return answer.Instead(Because::Restarting, Lasts::Waits);
	return answer.Instead(Because::TooSlow, Lasts::Waits); // busy, pack
}

UpscalerAnswer WithPssr(const UpscalerFacts& f) {
	const Answer answer(f);
	const auto&  p = f.packets;
	if (!p.upscaled) return answer.AsAsked();
	if (f.upscaler != UpscalerKind::Game && !p.in_headset && GoesItsOwnWay(p)) return answer.GamesOwn(Because::PssrNotUsed); // (before what an upscaler lacks: none would run)
	if (f.upscaler != UpscalerKind::Game && !p.in_headset && !p.refused.empty() && p.refused_seconds >= kLastsSeconds) {
		return answer.GamesOwn(Cause {Because::PssrRefused, p.refused}, Lasts::Until);
	}
	const bool plain = p.plain_seconds >= 0 && p.plain_reason != nullptr, lasts = plain && p.plain_seconds >= kLastsSeconds;
	if (f.upscaler == UpscalerKind::Game) {
		return lasts ? answer.Instead(Because::PssrWithoutUpscaler) : answer.AsAsked();
	}
	if (f.no_place.code != Because::None) return answer.NoPlace();
	if (const auto gone = answer.IsGone()) return *gone;
	if (p.in_headset) return answer.GamesOwn(Because::VrHeadset);
	if (p.unwritten_ms < 0) return answer.NotYet(Because::FirstScene);
	if (p.idle_seconds >= kLastsSeconds) return answer.GamesOwn(Because::NoScene, Lasts::Between); // (before what the last packets were like: that is over)
	if (static_cast<double>(p.unwritten_ms) >= kLastsSeconds * 1000) return answer.Nothing(Because::PssrUnusable);
	if (!plain && p.taken == 0) return answer.NotYet(Because::None);
	if (const auto other = answer.OtherSize()) return *other;
	if (plain && std::strcmp(p.plain_reason, "starting") == 0) return answer.Instead(Because::None, Lasts::Starts);
	if (lasts) return PlainScaling(answer, p.plain_reason);
	return p.unfit_often ? answer.Instead(Because::SceneUnusable, Lasts::Waits) : answer.AsStandIn();
}

UpscalerAnswer WithoutPssr(const UpscalerFacts& f) {
	const Answer answer(f);
	if (f.upscaler == UpscalerKind::Game && f.title_supported && f.own_waits) return answer.Instead(Because::Memory, Lasts::Waits);
	if (f.upscaler == UpscalerKind::Game || !f.title_supported) return answer.AsAsked();
	if (f.no_place.code != Because::None) return answer.NoPlace();
	if (!f.input_proven) {
		if (f.packets_refused) return answer.Nothing(f.old_profile ? Because::OldProfile : Because::PssrUnknown); // (PSSR is all the game has there)
		return f.input_unreadable ? answer.Instead(Because::GameUnreadable)
		                          : answer.Instead(Because::FirstScene, Lasts::Starts);
	}
	if (const auto gone = answer.IsGone()) return *gone;
	// Before the state of the run: with these the upscaler is not even asked to start.
	if (f.hdr_refused) return answer.Instead(Because::OnlySdr);
	if (f.sdr_refused) return answer.Instead(Because::OnlyHdr);
	if (f.refused_size != Size {}) {
		return answer.Instead(Cause {Because::SizeRefused, std::to_string(f.refused_size.w) + "x" + std::to_string(f.refused_size.h)}, Lasts::Waits);
	}
	if (f.jitter_refused || f.images_refused) return answer.Instead(Because::SceneUnusable, Lasts::Waits);
	if (f.calibrating) return answer.Instead(f.calibration_waits ? Because::Memory : Because::Learning, Lasts::Waits);
	if (const auto other = answer.OtherSize()) return *other;
	if (f.idle_seconds >= kLastsSeconds) return f.idle_refused ? answer.Instead(Because::SceneUnusable, Lasts::Waits) : answer.Instead(Because::NoScene, Lasts::Between);
	return f.runs ? answer.AsStandIn() : answer.Instead(Because::None, Lasts::Starts);
}

// One runs in the place of another. The reason is the one of the choice, for that is what the player can do something about. While the stand-in is on its way the
// answer is not a lasting one yet.
UpscalerAnswer InPlaceOf(const UpscalerFacts& f, UpscalerAnswer now) {
	const bool there = now.AsAsked() || now.starting;
	now.asked        = UpscalerName(f.asked);
	now.why          = f.asked_why;
	if (there) now.runs = RunsAs(f.upscaler);
	now.state = there || now.state == FallbackState::Off ? FallbackState::Off : FallbackState::Paused;
	return now;
}
} // namespace

std::optional<Gone> WhyGone(const UpscalerFacts& f) {
	if (f.not_built) return Gone {{Because::NotSetUp}, true};
	const bool waits = f.waits_for_room && !(f.start_failed && f.files_missing); // (without them there is nothing to wait for)
	if (f.start_failed && f.gpu_stuck) return Gone {{Because::UpscalerStuck}};
	if ((f.frame_failed || f.start_failed) && waits) return Gone {{f.no_memory ? Because::Memory : Because::NoAnswer}, true};
	if ((f.frame_failed || f.start_failed) && !f.no_memory && !f.why_not.empty()) return Gone {{f.frame_failed ? Because::StoppedFor : Because::NoStartFor, f.why_not}};
	if (f.frame_failed) return Gone {{f.no_memory ? Because::NoMemory : Because::Stopped}};
	if (f.start_failed) return Gone {{f.files_missing ? Because::FilesMissing : f.no_memory ? Because::NoMemory : Because::NoStart}};
	return std::nullopt;
}

UpscalerAnswer UpscalerState(const UpscalerFacts& facts) {
	auto now = facts.pssr ? WithPssr(facts) : WithoutPssr(facts);
	if (facts.asked != UpscalerKind::Game && facts.asked != facts.upscaler) now = InPlaceOf(facts, std::move(now));
	now.keeps = facts.picks || facts.upscaler == UpscalerKind::Qssr; // (what runs instead is Kyty's matter: the choice stays in the menu file)
	return now;
}

void Refusal::Set(UpscalerKind upscaler, Cause why) {
	std::lock_guard lock(mutex_);
	held_ = {.asked = UpscalerName(upscaler), .why = std::move(why)};
}
void Refusal::Forget() {
	std::lock_guard lock(mutex_);
	held_.reset();
}
std::optional<Shortfall> Refusal::Get() const {
	std::lock_guard lock(mutex_);
	return held_;
}

std::optional<Shortfall> UpscalerRow(const UpscalerAnswer& state, const std::optional<Shortfall>& refused, const UpscalerFacts& facts) {
	if (refused) {
		Shortfall row = *refused;
		row.keeps     = row.why.code == Because::StillATest || row.why.code == Because::OffBy; // (a switch is in its way, which can be turned)
		row.runs      = facts.upscaler == UpscalerKind::Game && facts.pssr ? Runs {kPlain, kPlainScaling} : RunsAs(facts.upscaler);
		return row;
	}
	return state.AsAsked() ? std::nullopt : std::optional<Shortfall>(state);
}

std::optional<Shortfall> BackendRow(UpscalerKind upscaler, bool vulkan_asked, bool on_d3d12) {
	if (!Upscale::Of(upscaler).on_vulkan || !vulkan_asked || !on_d3d12) return std::nullopt;
	return Shortfall {.asked = "Vulkan", .runs = {"d3d12", "D3D12"}, .why = {Because::VulkanNoStart}};
}

NotOffered WithoutProfile(const StartChoices& asked, FrameGenMode framegen, Because why) {
	NotOffered         n;
	const UpscalerKind upscaler = asked.hlx_by_mode ? UpscalerKind::Hlx : asked.automatic ? asked.automatic_upscaler : asked.upscaler.value_or(UpscalerKind::Game);
	if (upscaler != UpscalerKind::Game) n.upscaler = {.asked = UpscalerName(upscaler), .runs = RunsAs(UpscalerKind::Game), .why = {why}};
	if (const auto wanted = asked.framegen.value_or(FrameGenMode::Off); wanted != FrameGenMode::Off && framegen == FrameGenMode::Off) {
		n.framegen = {.asked = FrameGenName(wanted), .runs = RunsAs(FrameGenMode::Off), .why = {why}};
	}
	n.status = std::string("Kyty's upscalers: ") + BriefText({why});
	return n;
}

Shortfall KeptOutputRow(int asked) {
	const auto name = [](const std::string& value) { return std::string(OptionLabel(RowKey::Output, OptionIndex(RowKey::Output, value))); };
	return {.asked = name(std::to_string(asked)), .runs = {"2160", name("")}, .why = {Because::RenderLarger}, .keeps = true};
}

std::string StatusText(const StatusFacts& facts) {
	std::string text;
	const auto  add = [&text](const char* sentence) { text += (text.empty() ? "" : " \xc2\xb7 ") + std::string(sentence); };
	if (facts.old_profile) {
		add("Old upscaler profile: update all of Kyty");
	}
	if (facts.as_asked && facts.upscaler_ms > 0) {
		char line[64];
		std::snprintf(line, sizeof(line), "Upscaler %.1f ms", facts.upscaler_ms);
		add(line);
	}
	if (facts.output_unused) {
		add(facts.sized_in_play ? "Upscale to needs Render resolution: Fixed"
		                        : "Upscale to needs Render resolution: Fixed, then a restart");
	}
	if (facts.size_no_effect) add("Render resolution works only at 4K output");
	if (facts.slower_shaders) {
		add("Slower version runs. Retry: Decky, Flags, Upscaler");
	}
	return text;
}

Because WhyNoGuides(NoGuides why) {
	switch (why) {
		case NoGuides::None: return Because::None;
		case NoGuides::NoCall: return Because::NoSceneYet;
		case NoGuides::UnseenWriter:
		case NoGuides::FromCpu:
		case NoGuides::FromCompute:
		case NoGuides::Lost: return Because::FrameUnknown;
		case NoGuides::NotFinished: return Because::FrameUnfinished;
		case NoGuides::NoNumber: return Because::SceneGuides;
	}
	return Because::None;
}

} // namespace Picture::Control
