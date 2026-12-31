// What is known of the running executable: its profile, what this start wrote into it, the measurement of a TAA that nobody has studied, the check of
// the first frames that the input is what the profile says, and what the game has shown of itself since: HDR, and which last pass it draws.
//
// No lock. It is made while the process starts; its files are read at the first question that needs them, which is the main thread's (ReadFiles). What
// changes after that are atomics here, and the calibrator and the live check, which have locks of their own. Any thread may ask anything.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/late.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/startPlan.h"

namespace Picture::Run {

class Title {
public:
	// `proven`: told once, on a thread of its own, that the input is what the profile says.
	Title(const Emulator& emulator, std::function<void()> proven);
	Title(const Title&)            = delete;
	Title& operator=(const Title&) = delete;

	[[nodiscard]] const Control::Switches& Switches() const { return switches_; }

	// ---- Its files ----
	void                                       ReadFiles() const { (void)Plan(); } // (which asks the profile)
	[[nodiscard]] const Facts::TitleProfile&   Profile() const { // (here, for RECORD asks it several times at each pass)
		const auto* const there = profile_.There();
		return there != nullptr ? *there : ReadProfile();
	}
	[[nodiscard]] const Titles::StartPlan&     Plan() const; // this start's render size comes from it
	[[nodiscard]] bool                         SlowReads() const; // GuestBacking::proc_mem_when_busy

	// ---- Its render size ----
	// The sizes the render mode table wrote at this start, when the title's env file asks for them (KYTY_UPSCALER_RR_COMPOSITE=1): the upscaler then
	// works at the last pass, at one of them. None before the loader has written them (SizesKnown), and that answer is not kept: the menu asks early.
	Titles::WrittenSize&             Written() const;
	bool                             ReadWritten(); // others were written in play. False: they are none of this title's upscaler
	[[nodiscard]] bool               WritesInPlay() const { return SizesKnown() && writes_in_play_.load(std::memory_order_relaxed); }
	[[nodiscard]] bool               SizesKnown() const { return &Written() != &no_size_yet_; }
	// The loader sets it while the game runs, and no plan has fixed it for this start (one that was started with the game's own upscaler): the level it is now,
	// kNoLevel where the size is none; whether it is known. KYTY_UPSCALER_LIVE_FOLLOW=0: neither.
	[[nodiscard]] Size               SizeAsked() const { return emulator_.live_render_size != nullptr ? emulator_.live_render_size() : Size {}; } // what the loader sets in play, after any start; {0, 0}: nothing
	[[nodiscard]] Size               LiveSize() const; // {0, 0}: nobody sets it in play, or not for an upscaler
	[[nodiscard]] int                LiveLevel() const { return Titles::LevelToSet(LiveSize()); }
	[[nodiscard]] bool               SizedLive() const { return LiveSize() != Size {}; }
	[[nodiscard]] bool               FollowsSize() const { return Switches().taa.follow_size && (Plan().applied || SizedLive()); } // the upscaler starts again at the size the game goes to
	[[nodiscard]] bool               SizedAtStart() const { return Plan().applied || Written().Now() > 0; } // it is fixed for this start
	[[nodiscard]] bool               SizeIsSet() const { return SizedAtStart() || SizedLive(); } // by Kyty, either way
	[[nodiscard]] Titles::Sizing     Sizing() const;    // of the start
	[[nodiscard]] Titles::Sizing     SizingNow() const; // and with what is set in play
	Titles::ResolutionTable&         Table() { return table_; } // its own resolution controller, where the profile maps it
	const Titles::ResolutionTable&   Table() const { return table_; }

	// ---- Whether the profile is that of the code that runs. A title with a TAA of its own: Choices::Offered ----
	enum class Code : int8_t { NotChecked, Profiled, Other };
	[[nodiscard]] Code Running() const { return code_.load(std::memory_order_acquire); }
	void               RunsCode(Code code) { code_ = code; }

