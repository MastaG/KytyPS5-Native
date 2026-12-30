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
	explicit Answer(const UpscalerFacts& f): f_(f), instead_(f.pssr || f.own_lent ? kPlainScaling : UpscalerName(UpscalerKind::Game)) {
		a_.asked = UpscalerName(StandIn() ? f.stood_in_for : f.upscaler);
	}
	UpscalerAnswer AsAsked() const { return a_; }
	UpscalerAnswer Instead(std::string why, Lasts lasts = Lasts::Until) const { return Runs(instead_, std::move(why), lasts); }
	UpscalerAnswer Nothing(std::string why) const { return Runs("Off", std::move(why), Lasts::Until); }
	UpscalerAnswer NotYet(std::string why) const { return Runs("no upscaler yet", std::move(why), Lasts::Starts); }
	// Both routes: the upscaler's program is gone, or was never there. Nothing: it is there, or on its way.
	std::optional<UpscalerAnswer> Gone() const;
	// Both routes: it runs, and not at the size the game renders at now.
	std::optional<UpscalerAnswer> OtherSize() const {
		if (f_.size_moves) return Instead(kSizeMoves, Lasts::Waits);
		return f_.build_seconds >= kLastsSeconds ? std::optional(Instead(kNewSize, Lasts::Waits)) : std::nullopt;
	}
	// It runs, but as another one.
	UpscalerAnswer AsStandIn() const {
		return StandIn() ? Runs(UpscalerName(Upscale::Of(f_.stood_in_for).stand_in), kNotInTheFiles, Lasts::Until) : a_;
	}

private:
	[[nodiscard]] bool StandIn() const { return f_.stood_in_for != UpscalerKind::Game; }
	UpscalerAnswer Runs(std::string running, std::string why, Lasts lasts) const {
		UpscalerAnswer a = a_;
		a.running        = std::move(running);
		a.why            = std::move(why);
		a.waits          = lasts != Lasts::Until;
		a.starting       = lasts == Lasts::Starts;
		a.between        = lasts == Lasts::Between;
		return a;
	}

	const UpscalerFacts& f_;
	const std::string    instead_;
	UpscalerAnswer       a_;
};

std::optional<UpscalerAnswer> Answer::Gone() const {
	constexpr const char* kNoMemory = "there was not enough memory for it";
	if (f_.not_built) return Instead("Kyty sets it up at the next game start (about 5 minutes, needs internet)", Lasts::Waits);
	const bool waits = f_.waits_for_room && !(f_.start_failed && f_.files_missing); // (without them there is nothing to wait for)
	if (f_.start_failed && f_.gpu_stuck) return Instead("an upscaler got stuck twice. Restart the game to use one again");
	if ((f_.frame_failed || f_.start_failed) && waits) return Instead(kWaitsForMemory, Lasts::Waits);
	if ((f_.frame_failed || f_.start_failed) && !f_.no_memory && !f_.why_not.empty()) return Instead(f_.why_not);
	if (f_.frame_failed) return Instead(f_.no_memory ? kNoMemory : "it stopped by itself");
	if (f_.start_failed) return Instead(f_.files_missing ? "its files are missing" : f_.no_memory ? kNoMemory : "it could not start");
	return std::nullopt;
}

// Why plain scaling has written the packets for a while (the codes: nativeUpscaler.cpp, PssrPacket).
UpscalerAnswer PlainScaling(const Answer& answer, const char* reason) {
	const auto is = [reason](const char* code) { return std::strcmp(reason, code) == 0; };
	if (is("memory")) return answer.Instead(kWaitsForMemory, Lasts::Waits);
	if (is("contract") || is("refused")) return answer.Instead("it can't use this game's PSSR picture");
	if (is("settings")) return answer.Instead("the chosen Frame generation does not work with PSSR");
	if (is("layout") || is("unavailable")) return answer.Instead("it is restarting", Lasts::Waits);
	return answer.Instead("it can't keep up with the game right now", Lasts::Waits); // busy, pack
}

UpscalerAnswer WithPssr(const UpscalerFacts& f) {
	const Answer answer(f);
	const auto&  p = f.packets;
	if (!p.upscaled) return answer.AsAsked();
	const bool plain = p.plain_seconds >= 0 && p.plain_reason != nullptr, lasts = plain && p.plain_seconds >= kLastsSeconds;
	if (f.upscaler == UpscalerKind::Game) {
		return lasts ? answer.Instead("with PSSR the game has no upscaler of its own. Choose another Upscaler") : answer.AsAsked();
	}
	if (const auto gone = answer.Gone()) return *gone;
	if (p.unwritten_ms < 0) return answer.NotYet(kFirstScene);
	if (static_cast<double>(p.unwritten_ms) >= kLastsSeconds * 1000) return answer.Nothing("it can't use this game's PSSR picture");
	if (!plain && p.taken == 0) return answer.NotYet("");
	if (const auto other = answer.OtherSize()) return *other;
	if (plain && std::strcmp(p.plain_reason, "starting") == 0) return answer.Instead("", Lasts::Starts);
	return lasts ? PlainScaling(answer, p.plain_reason) : answer.AsStandIn();
}

