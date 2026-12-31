// What runs in place of the picture the player asked for, and why, in the player's words. The causes in the program's words are in the log.
//
// Pure: the caller collects the facts, twice a second at most, and gives the answers to the menu.
#pragma once
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/ledger/missingGuides.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace Picture::Control {

inline constexpr const char* kPlainScaling = "Plain scaling (softer)"; // the name of kPlain

inline constexpr double kLastsSeconds = 5.0; // less than this without the upscaler is not worth a word

// Why frame generation stands still when the shown pictures have no frame it knows; None: they have one. For a Shortfall that is Paused.
Because WhyNoGuides(NoGuides why);

// What the upscaler's state is made of.
struct UpscalerFacts {
	UpscalerKind upscaler     = UpscalerKind::Game;
	UpscalerKind stood_in_for = UpscalerKind::Game; // Start::stood_in_for
	bool         picks        = false;              // Kyty puts another one in the place of one that cannot run (upscalerPick.h): `upscaler` is what runs, or starts
	UpscalerKind asked        = UpscalerKind::Game; // and this is what the player reads as asked for, with why it does not run (UpscalerPick::Told)
	Cause        asked_why {};
	// The run
	bool not_built      = false; // its library is made on this PC, before a start of the game: that has not happened
	bool frame_failed   = false;
	bool start_failed   = false;
	bool no_memory      = false; // what failed did so for memory
	bool waits_for_room = false; // and it starts again by itself, when there is enough memory or, where it was late, after a while (Upscale::Phase::Waiting)
	bool gpu_stuck      = false; // no upscaler can start any more before the game is started again (upscale/session.h, GpuStuckTwice)
	bool files_missing  = false;
	std::string why_not;           // an upscaler that works in the game's frame: why it failed, in its own words
	Cause no_place;                // such a one: why there is nowhere in this game's frames for it, or nothing to start (its library). None: there is
	bool runs           = false;
	bool size_moves     = false; // its network is for one render size, and the game changes that faster than it can be built again (upscale/networkSize.h)
	double build_seconds = 0;    // how long it has been built again so far
	// PSSR: the upscaler takes the game's own packets, and a plain scaling pass writes those it does not take.
	struct Packets {
		bool        upscaled      = false;   // (else a diagnostic mode: no upscaler is meant to run)
		bool        in_headset    = false;   // the game shows a VR headset its picture and makes no packets for it: its own upscaler does that
		double      plain_seconds = -1;      // how long plain scaling has written every packet; < 0: it does not
		const char* plain_reason  = nullptr; // the code of the last packet
		int64_t     unwritten_ms  = -1;      // how long nothing has written them; < 0: none has come yet
		int         taken         = 0;       // by the upscaler, so far
		bool        unfit_often   = false;   // some of them, and too many, are not what the title's route file says: those are scaled plainly, one here and one there
		std::string refused;                 // what Kyty's PSSR library has refused the game, and no packet has come since; empty: nothing
		double      refused_seconds = 0;     // since when
		double      idle_seconds    = 0;     // for how long the game has shown pictures without one (run/idleTime.h); 0: they come, or it stands still
		double      own_taa_seconds = 0;     // how long the game has run its own TAA, which PSSR takes the place of; 0: it does not
	};
	bool    pssr = false;
	Packets packets;
	// Without PSSR
	bool title_supported = false;
	bool own_lent        = false; // the game's own upscaler has no memory: Kyty's got it (memory/lentMemory.h)
	bool own_waits       = false; // it is wanted again, and there was not enough to give it back
	bool packets_refused = false; // the game sends packets all the same (Pro mode), and its profile does not say that they are known
	bool old_profile     = false; // TitleProfile::outdated
	bool input_proven    = false; // adapters/liveCheck.h
	bool input_unreadable = false;
	bool hdr_refused     = false; // the upscalers take only the SDR picture of this game, and it shows HDR
	bool sdr_refused     = false; // the other way round, for this upscaler
	Size refused_size;            // a render size the route before the last pass has refused for a while
	bool jitter_refused  = false;
	bool images_refused  = false; // for a while no frame's images have fitted the upscaler's
	double idle_seconds    = 0;      // for how long the game has shown pictures without one for the upscaler, which runs or may start (run/idleTime.h)
	bool   idle_refused    = false;  // and it asks for upscaling all the same
	bool calibration_waits = false;  // for memory
	bool calibrating       = false;  // the game's TAA is still being measured
};
// The route is open, and the game does not take it: no packet comes, and its own TAA makes the picture. (With neither it shows no scene, or one whose TAA the
// profile does not name.) Nothing that Kyty has refused it: that would be the reason, and not the game's choice.
inline bool GoesItsOwnWay(const UpscalerFacts::Packets& p) {
	return p.refused.empty() && p.own_taa_seconds >= kLastsSeconds && (p.unwritten_ms < 0 || p.idle_seconds >= kLastsSeconds);
}
struct UpscalerAnswer: Shortfall {
	bool               starting = false; // it has not run yet
	bool               between  = false; // it can run, and there is nothing for it at the moment
	[[nodiscard]] bool AsAsked() const { return runs.name.empty(); }
};
UpscalerAnswer UpscalerState(const UpscalerFacts& facts);
// Why its program is gone, or was never there. `passes`: it starts again by itself. Nothing: it is there, or on its way.
struct Gone {
	Cause why;
	bool  passes = false;
};
std::optional<Gone> WhyGone(const UpscalerFacts& facts);

// The row's report for `between`. It says what goes on now, and nothing about the run as a whole: the plan file, which is read after the game, leaves it out.
inline bool BetweenScenes(const Fallback& f) {
	return f.state == FallbackState::Paused && f.row == "upscaler" && (f.code == Because::NoScene || f.code == Because::VrHeadset);
}

// The upscaler a change of the settings did not take. Held until another one is taken or the player has been told.
class Refusal { // any thread
public:
	void                                   Set(UpscalerKind upscaler, Cause why);
	void                                   Forget();
	[[nodiscard]] std::optional<Shortfall> Get() const; // `runs` is left to the caller

private:
	mutable std::mutex       mutex_;
	std::optional<Shortfall> held_;
};
// The Upscaler row: a refused choice before what stands in for the present one. It then names the choice that stays, not what stands in for
// that while it starts: the menu sets its row to it.
std::optional<Shortfall> UpscalerRow(const UpscalerAnswer& state, const std::optional<Shortfall>& refused, const UpscalerFacts& facts);

// Row "hlx_backend": Vulkan was asked for, and the helper says that it serves an upscaler which it could serve so on D3D12.
std::optional<Shortfall> BackendRow(UpscalerKind upscaler, bool vulkan_asked, bool on_d3d12);

// Row "output": an "Upscale to" of `asked` lines, below what the game renders (Choices::KeepsOutput). The choice stays, and holds again by itself.
Shortfall KeptOutputRow(int asked);

// A title without a profile (facts/titleProfile.h) has none of the upscaler's rows, so nothing there can say what is missing. These do.
// Why: Because::NoProfile, ProfileUnusable or ProfileOfOther.
// How Kyty gets at a game's frames: by its profile, or by its own PSSR calls, which need none. Those are opened when the game's code is in place,
// and before that nobody can say whether they will be (loader/pssrUnlock.h).
enum class PssrWay : uint8_t { None, NotKnownYet, Open };
enum class WayIn : uint8_t { None, NotKnownYet, There };
constexpr WayIn WayInto(bool by_profile, PssrWay pssr) {
	if (by_profile || pssr == PssrWay::Open) return WayIn::There;
	return pssr == PssrWay::NotKnownYet ? WayIn::NotKnownYet : WayIn::None;
}
// WayIn::None: what the player is told.
struct NotOffered {
	std::optional<Shortfall> upscaler, framegen; // what the start asked for all the same
	std::string              status;             // the menu's line
};
// `why`: one of the three. `framegen`: what runs; MAKO FG's own program needs no profile.
NotOffered WithoutProfile(const StartChoices& asked, FrameGenMode framegen, Because why);

// The menu's lines under the settings: what no row says.
struct StatusFacts {
	bool   as_asked       = false; // a Kyty upscaler runs
	double upscaler_ms    = 0;     // a frame
	bool   output_unused  = false; // "Upscale to" below 4K is chosen, and nothing fixes the render size
	bool   sized_in_play  = false; // the player can fix it now; elsewhere it is fixed before the game starts
	bool   size_no_effect = false; // a render size is chosen, and the game's output is not the one it is for
	bool   slower_shaders = false; // HLX FSR 4 leaves its fast version out (upscale/helperProcess.h, TierNote)
	bool   old_profile    = false; // TitleProfile::outdated
};
std::string StatusText(const StatusFacts& facts);

} // namespace Picture::Control
