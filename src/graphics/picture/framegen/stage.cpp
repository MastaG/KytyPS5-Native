#include "graphics/picture/framegen/stage.h"

#if defined(__linux__)
#include <algorithm>
#include <iterator>
#include <limits>
#include <thread>

#include "graphics/picture/base/base.h"
#include "graphics/picture/memory/keptForGpu.h"
#include "graphics/picture/memory/order.h"
#include "graphics/picture/memory/returnRule.h"

namespace Picture::FrameGen {
namespace {
using Phase = Gpu::LateBuffer::Phase;

// Never 0 for a maker: that is "none".
static_assert(std::size(kGenerators) <= 4); // (its two bits)
uint64_t Pack(const Grant& g) {
	return static_cast<uint64_t>(g.number) << 32u | static_cast<uint64_t>(g.choice.variant & 0x1fffffffu) << 3u | (g.choice.dynamic ? 4u : 0u) |
	       static_cast<uint64_t>(g.choice.maker);
}
Grant Unpack(uint64_t v) {
	return {{static_cast<Maker>(v & 3u), (v & 4u) != 0, static_cast<uint32_t>(v >> 3u) & 0x1fffffffu}, static_cast<uint32_t>(v >> 32u)};
}
uint64_t PackSize(Size s) {
	return static_cast<uint64_t>(s.w) << 32u | s.h;
}
Size UnpackSize(uint64_t v) {
	return {static_cast<uint32_t>(v >> 32u), static_cast<uint32_t>(v)};
}
bool IsThere(Phase p) {
	return p != Phase::None && p != Phase::Failed;
}
constexpr const char* kNoStart = "it could not start"; // the player's words, as the FSR 3 generator's own (fsr3/report.cpp)
constexpr const char* kNotThisSize = "it could not be started for this picture size"; // (why it did not is not known here: the program's own words are in the log)

long MiB(uint64_t bytes) {
	return static_cast<long>((bytes + kMiB - 1) / kMiB);
}
Why ReasonOf(Memory::Room room) {
	return room == Memory::Room::Fits ? Why::None : room == Memory::Room::GpuFull ? Why::GpuWindow : Why::Memory;
}
Why ReasonOf(Memory::PauseRule::Wait wait) {
	switch (wait) {
		case Memory::PauseRule::Wait::None: break;
		case Memory::PauseRule::Wait::Memory: return Why::Memory;
		case Memory::PauseRule::Wait::GpuWindow: return Why::GpuWindow;
		case Memory::PauseRule::Wait::Pressure: return Why::Pressure;
		case Memory::PauseRule::Wait::Settling: return Why::Settling;
	}
	return Why::None;
}
} // namespace

// ---- Any thread ----

Machine Stage::Now() const {
	std::lock_guard lock(mutex_);
	return machine_;
}
std::string Stage::Trouble() const {
	std::lock_guard lock(mutex_);
	return trouble_;
}
bool Stage::Holds() const {
	return MayRun(Now().state) || GeneratorIsThere() || (!kept_.load() && (leaving_.load() || IsThere(images_.State())));
}
long Stage::HeldMiB() const {
	return (GeneratorIsThere() && made_.load() ? generator_mib_.load() : 0) + (IsThere(images_.State()) && !kept_.load() ? guides_mib_.load() : 0);
}

long Stage::CostMiB(const Choice& choice) const {
	return choice.maker == Maker::None ? 0 : NeedOf(hooks_.plan(choice, UnpackSize(output_.load())), false).All();
}

void Stage::Revoke() {
	grant_.store(0, std::memory_order_release);
	guides_wanted_.store(measuring_.load());
}

void Stage::StartAnew() {
	asked_++;
	machine_ = Step(machine_, Event::Chosen);
	NoTrouble();
	refused_ = false;
	Revoke();
}
bool Stage::TooSmallNow() const {
	const Size shown = UnpackSize(shown_.load());
	return shown.w > asked_for_.w || shown.h > asked_for_.h;
}

void Stage::Choose(const Choice& choice) {
	const bool on = choice.maker != Maker::None;
	{
		std::lock_guard lock(mutex_);
		if (choice == choice_ && (MayRun(machine_.state) || !on)) return;
		choice_ = choice;
		asked_++;
		machine_ = Step(machine_, on ? Event::Chosen : Event::Off);
		NoTrouble();
		refused_ = false;
		Revoke();
	}
	hooks_.changed();
	Wake();
}

// ---- PRESENT ----

Grant Stage::Allowed(const Choice& chosen) {
	// (chosen at the start, before anybody called Choose, or a MAKO FG variant that was changed)
	bool other = false;
	{
		std::lock_guard lock(mutex_);
		other = chosen != choice_;
	}
	if (other) Choose(chosen);
	Grant grant = Unpack(grant_.load(std::memory_order_acquire));
	if (grant.number != 0) grant.errands = &errands_;
	return grant;
}

bool Stage::Hold(const Grant& grant) {
	std::lock_guard lock(mutex_); // (a TakeBack is before this, or sees that it is held)
	if (grant.choice.maker == Maker::None || grant_.load() != Pack(grant)) return false;
	held_reads_.store(uses_guides_);
	held_.store(true);
	return true;
}
void Stage::LetGo() {
	held_reads_.store(false);
	if (held_.exchange(false)) Wake();
}

void Stage::Worked() {
	made_.store(true, std::memory_order_relaxed);
	worked_.store(true, std::memory_order_relaxed);
}
void Stage::Works() {
	std::lock_guard lock(mutex_);
	if (MayRun(machine_.state)) NoTrouble();
}
void Stage::Broke(const char* why) {
	std::lock_guard lock(mutex_);
	if (!MayRun(machine_.state) || own_ == why) return; // (some say it at every frame)
	own_       = why;
	own_looks_ = 0;
	worked_.store(false);
}
void Stage::Unusable(Unfit what) {
	if (what == Unfit::Format && !made_.load()) return NotThisFormat();
	std::lock_guard lock(mutex_);
	if (!MayRun(machine_.state)) return;
	auto& way = in_the_way_[static_cast<size_t>(what)];
	way.told  = true;
	if (way.began != 0) return;
	way.began = ++ways_;
	worked_.store(false);
}
void Stage::NotThisFormat() {
	Seen seen;
	{
		std::lock_guard lock(mutex_);
		if (!MayRun(machine_.state)) return;
		refused_   = true;
		seen.asked = asked_;
	}
	(void)Tell(seen, Event::TakeBack, Why::Format, nullptr, 0);
}
void Stage::NoTrouble() {
	trouble_.clear();
	own_.clear();
	in_the_way_ = {};
	telling_.reset();
}
void Stage::Lost(const Grant& grant, Ended how) {
	const bool late = how == Ended::Late, refused = how == Ended::Refused;
	Seen       seen;
	{
		std::lock_guard lock(mutex_);
		if (grant_.load() != Pack(grant)) return; // (that one is over already, by another choice or a pause)
		seen.asked = asked_;
		NoTrouble(); // (a look before Tell would put its words there, or, for a picture since the last one, take these away)
		worked_.store(false);
		if (late) {
			lates_++;
			late_asked_ = asked_;
		} else {
			trouble_ = refused ? kNotThisSize : made_.load() ? "it stopped by itself" : kNoStart;
		}
	}
	(void)Tell(seen, late ? Event::TakeBack : Event::Broke, late ? Why::Late : refused ? Why::Frames : Why::None, nullptr, 0);
}
void Stage::FramesAre(Size size) {
	shown_.store(PackSize(size));
	{
		std::lock_guard lock(mutex_);
		if (machine_.state != State::Failed && !refused_ && !(MayRun(machine_.state) && TooSmallNow())) return;
		StartAnew();
	}
	hooks_.changed();
	Wake();
}

// ---- RECORD ----

Gpu::LateBuffer::Use Stage::GuidesFor(Size output) {
	const uint64_t packed = PackSize(output);
	if (output_.load(std::memory_order_relaxed) != packed && output_.exchange(packed) == 0) Wake();
	return guides_wanted_.load(std::memory_order_acquire) ? images_.Enter() : Gpu::LateBuffer::Use {};
}

// ---- The stage's thread ----

void Stage::Wake() {
	if (!hooks_.own_thread) return;
	std::call_once(started_, [this] { std::thread([this] { Run(); }).detach(); });
	{
		std::lock_guard lock(wake_mutex_);
		woken_ = true;
	}
	wake_added_.notify_one();
}

void Stage::Run() {
	for (;;) {
		Turn();
		const State state  = Now().state;
		const bool  soon   = (leaving_.load() && !kept_.load()) || !errands_.Empty() || (Asks(state) && held_.load()); // (what it waits for takes a few flips)
		const bool  idle   = !MayRun(state) && !Asks(state) && !to_measure_ && !leaving_.load() && !AsideCanGo() && errands_.Empty();
		const auto  is_due = [this] { return woken_; };
		std::unique_lock lock(wake_mutex_);
		if (idle) {
			wake_added_.wait(lock, is_due);
		} else {
			wake_added_.wait_for(lock, std::chrono::milliseconds(soon ? 20 : 250), is_due);
		}
		woken_ = false;
	}
}

void Stage::Turn() {
	errands_.Turn();
	FreeWhatIsAside(); // (first: a start may ask for its memory)
	const Facts facts = hooks_.facts();
	const Seen  seen  = Look();
	NoteWhatCameBack(facts); // (before another one starts)
	if (MayRun(seen.machine.state)) {
		Watch(facts, seen);
	} else if (Asks(seen.machine.state)) {
		Ask(facts, seen);
	}
	Measure(facts);
	if (!KeepsGuides(facts)) GiveGuidesBack();
	NoteWhatCameBack(facts);
}

Stage::Seen Stage::Look() const {
	std::lock_guard lock(mutex_);
	return {machine_, choice_, asked_, uses_guides_, refused_, lates_, late_asked_};
}
bool Stage::RuleIsDue() {
	const double now = MonoSec();
	if (looked_ >= 0 && now - looked_ < kLookSec) return false;
	looked_ = now;
	return true;
}

// `seen` is what the answer is about: after another choice it is about nothing. True: said.
bool Stage::Tell(const Seen& seen, Event event, Why why, const Memory::SystemMemory* now, long need) {
	Machine after;
	bool    again = false; // refused as before, for another lack
	{
		std::lock_guard lock(mutex_);
		if (asked_ != seen.asked) return false;
		after = Step(machine_, event, why);
		if (after == machine_) return true;
		again    = event == Event::Refuse && after.state == machine_.state && OfMemory(machine_.why);
		machine_ = after;
		if (event == Event::Grant) NoTrouble(); // (the last run's)
		if (!MayRun(after.state)) Revoke();
	}
	if (!again || MonoSec() - refused_at_ >= kRefusedSec) {
		if (event == Event::Refuse) refused_at_ = MonoSec();
		const Memory::SystemMemory m = now != nullptr ? *now : Memory::SystemMemory {};
		LogJson("{\"event\":\"framegen\",\"state\":\"%s\",\"paused\":%d,\"why\":\"%s\",\"need_mib\":%ld,\"available_mib\":%ld,\"swappable_mib\":%ld,"
		        "\"stall\":%.1f,\"gtt_mib\":%ld,\"gpu_limit_mib\":%ld}",
		        Name(after.state), MayRun(after.state) ? 0 : 1, Name(after.why), need, m.available, m.swappable, m.stall, m.gpu, m.gpu_limit);
	}
	hooks_.changed();
	return true;
}

// The last generator of this choice was only late, and its while is not over. Told what is in the way meanwhile, if it is nothing else.
bool Stage::WaitsForLate(const Seen& seen) {
	if (!late_waits_) return false;
	late_waits_ = seen.late_asked == seen.asked && late_.StillWaits(Memory::SystemMemory {}, 0) != Memory::ReturnRule::Wait::None;
	if (late_waits_) (void)Tell(seen, Event::Hold, Why::Late, nullptr, 0);
	return late_waits_;
}

// It wants to run. No memory is taken before the last line.
void Stage::Ask(const Facts& facts, const Seen& seen) {
	if (std::exchange(lates_seen_, seen.lates) != seen.lates) {
		late_.Lost();
		late_waits_ = after_late_ = true;
	}
	const auto hold = [&](Why why) {
		rule_.NotYet();
		other_until_ = MonoSec();
		(void)Tell(seen, Event::Hold, why, nullptr, 0);
	};
	if (seen.refused) return hold(Why::Format);
	const Size output = UnpackSize(output_.load());
	const Plan plan   = hooks_.plan(seen.choice, output);
	if (plan.guides && facts.unusable) return hold(Why::Unusable);
	if (!Memory::MayTake(Memory::Stage::FrameGen, {.upscaler_ahead = facts.upscaler_ahead, .upscaler_soon = facts.upscaler_soon})) return hold(Why::Upscaler);
	// (A generator may read the motion that is being measured; and a buffer that is made for the calibration alone lacks what MAKO FG would miss)
	const bool other_guides = plan.guides && IsThere(images_.State()) && !Suits(plan); // a buffer made for something else
	if (facts.measuring && (Of(seen.choice.maker).own_motion || other_guides)) {
		if (measure_waits_.load()) return hold(Why::Memory);
		if (measuring_.load()) return hold(Why::Measuring);
		return; // (its own question comes first, in this look or with the game's first frame)
	}
	// What the last run held is not back yet. (A buffer that does not go is used again if it suits: a set of it was lost, or this game's flips do
	// not come from the GPU, and nothing says when it is done. If it does not suit, it has to go, or to be kept.)
	if (GeneratorIsThere() || (leaving_.load() && MonoSec() - closed_at_ < kLeavingSec)) return;
	if (other_guides && !kept_.load()) { // (this look closes it: KeepsGuides)
		if (leaving_.load()) hold(Why::LastRun);
		return;
	}
	if (other_guides && aside_) return hold(Why::Stuck); // (this one would be the kMostKept-th)
	if (plan.guides && output == Size {}) { // (no frame of the game could use them yet: what was told before is over)
		if (seen.machine.why != Why::None) hold(Why::Frame);
		return;
	}

	const bool first = seen.machine == Machine {State::Waiting};
	const bool late  = late_waits_;
	if ((guard_ || late) && !first && !RuleIsDue()) return;
	if (WaitsForLate(seen)) return;
	if (plan.generator.program && errands_.HasLeft()) return hold(Why::LastRun); // (it has that memory, and a second one that hangs would have as much)
	after_late_ &= seen.choice == late_choice_ && plan.generator.program; // (chosen again meanwhile it is no larger than it was; of others no end was measured)
	Need need = NeedOf(plan, after_late_);
	if (IsThere(images_.State()) && Suits(plan)) need.guides = 0; // (it is there)
	const auto now = hooks_.memory();
	if (const Why why = WhyNot(first || late || after_late_, now, need.All()); why != Why::None) {
		// (what it waited for is over but for the last seconds: no other reason for the player to read)
		const bool nearly = (why == Why::Settling || why == Why::Pressure) && MonoSec() - other_until_ < kNearlySec;
		if (nearly && !OfMemory(seen.machine.why)) return;
		(void)Tell(seen, Event::Refuse, why, &now, need.All());
		return;
	}
	Start(seen, plan, now, need);
}

Stage::Need Stage::NeedOf(const Plan& plan, bool again) const {
	GeneratorAsk generator = plan.generator;
	generator.again        = again;
	long         guides    = 0;
	if (const Size shown = UnpackSize(shown_.load()); shown != Size {}) generator.output = shown;
	if (plan.guides) {
		const auto layout = LayOutGuides(*plan.guides);
		generator.guides  = layout.plane;
		guides            = MiB(layout.total);
	}
	return {.generator = MiB(GeneratorBytes(generator) + plan.more), .guides = guides, .output = generator.output};
}

// `first`: it has not waited for memory yet, or not for that alone.
Why Stage::WhyNot(bool first, const Memory::SystemMemory& now, long need) {
	if (!guard_) return Why::None;
	if (first) return ReasonOf(Memory::Judge(now, need, 0));
	return ReasonOf(rule_.StillWaits(now, need));
}

void Stage::Start(const Seen& seen, const Plan& plan, const Memory::SystemMemory& now, const Need& need) {
	if (std::exchange(late_choice_, seen.choice) != seen.choice) late_ = Memory::ReturnRule(Memory::ReturnRule::kFrameGen);
	generator_mib_.store(need.generator);
	if (need.guides != 0) guides_mib_.store(need.guides);
	{
		std::lock_guard lock(mutex_);
		asked_for_ = need.output;
	}
	if (!Tell(seen, Event::Grant, Why::None, &now, need.All())) return;
	// From here on it Holds, and an upscaler that starts waits for it. One that asked just before has not seen that, and takes the same memory.
	if (!Memory::MayTake(Memory::Stage::FrameGen, {.upscaler_ahead = hooks_.facts().upscaler_ahead})) {
		(void)Tell(seen, Event::TakeBack, Why::Upscaler, nullptr, 0);
		return;
	}
	if (plan.guides && images_.State() == Phase::Leaving) UseGuidesAgain(plan);
	if (plan.guides && !(hooks_.before_guides() && images_.Make(*plan.guides))) {
		{
			std::lock_guard lock(mutex_);
			if (asked_ == seen.asked) trouble_ = kNoStart;
		}
		(void)Tell(seen, Event::Broke, Why::None, nullptr, 0);
		return;
	}
	after_late_ = false;
	rule_.Starts();
	std::lock_guard lock(mutex_);
	if (asked_ != seen.asked) return; // (another choice meanwhile: KeepsGuides looks at the buffer)
	if (TooSmallNow()) return StartAnew(); // (they grew while it was asked)
	worked_.store(false); // (the last generator is gone, but its last picture came after the Revoke)
	made_.store(false);
	uses_guides_ = plan.guides.has_value();
	guides_wanted_.store(uses_guides_ || measuring_.load(), std::memory_order_release);
	grant_.store(Pack({choice_, ++grants_}), std::memory_order_release);
}

void Stage::Watch(const Facts& facts, const Seen& seen) {
	if (Memory::FrameGenGivesWay({.upscaler_takes = facts.upscaler_takes})) {
		(void)Tell(seen, Event::TakeBack, Why::Upscaler, nullptr, 0);
		return;
	}
	if (!RuleIsDue()) return;
	if (made_.load()) late_.Runs(); // (a start that takes minutes is no run)
	if (guard_) {
		const auto now = hooks_.memory();
		if (held_.load() && made_.load()) brought_back_.Runs({seen.choice, asked_for_, generator_mib_.load(), seen.uses_guides ? guides_mib_.load() : 0}, now);
		if (rule_.MustPause(now)) {
			(void)Tell(seen, Event::TakeBack, Why::Memory, &now, 0);
			return;
		}
	}
	std::optional<Came> came;
	bool                other = false; // words, and nothing else: the state is the same
	{
		std::lock_guard   lock(mutex_);
		const std::string before = trouble_;
		came                     = WhatCameOfIt();
		other                    = came && trouble_ != before && Step(machine_, came->event, came->why) == machine_;
	}
	if (came) (void)Tell(seen, came->event, came->why, nullptr, 0);
	if (other) hooks_.changed();
}
// All that is in the way counts for itself, while another one is told too: of two, the player reads the one that began first, and then the other.
std::optional<Stage::Came> Stage::WhatCameOfIt() {
	if (worked_.exchange(false)) {
		NoTrouble();
		return Came {Event::Worked};
	}
	if (!own_.empty() && ++own_looks_ >= kTroubleLooks) {
		trouble_ = own_;
		return Came {Event::Broke};
	}
	std::optional<Unfit> first;
	const auto           way_of = [this](Unfit what) -> InTheWay& { return in_the_way_[static_cast<size_t>(what)]; };
	for (const Unfit what: {Unfit::Format, Unfit::Guides, Unfit::TooSlow}) {
		auto& way = way_of(what);
		if (way.began == 0) continue;
		way.quiet = std::exchange(way.told, false) ? 0 : way.quiet + 1;
		if (way.quiet >= kTroubleLooks) { // (a menu, or a load: what is missing there is not said by the generator)
			way = {};
			continue;
		}
		way.looks++;
		if (what != Unfit::TooSlow && !made_.load() && way.looks >= kNoPictureLooks) {
			trouble_ = Words(what);
			return Came {Event::Broke, Why::Frames};
		}
		if (way.looks >= kTroubleLooks && (!first || way.began < way_of(*first).began)) first = what;
	}
	if (!telling_ || way_of(*telling_).began == 0) telling_ = first;
	if (!telling_) return machine_.why != Why::None ? std::optional(Came {Event::Idle}) : std::nullopt;
	trouble_ = Words(*telling_);
	return Came {Event::Idle, *telling_ == Unfit::TooSlow ? Why::TooSlow : Why::Frames};
}

// The guides of a calibration, which reads them itself: without them it never ends, and no upscaler starts before it has.
void Stage::Measure(const Facts& facts) {
	to_measure_ = facts.measuring;
	if (!facts.measuring || IsThere(images_.State())) {
		measure_waits_.store(false);
	} else if (const Size output = UnpackSize(output_.load()); output != Size {} && MonoSec() >= measure_next_) {
		MakeToMeasure(output);
	}
	const bool      has = facts.measuring && IsThere(images_.State());
	std::lock_guard lock(mutex_);
	measuring_.store(has);
	guides_wanted_.store(has || (MayRun(machine_.state) && uses_guides_), std::memory_order_release);
}

// The same question as frame generation's, for the buffer alone, and asked until there is one.
void Stage::MakeToMeasure(Size output) {
	const Plan plan = hooks_.plan({}, output);
	const long need = MiB(LayOutGuides(*plan.guides).total);
	guides_mib_.store(need);
	const auto now  = hooks_.memory();
	const auto room = guard_ ? Memory::Judge(now, need, 0) : Memory::Room::Fits;
	const bool fits = room == Memory::Room::Fits, made = fits && hooks_.before_guides() && images_.Make(*plan.guides);
	measure_next_   = MonoSec() + (fits ? kAgainSec : kLookSec);
	if (measure_waits_.exchange(!made) || made) return; // (said once)
	LogJson("{\"event\":\"taa_calibration\",\"waits\":\"%s\",\"need_mib\":%ld,\"available_mib\":%ld,\"swappable_mib\":%ld}",
	        fits ? "allocation" : Memory::Name(room), need, now.available, now.swappable);
}

// Whether the buffer that is there is the one this plan would make.
bool Stage::Suits(const Plan& plan) const {
	return plan.guides && LayOutGuides(*plan.guides) == images_.Layout();
}
// Another choice keeps a buffer that suits it too: its question then leaves that out, and the game's next frames have guides at once.
bool Stage::KeepsGuides(const Facts& facts) const {
	if (facts.measuring) return true;
	const Seen seen = Look();
	if (MayRun(seen.machine.state)) return seen.uses_guides;
	return seen.machine == Machine {State::Waiting} && images_.Ready() && Suits(hooks_.plan(seen.choice, UnpackSize(output_.load())));
}

std::optional<Stage::Holder> Stage::WhatHoldsTheGuides() {
	constexpr double kNever = std::numeric_limits<double>::infinity(); // (Kyty's own threads: they come to an end)
	const uint64_t   flips  = flips_.load(std::memory_order_relaxed);
	if (images_.Entered() || std::any_of(others_.begin(), others_.end(), [](const Gpu::LateBuffer* b) { return !b->Unused(); })) {
		flips_from_ = flips;
		return Holder {"commands are being written", kNever};
	}
	if (held_reads_.load()) return Holder {"the generator", kNever}; // (its import would keep the memory)
	if (!images_.Unused()) return images_.sets.HasLost() ? Holder {"a lost end mark", kLeavingSec} : Holder {"a set in use", Memory::kMarkSec};
	if (flips - flips_from_ < kFlips) return Holder {"flips", Memory::kMarkSec}; // (they say that the GPU has passed what no set stands for)
	return std::nullopt;
}

void Stage::WaitForTheGuides(const Holder& by) {
	const double since = MonoSec() - closed_at_;
	if (!told_stays_ && since >= kLeavingSec) {
		told_stays_ = true;
		LogJson("{\"event\":\"framegen_guides\",\"given_back\":0,\"held_by\":\"%s\",\"sets\":[%s]}", by.name, images_.sets.Describe().c_str());
	}
	if (kept_.load() || since < by.kept_after) return;
	uint64_t bytes = images_.Buffer().Size();
	for (const auto* b: others_) bytes += b->State() == Phase::Leaving ? b->Buffer().Size() : 0;
	Memory::LogKept("frame generation's guide buffer", by.name, bytes, aside_ ? 2 : 1);
	kept_.store(true);
}

// A start finds a buffer that has not gone. One that does not suit it has been kept, and goes when it can after all.
static_assert(Memory::kMostKept == 2); // (so at most one is aside while there is another: GuideSets::SetAside, aside_)
void Stage::UseGuidesAgain(const Plan& plan) {
	if (Suits(plan)) {
		images_.Reopen();
		for (auto* b: others_) b->Reopen();
	} else {
		aside_.emplace(Aside {.buffers = {}, .flips_from = flips_from_});
		aside_->buffers.push_back(images_.SetAside());
		for (auto* b: others_) aside_->buffers.push_back(b->SetAside());
	}
	leaving_.store(false);
	kept_.store(false);
}

// What was in its way has ended after all: its flips have come, as after a long load, and with them or later the marks of its sets.
void Stage::FreeWhatIsAside() {
	if (!aside_ || flips_.load(std::memory_order_relaxed) - aside_->flips_from < kFlips || !images_.sets.AsideIdle()) return;
	uint64_t bytes = 0;
	for (auto& b: aside_->buffers) {
		bytes += b.Size();
		b.Free();
	}
	aside_.reset();
	images_.sets.ForgetAside();
	LogJson("{\"event\":\"framegen_guides\",\"given_back\":1,\"of\":\"one that was kept\",\"mib\":%llu}", static_cast<unsigned long long>((bytes + kMiB - 1) / kMiB));
}

void Stage::GiveGuidesBack() {
	const auto there = [](const Gpu::LateBuffer* b) { return IsThere(b->State()); };
	images_.Close(); // (one that failed may be tried again)
	for (auto* b: others_) b->Close();
	if (!IsThere(images_.State()) && std::none_of(others_.begin(), others_.end(), there)) {
		leaving_.store(false);
		kept_.store(false);
		return;
	}
	if (!leaving_.exchange(true)) {
		flips_from_ = flips_.load(std::memory_order_relaxed);
		closed_at_  = MonoSec();
		told_stays_ = false;
	}
	if (const auto by = WhatHoldsTheGuides()) return WaitForTheGuides(*by);
	const long before = Memory::AvailableMiB();
	images_.Free();
	for (auto* b: others_) b->Free();
	kept_.store(false); // (its mark has come after all)
	leaving_.store(std::any_of(others_.begin(), others_.end(), there)); // (one can still be in the making)
	LogJson("{\"event\":\"framegen_guides\",\"given_back\":1,\"ms\":%.0f,\"available_mib_before\":%ld,\"available_mib_after\":%ld}",
	        (MonoSec() - closed_at_) * 1e3, before, Memory::AvailableMiB());
}

void Stage::NoteWhatCameBack(const Facts& facts) {
	if (!brought_back_.Open() || MayRun(Now().state) || GeneratorIsThere()) return;
	const bool there = IsThere(images_.State());
	if (there && !kept_.load() && !KeepsGuides(facts)) return; // (it goes yet)
	brought_back_.Ended(!there, hooks_.memory());
}

} // namespace Picture::FrameGen
#endif