UpscalerAnswer WithoutPssr(const UpscalerFacts& f) {
	const Answer answer(f);
	if (f.upscaler == UpscalerKind::Game && f.title_supported && f.own_waits) return answer.Instead(kWaitsForMemory, Lasts::Waits);
	if (f.upscaler == UpscalerKind::Game || !f.title_supported) return answer.AsAsked();
	if (f.only_packets) return answer.Instead("it works only with the game's PSSR so far");
	if (!f.input_proven) {
		if (f.packets_refused) return answer.Nothing(f.old_profile ? kOldProfile : kPacketsUnknown); // (PSSR is all the game has there)
		return f.input_unreadable ? answer.Instead("Kyty's upscalers can't read this game's picture")
		                          : answer.Instead(kFirstScene, Lasts::Starts);
	}
	if (const auto gone = answer.Gone()) return *gone;
	// Before the state of the run: with these the upscaler is not even asked to start.
	if (f.hdr_refused) return answer.Instead("Kyty's upscalers work only without HDR in this game");
	if (f.refused_size != Size {}) {
		return answer.Instead("this scene is " + std::to_string(f.refused_size.w) + "x" + std::to_string(f.refused_size.h) + ", a size it can't take",
		                      Lasts::Waits);
	}
	if (f.jitter_refused || f.images_refused) return answer.Instead(kUnusable, Lasts::Waits);
	if (f.calibrating) return answer.Instead(f.calibration_waits ? kWaitsForMemory : kLearnsPicture, Lasts::Waits);
	if (const auto other = answer.OtherSize()) return *other;
	if (f.idle_seconds >= kLastsSeconds) return f.idle_refused ? answer.Instead(kUnusable, Lasts::Waits) : answer.Instead(kNoSceneNow, Lasts::Between);
	return f.runs ? answer.AsStandIn() : answer.Instead("", Lasts::Starts);
}
} // namespace

UpscalerAnswer UpscalerState(const UpscalerFacts& facts) {
	return facts.pssr ? WithPssr(facts) : WithoutPssr(facts);
}

void Refusal::Set(UpscalerKind upscaler, const char* why) {
	std::lock_guard lock(mutex_);
	held_ = {.asked = UpscalerName(upscaler), .running = {}, .why = why};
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
		row.running   = facts.upscaler == UpscalerKind::Game && facts.pssr ? kPlainScaling : UpscalerName(facts.upscaler);
		return row;
	}
	return state.AsAsked() ? std::nullopt : std::optional<Shortfall>(state);
}

std::optional<Shortfall> BackendRow(UpscalerKind upscaler, bool vulkan_asked, bool on_d3d12) {
	if (!Upscale::Of(upscaler).on_vulkan || !vulkan_asked || !on_d3d12) return std::nullopt;
	return Shortfall {.asked = "Vulkan", .running = "D3D12", .why = "it did not start on this PC"};
}

NotOffered WithoutProfile(const StartChoices& asked, FrameGenMode framegen, const char* why) {
	NotOffered         n;
	const UpscalerKind upscaler = asked.hlx_by_mode ? UpscalerKind::Hlx : asked.automatic ? asked.automatic_upscaler : asked.upscaler.value_or(UpscalerKind::Game);
	if (upscaler != UpscalerKind::Game) n.upscaler = {UpscalerName(upscaler), UpscalerName(UpscalerKind::Game), why};
	if (const auto wanted = asked.framegen.value_or(FrameGenMode::Off); wanted != FrameGenMode::Off && framegen == FrameGenMode::Off) {
		n.framegen = {FrameGenName(wanted), "Off", why};
	}
	n.status = std::string("Kyty's upscalers don't work here: ") + why + ".";
	return n;
}

std::string StatusText(const StatusFacts& facts) {
	std::string text;
	const auto  add = [&text](const char* sentence) { text += (text.empty() ? "" : " ") + std::string(sentence); };
	if (facts.old_profile) {
		add("This game's upscaler profile is from an older Kyty, so parts of the upscaler are missing. Update all of Kyty's files together.");
	}
	if (facts.as_asked && facts.upscaler_ms > 0) {
		char line[64];
		std::snprintf(line, sizeof(line), "The upscaler takes %.1f ms a frame.", facts.upscaler_ms);
		add(line);
	}
	if (facts.output_unused) {
		add(facts.sized_in_play ? "Upscale to has no effect now: it needs a fixed Render resolution."
		                        : "Upscale to has no effect in this start: the game must start with one of Kyty's upscalers and a fixed Render resolution.");
	}
	if (facts.size_no_effect) add("Render resolution has no effect here: the game's output is not 4K.");
	if (facts.slower_shaders) {
		add("A slower version runs: a game once ended while the fast one was being prepared. To try it again: Decky, Flags, Upscaler.");
	}
	return text;
}

std::string WhyNoGuides(NoGuides why) {
	switch (why) {
		case NoGuides::None: return "";
		case NoGuides::NoCall: return "the game hasn't drawn a scene it can use yet";
		case NoGuides::UnseenWriter:
		case NoGuides::FromCpu:
		case NoGuides::FromCompute:
		case NoGuides::Lost: return "Kyty can't tell which frame the game is showing";
		case NoGuides::NotFinished: return "Kyty can't tell when the game's frames are finished";
		case NoGuides::NoNumber: return "this scene's depth and motion can't be used";
	}
	return "";
}

} // namespace Picture::Control
