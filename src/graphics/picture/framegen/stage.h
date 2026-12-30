// Frame generation as a stage: the one owner of what it is doing (stageState.h) and of its memory.
//
// It asks before it takes: its thread reads what memory there is and judges the whole need of the player's choice, the guide buffer and the
// generator in one (memory/room.h), before either is made. No room: nothing is made, the player reads why, and the question is asked again as
// PauseRule says. A pause gives everything back: the presenter frees the generator at its next flip, then the buffer goes once the GPU is done
// with it. Coming back is a new start through the same question.
//
// The threads: RECORD gets the buffer for a frame's copies, PRESENT leave to run a generator, MARK reports the flips. None of them waits, reads
// a file or allocates here; the stage's own thread does. It also does the errands of the generator (errands.h), whose memory counts as held until
// they are over.
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "graphics/picture/framegen/broughtBack.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/memoryNeed.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stageState.h"
#include "graphics/picture/framegen/unusableFrames.h"
#include "graphics/picture/memory/pauseRule.h"
#include "graphics/picture/memory/systemMemory.h"

namespace Picture::FrameGen {

// One for the process, never destroyed: its thread runs until the process has gone.
class Stage {
public:
	struct Facts {
		bool upscaler_ahead = false, upscaler_soon = false, upscaler_takes = false; // Memory::Claims
		bool measuring      = false; // the game's TAA is being calibrated: it needs the guides, with or without frame generation
		bool unusable       = false; // no frame can have guides now: Kyty cannot read this game's picture, or this scene's
	};
	struct Plan { // for a game with this output; it is 0 x 0 as long as no frame has shown it
		std::optional<GuideAsk> guides; // nothing: this choice reads none. A calibration always does
		GeneratorAsk            generator; // (its output is the size of the shown frames, once they are known)
		uint64_t                more = 0; // bytes that other parts allocate for it
	};
	// Called without a lock. On the stage's thread, but `plan` also where CostMiB is asked, and `changed` where the state was changed: that is also
	// whoever calls Choose, and PRESENT (Allowed, FramesAre, Lost).
	struct Hooks {
		std::function<Facts()>                                facts;
		std::function<Plan(const Choice& choice, Size output)> plan; // maker None: what a calibration alone needs
		Memory::SystemMemory (*memory)() = nullptr; // with the GPU's
		std::function<bool()> before_guides; // false: there can be none
		std::function<void()> changed; // Now() is another
		bool                  own_thread = true; // false: the caller calls Turn itself (a test)
	};
	// `guard` false: it neither asks for memory nor gives it back when there is none (a diagnostic).
	Stage(const Hooks& hooks, RoleImages& images, bool guard): hooks_(hooks), images_(images), guard_(guard) {}
	// Before the thread runs: another buffer that frame generation alone uses. It is closed and freed with the guide buffer.
	void AlsoGivesBack(Gpu::LateBuffer& buffer) { others_.push_back(&buffer); }

	// ---- Any thread ----
	[[nodiscard]] Machine     Now() const;
	[[nodiscard]] std::string Trouble() const; // Failed, or Why::Frames or TooSlow: what the player is told
	[[nodiscard]] bool        Runs() const { return grant_.load(std::memory_order_acquire) != 0; } // it has leave to; frames are copied for it
	[[nodiscard]] bool        Holds() const;                                                    // it has memory, or is giving it back
	// How much there is of it now, as it was asked for: what its end gives back. The generator counts from its first picture on: it is granted, and held, before it
	// allocates, and as long as no frame has shown it a pair it has nothing. An upscaler's start would take that for room.
	[[nodiscard]] long        HeldMiB() const;
	// What a start of `choice` would ask for with nothing there yet, for frames as they are now: what the menu says it takes.
	[[nodiscard]] long        CostMiB(const Choice& choice) const;
	[[nodiscard]] bool        MeasureWaits() const { return measure_waits_.load(); }            // a calibration, for memory for its guides
	// The player's choice; maker None: off. The same one again, while it does not run, is another try.
	void Choose(const Choice& choice);

