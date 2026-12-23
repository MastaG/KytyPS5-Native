// What runs in place of the picture the player asked for, and why, in the player's words. The causes in the program's words are in the log.
//
// Pure: the caller collects the facts, twice a second at most, and gives the answers to the menu.
#pragma once
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/ledger/missingGuides.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace Picture::Control {

// Reasons more than one place gives. All texts are shown as "X isn't running. Using Y instead: <why>."
inline constexpr const char* kPlainScaling   = "Plain scaling (softer)"; // where there is no upscaler of the game's to go back to
inline constexpr const char* kNotInTheFiles  = "it is not part of the upscaler files on this PC";
inline constexpr const char* kWaitsForMemory = "the game needs the memory. It starts by itself when there is enough";
inline constexpr const char* kUnusable       = "it can't use the picture of this scene";
inline constexpr const char* kFirstScene     = "it starts with the game's first 3D scene";
inline constexpr const char* kNoKnownScene   = "the game shows no 3D scene it knows right now";
inline constexpr const char* kLearnsPicture  = "Kyty is learning this game's picture, about a minute of play";
inline constexpr const char* kNoMemoryNow    = "there is not enough memory for it right now";
inline constexpr const char* kPacketsUnknown = "Kyty hasn't learned this game's PSSR picture yet";
inline constexpr const char* kOldProfile     = "its upscaler profile is from an older Kyty";

// Why frame generation stands still when the shown pictures have no frame it knows; empty: they have one. A `why` for a Shortfall that waits.
std::string WhyNoGuides(NoGuides why);

// One row of the menu that does not run as asked.
struct Shortfall {
	std::string asked, running, why;
	bool        waits = false; // it ends by itself, or at the next start
};

// What the upscaler's state is made of.
struct UpscalerFacts {
	UpscalerKind upscaler     = UpscalerKind::Game;
	UpscalerKind stood_in_for = UpscalerKind::Game; // Start::stood_in_for
	// The run
	bool not_built      = false; // its library is made on this PC, before a start of the game: that has not happened
	bool frame_failed   = false;
	bool start_failed   = false;
	bool no_memory      = false; // what failed did so for memory
	bool gpu_stuck      = false; // no upscaler can start any more before the game is started again (upscale/session.h, GpuStuckTwice)
	bool files_missing  = false;
	bool runs           = false;
	// PSSR: the upscaler takes the game's own packets, and a plain scaling pass writes those it does not take.
	struct Packets {
		bool        upscaled      = false;   // (else a diagnostic mode: no upscaler is meant to run)
		double      plain_seconds = -1;      // how long plain scaling has written every packet; < 0: it does not
		const char* plain_reason  = nullptr; // the code of the last packet
		int64_t     unwritten_ms  = -1;      // how long nothing has written them; < 0: none has come yet
		int         taken         = 0;       // by the upscaler, so far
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
	Size refused_size;            // a render size the route before the last pass has refused for a while
	bool jitter_refused  = false;
	bool images_refused  = false; // for a while no frame's images have fitted the upscaler's
	bool no_scene        = false; // for a while the game has shown pictures, and none has come to the upscaler (NoScene)
	bool calibration_waits = false;  // for memory
	std::function<bool()> calibrating = [] { return false; }; // whether the game's TAA is still being measured; asked only when nothing else is left to say
};
struct UpscalerAnswer: Shortfall {
	bool               starting = false; // it has not run yet
	bool               between  = false; // it can run, and there is nothing for it at the moment
	[[nodiscard]] bool AsAsked() const { return running.empty(); }
};
UpscalerAnswer UpscalerState(const UpscalerFacts& facts);

// The row's report for `between`. It says what goes on now, and nothing about the run as a whole: the plan file, which is read after the game, leaves it out.
inline bool BetweenScenes(const Fallback& f) { return f.waits && f.row == "upscaler" && f.why == kNoKnownScene; }

// Whether the game has shown pictures for a while without one for the upscaler, which could take them. That is so in a menu or while a level loads, and also
// when the game draws its scene with a pass that the title's profile does not name (PPSA10112 has another TAA for each range of render size): Kyty cannot tell
// these apart, so what the player reads is true of all of them. While the game stands still, as behind Kyty's own menu, no time counts. One thread.
class NoScene {
public:
	static constexpr double   kSeconds = 5;
	static constexpr uint64_t kFlips   = 60; // (12 pictures a second and more)

	// `could`: the upscaler runs, or may start, and the way to it has been checked. `pictures`: a count that changes with each one it made; `flips`: the game's.
	bool Look(bool could, uint32_t pictures, uint64_t flips, double now) {
		if (!could || !since_ || pictures != since_->pictures) since_ = Since {pictures, flips, now};
		return now - since_->time >= kSeconds && flips - since_->flips >= kFlips;
	}

private:
	struct Since {
		uint32_t pictures = 0;
		uint64_t flips    = 0;
		double   time     = 0;
	};
	std::optional<Since> since_;
};

// The upscaler a change of the settings did not take. Held until another one is taken or the player has been told.
class Refusal { // any thread
public:
	void                                   Set(UpscalerKind upscaler, const char* why);
	void                                   Forget();
	[[nodiscard]] std::optional<Shortfall> Get() const; // `running` is left to the caller

private:
	mutable std::mutex       mutex_;
	std::optional<Shortfall> held_;
};
// The Upscaler row: a refused choice before what stands in for the present one. It then names the choice that stays, not what stands in for
// that while it starts: the menu sets its row to it.
std::optional<Shortfall> UpscalerRow(const UpscalerAnswer& state, const std::optional<Shortfall>& refused, const UpscalerFacts& facts);

// Row "hlx_backend": Vulkan was asked for, and the helper says that it serves an upscaler which it could serve so on D3D12.
std::optional<Shortfall> BackendRow(UpscalerKind upscaler, bool vulkan_asked, bool on_d3d12);

// A title without a profile (facts/titleProfile.h) has none of the upscaler's rows, so nothing there can say what is missing. These do.
inline constexpr const char* kNoProfile      = "there is no upscaler profile for this version of the game";
inline constexpr const char* kProfileUnusable = "Kyty can't use its upscaler profile";
inline constexpr const char* kProfileOfOther = "its upscaler profile is for another version of the game";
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
NotOffered WithoutProfile(const StartChoices& asked, FrameGenMode framegen, const char* why);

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