	// ---- PSSR ----
	[[nodiscard]] Adapters::Pssr::Mode PssrMode() const { return switches_.pssr.mode; }
	[[nodiscard]] bool                 PssrSession() const; // the game's packets are its way to the upscaler
	// On the PSSR route of a game that has the mirroring of its picture as a setting: what that is now. None: the profile says it (framegen.mirrored).
	[[nodiscard]] std::optional<bool>  DisplayMirrored() const { return emulator_.display_mirrored != nullptr ? emulator_.display_mirrored() : std::nullopt; }
	[[nodiscard]] bool                 PssrRoute() const { return emulator_.pssr_open() || PssrSession(); }

	// ---- HDR and the last pass ----
	void               ToldHdr(bool hdr) { told_hdr_.store(hdr, std::memory_order_relaxed); } // that its display is HDR, or not
	[[nodiscard]] bool WasToldHdr() const { return told_hdr_.load(std::memory_order_relaxed); }
	bool               DrewLastPass(Adapters::Composite::LastPass pass); // true: another one than before
	[[nodiscard]] bool LastPassSeen() const { return last_pass_.load(std::memory_order_relaxed) != Adapters::Composite::LastPass::None; }
	[[nodiscard]] bool LastPassIsHdr() const; // the one that is in use
	[[nodiscard]] bool OnlySdrIsKnown() const { return Profile().last_pass && !Profile().last_pass->hdr; }
	[[nodiscard]] Facts::LastPassShader LastPassScene() const; // how the scene is that this one shows. No last pass is known: the defaults

	// ---- Its TAA ----
	// What it holds beside the four images (Facts::ExactInputs): the upscaler gets it, and takes only exact frames. Null: nothing is known, or the
	// switch is off. From dmorazasanchez's fork (68c0ce0f5, a195117ee, db9e8a254).
	[[nodiscard]] const Facts::ExactInputs* ExactInputs() const;
	// A TAA found in the game's files but never studied (adapters/calibration). While it is measured it runs itself, and nothing is upscaled or made
	// between.
	Adapters::Calibration::Calibrator& Calibration() const;
	void                               ReadCalibration() const;
	// Whether anything about its TAA is still not known. Makes nothing: before the calibrator is there nothing is.
	[[nodiscard]] bool Calibrating() const {
		if (!Profile().calibration) return false;
		const auto* there = calibration_.There();
		return there == nullptr || there->Measuring();
	}
	[[nodiscard]] bool                 AppliesExposure() const; // it was measured to write colour x exposure, so the upscaler's output is scaled likewise
	bool                               MeasuredFlags(uint32_t* creation_flags) const; // false: nothing has been measured

	// ---- The check of its first frames ----
	[[nodiscard]] const Adapters::LiveCheck& Check() const { return check_; }
	[[nodiscard]] bool                       Verified() const { return check_.Passed(); }
	void                                     Complete(const Adapters::CapturedFrame& frame); // every image its passes bind is the one its description names
	void                                     Refused(std::string why);
	void                                     Mismatched(std::string why);

private:
	const Facts::TitleProfile& ReadProfile() const;
	[[nodiscard]] std::string CalibrationFile() const;
	void                      KeepCheckResult() const;

	const Emulator&             emulator_;
	const Control::Switches     switches_;
	const std::function<void()> proven_;

	// What videoOut told the title of its display, and which of its two last passes has run: that decides as soon as there was one, for the game has an HDR
	// setting of its own.
	std::atomic<bool>                          told_hdr_ {false};
	std::atomic<Adapters::Composite::LastPass> last_pass_ {Adapters::Composite::LastPass::None};
	Titles::ResolutionTable                    table_;
	std::atomic<Code>                          code_ {Code::NotChecked};
	Adapters::LiveCheck                        check_;

	mutable Late<const Facts::TitleProfile>          profile_;
	mutable Late<const Titles::StartPlan>            plan_;
	mutable Late<Titles::WrittenSize>                written_;
	mutable Titles::WrittenSize                      no_size_yet_ {Titles::WrittenLevels {}};
	mutable std::atomic<bool>                        writes_in_play_ {false};
	mutable Late<Adapters::Calibration::Calibrator>  calibration_;
};

} // namespace Picture::Run