	// ---- PRESENT ----
	// What may run now. `chosen`: the player's choice as this flip reads it.
	Grant Allowed(const Choice& chosen);
	// Before a generator is made under a grant. False: that is over. After it: LetGo, once nothing of the generator is left.
	bool Hold(const Grant& grant);
	void LetGo();
	void Worked(); // a picture was made
	void Works();                                                     // the generator is ready: what was in its way is over
	// The generator makes nothing. When no picture comes for 2 s, it has failed, and gives everything back.
	void Broke(const char* why);
	// It works, but can make nothing from this frame; told of every such one. When no picture comes for 2 s the player reads that it waits, and why, until one
	// comes or no such frame does. One that has never made a picture gives its memory back: at the first frame in a format that it does not take, until the frames change, and
	// for depth and motion after 30 s, when this game's may all be like that. Never for TooSlow, which the game's next scene can end.
	void Unusable(Unfit what);
	// This grant's generator has ended and makes no picture any more: it has failed now. The player reads whether it stopped or never started, the
	// grant is over, and with it goes the generator, at the next Allowed; nobody makes it again before the player chooses. One that was Late is
	// paused instead, and started again after a while: 5 s, which each run shorter than a minute doubles, up to 80 s. One of a minute leaves it as it is, and
	// each further minute halves it again (memory/returnRule.h). MAKO FG's program was not told to go for lack of memory, so it is asked for no more than
	// its end gives back (mako/memoryNeed.h) and what any first start leaves, until it has started. One that Refused has failed for the frames there are: others
	// get another try (FramesAre).
	void Lost(const Grant& grant, Ended how = Ended::ForGood);
	// The game's frames have another look, and this size: a generator's images are as large, so for larger ones it asks again, and what failed
	// with the last ones may work with these.
	void FramesAre(Size size);

	// ---- RECORD ----
	// The guide buffer, for the copies of a frame with this output; empty: not now, or not yet. Only for a frame that could have guides: the first
	// one lets the question be asked.
	Gpu::LateBuffer::Use GuidesFor(Size output);

	// ---- MARK ----
	void FlipPassed() { flips_.fetch_add(1, std::memory_order_relaxed); } // the GPU has passed a flip, and so all commands before it

	// One look: all that the thread does.
	void Turn();

private:
	// Commands that were written before the buffer was closed are done when so many flips have passed since. A picture without HUD is made
	// before its own frame's flip, and a game is two or three frames ahead of the GPU.
	static constexpr uint64_t kFlips        = 16;
	static constexpr double   kLeavingSec   = 3.0; // what goes in order is gone by then
	static constexpr double   kRefusedSec   = 10.0; // between the log lines of a refusal whose reason goes to and fro
	static constexpr double   kNearlySec    = 10.0; // after something that was not memory: PauseRule's 5 s of calm, and some more
	static constexpr int      kTroubleLooks = 8, kNoPictureLooks = 120;
	static constexpr double   kLookSec      = 0.24; // PauseRule is asked every 250 ms, whatever wakes the thread
	static constexpr double   kAgainSec     = 30.0; // a calibration's buffer that could not be allocated though there was room
	struct Seen { // a look at what the lock guards
		Machine  machine;
		Choice   choice;
		uint32_t asked       = 0;
		bool     uses_guides = false;
		bool     refused     = false;
		uint32_t lates = 0, late_asked = 0;
	};

	[[nodiscard]] Seen Look() const;
	[[nodiscard]] bool GeneratorIsThere() const { return held_.load() || !errands_.Empty(); } // (its end is among them before LetGo)
	[[nodiscard]] bool RuleIsDue();
	bool               Tell(const Seen& seen, Event event, Why why, const Memory::SystemMemory* now, long need);
	void               Ask(const Facts& facts, const Seen& seen);
	[[nodiscard]] Why  WhyNot(bool first, const Memory::SystemMemory& now, long need);
	[[nodiscard]] bool WaitsForLate(const Seen& seen);
	struct Need { // MiB
		long generator = 0;
		long guides    = 0;
		Size output;   // for pictures of this size
		[[nodiscard]] long All() const { return generator + guides; }
	};
	[[nodiscard]] Need NeedOf(const Plan& plan, bool again) const; // with nothing there yet. `again`: after one that was late
	void               Start(const Seen& seen, const Plan& plan, const Memory::SystemMemory& now, const Need& need);
	void               Watch(const Facts& facts, const Seen& seen);
	void               NotThisFormat();
	void               NoTrouble(); // with mutex_
	struct Came {
		Event event;
		Why   why = Why::None;
	};
	[[nodiscard]] std::optional<Came> WhatCameOfIt(); // under the lock: at a look
	void               Measure(const Facts& facts);
	void               MakeToMeasure(Size output);
	[[nodiscard]] bool Suits(const Plan& plan) const;
	[[nodiscard]] bool KeepsGuides(const Facts& facts) const;
	void               GiveGuidesBack();
	void               NoteWhatCameBack(const Facts& facts);
	struct Holder {
		const char* name;
		double      kept_after; // seconds from the Close until they are kept for it
	};
	std::optional<Holder> WhatHoldsTheGuides(); // closed, they cannot go for this; nothing: they can
	void                  WaitForTheGuides(const Holder& by);
	void                  UseGuidesAgain(const Plan& plan);
	void                  FreeWhatIsAside();
	[[nodiscard]] bool    AsideCanGo() const { return aside_ && !images_.sets.AsideLost(); } // some time
	void               Revoke();     // under the lock, as the next two
	void               StartAnew();  // for the same choice
	[[nodiscard]] bool TooSmallNow() const; // the frames shown are larger than those that the last start asked for
	void               Wake();
	void               Run();

	const Hooks                   hooks_;
	RoleImages&                   images_;
	const bool                    guard_;
	std::vector<Gpu::LateBuffer*> others_;
	Errands                       errands_ {[this] { Wake(); }};

	mutable std::mutex mutex_; // for the next group
	Machine            machine_;
	Choice             choice_;
	uint32_t           asked_ = 0, grants_ = 0; // choices and grants so far
	uint32_t           lates_ = 0, late_asked_ = 0; // generators that were only late; what was asked_ of the last one
	bool               uses_guides_ = false; // the present grant's
	Size               asked_for_;           // the last start's Need::output
	std::string        trouble_;             // Trouble()
	std::string        own_;                 // the generator's own trouble, not told yet
	int                own_looks_ = 0;       // since it came
	struct InTheWay { // of the frames there are
		int  began = 0;     // the how-manieth; 0: it is not
		bool told  = false; // since the last look
		int  looks = 0, quiet = 0; // since it came; since it was told last
	};
	std::array<InTheWay, 3> in_the_way_;     // for each Unfit
	int                ways_      = 0;
	std::optional<Unfit> telling_;           // what the player reads of them
	bool               refused_   = false;  // the frames there are, for their format, by the generator that is chosen

	std::atomic<uint64_t> grant_ {0};              // packed; 0: none
	std::atomic<uint64_t> output_ {0};             // of the newest frame that could have guides
	std::atomic<uint64_t> shown_ {0};              // the size of the frames that the presenter shows
	std::atomic<uint64_t> flips_ {0};
	std::atomic<long>     generator_mib_ {0}, guides_mib_ {0}; // what the last ones were asked for
	std::atomic<bool>     guides_wanted_ {false}, worked_ {false};
	std::atomic<bool>     made_ {false};           // a picture, under the present grant
	std::atomic<bool>     measuring_ {false};      // a calibration has the guide buffer
	std::atomic<bool>     measure_waits_ {false};  // it wants one, and there was no room
	std::atomic<bool>     held_ {false};           // the presenter's generator
	std::atomic<bool>     held_reads_ {false};     // it has the guide buffer imported
	std::atomic<bool>     leaving_ {false};        // the buffers are closed and not gone
	std::atomic<bool>     kept_ {false};           // ... and are not waited for any more (memory/keptForGpu.h)

	// The thread's own.
	Memory::PauseRule rule_;
	BroughtBack       brought_back_;
	Memory::ReturnRule late_ {Memory::ReturnRule::kFrameGen}; // when one that was late may come back: time alone, whatever memory there is
	Choice            late_choice_;          // whose runs it counts
	uint32_t          lates_seen_   = 0;     // of lates_
	bool              late_waits_   = false; // ... the last one's time is not over
	bool              after_late_   = false; // ... and none has started since
	double            looked_       = -1;
	double            other_until_  = 0;     // it waited for something else than memory until then
	bool              to_measure_   = false; // Facts::measuring at the last look
	double            measure_next_ = 0;     // not asked for a calibration's memory before
	uint64_t          flips_from_   = 0;
	double            closed_at_    = 0;
	bool              told_stays_   = false;
	struct Aside { // the guide buffer, and the others with it, that were kept and did not suit a later start
		std::vector<Gpu::OwnedBuffer> buffers;
		uint64_t                      flips_from = 0; // when nobody wrote commands with them any more
	};
	std::optional<Aside> aside_;
	double            refused_at_   = 0; // the last log line of a refusal

	std::once_flag          started_;
	std::mutex              wake_mutex_;
	std::condition_variable wake_added_;
	bool                    woken_ = false;
};

} // namespace Picture::FrameGen
