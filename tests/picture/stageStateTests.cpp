// What frame generation is doing (stageState.h): every event in every state, and what the player is told of each.
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/framegen/stageState.h"
#include "picture/check.h"

#include <string>

using namespace Picture::FrameGen;
using S = State;
using W = Why;

namespace {
constexpr S kStates[] = {S::Off, S::Waiting, S::Refused, S::Starting, S::Running, S::Paused, S::Failed};
struct Row {
	Event event;
	S     to[7]; // from each of kStates
};
// The table. An event that says nothing in a state leaves it.
constexpr Row kTable[] = {
    //                 Off         Waiting      Refused      Starting     Running      Paused       Failed
    {Event::Chosen,   {S::Waiting, S::Waiting,  S::Waiting,  S::Waiting,  S::Waiting,  S::Waiting,  S::Waiting}},
    {Event::Off,      {S::Off,     S::Off,      S::Off,      S::Off,      S::Off,      S::Off,      S::Off}},
    {Event::Hold,     {S::Off,     S::Waiting,  S::Waiting,  S::Starting, S::Running,  S::Paused,   S::Failed}},
    {Event::Refuse,   {S::Off,     S::Refused,  S::Refused,  S::Starting, S::Running,  S::Paused,   S::Failed}},
    {Event::Grant,    {S::Off,     S::Starting, S::Starting, S::Starting, S::Running,  S::Starting, S::Failed}},
    {Event::Worked,   {S::Off,     S::Waiting,  S::Refused,  S::Running,  S::Running,  S::Paused,   S::Failed}},
    {Event::TakeBack, {S::Off,     S::Waiting,  S::Refused,  S::Paused,   S::Paused,   S::Paused,   S::Failed}},
    {Event::Broke,    {S::Off,     S::Waiting,  S::Refused,  S::Failed,   S::Failed,   S::Paused,   S::Failed}},
    {Event::Idle,     {S::Off,     S::Waiting,  S::Refused,  S::Starting, S::Running,  S::Paused,   S::Failed}},
};
} // namespace

PICTURE_TEST(StageStates) {
	static_assert(std::size(kTable) == static_cast<size_t>(Event::Idle) + 1);
	for (const Row& row: kTable) {
		for (size_t i = 0; i < std::size(kStates); i++) {
			const Machine before {kStates[i], Asks(kStates[i]) ? W::Pressure : W::None};
			const Machine after = Step(before, row.event, W::Memory);
			CHECK(after.state == row.to[i]);
			// It has a reason only while it waits, or may run and has nothing to do, or failed for the game's frames: the event's, or the one it had when the event says nothing here.
			const bool asked = row.event == Event::Hold || row.event == Event::Refuse;
			if (!Asks(after.state)) {
				CHECK(after.why == ((row.event == Event::Idle || row.event == Event::Broke) && MayRun(before.state) ? W::Memory : W::None));
			} else if (row.event == Event::Chosen) {
				CHECK(after.why == W::None);
			} else {
				CHECK(after.why == (asked || (row.event == Event::TakeBack && MayRun(before.state)) ? W::Memory : W::Pressure));
			}
		}
	}
}

PICTURE_TEST(StageStatesHoldMemoryOnlyWithAGrant) { // from anywhere, by any events: it may run only after a Grant that nothing has ended
	bool granted = false;
	Machine m;
	unsigned random = 1;
	for (int i = 0; i < 20000; i++) {
		random        = random * 1103515245u + 12345u;
		const auto e  = static_cast<Event>((random >> 16u) % std::size(kTable));
		const bool may_ask = Asks(m.state);
		m = Step(m, e, W::Memory);
		if (e == Event::Grant && may_ask) granted = true;
		if (e == Event::Chosen || e == Event::Off || e == Event::TakeBack || e == Event::Broke) granted = false;
		CHECK(MayRun(m.state) == granted && !(MayRun(m.state) && Asks(m.state)));
	}
}

PICTURE_TEST(StageStatesAsThePlayerReadsThem) {
	using Picture::Control::FrameGenShortfalls;
	using Picture::Control::FrameGenWaitsFor;
	using Picture::Control::Because;
	using Picture::Control::FallbackState;
	const auto rows = [](Machine m) { return FrameGenShortfalls(m, "FSR 3.1.6 FG (2x)", Picture::FrameGen::Trouble::Stopped); };
	const auto paused = [](const auto& row, Because why) { return row && row->state == FallbackState::Paused && row->runs.name.empty() && row->runs.value.empty() && row->why.code == why; };
	for (const S s: {S::Off, S::Starting, S::Running, S::Waiting}) CHECK(!rows({s}).failed && !rows({s}).waits); // as asked, or not for long
	CHECK(rows({S::Failed}).failed && !rows({S::Failed}).failed->keeps); // (the menu sets the row back to Off)
	CHECK(rows({S::Failed, W::Frames}).failed && rows({S::Failed, W::Frames}).failed->keeps); // the game's frames were in its way: the player's choice stays
	for (const S s: {S::Starting, S::Running}) {
		const auto idle = rows({s, W::Frames});
		CHECK(!idle.failed && paused(idle.waits, Because::Stopped)); // (the generator's own trouble)
	}
	const auto news = [](const auto& row) { return row && Picture::Control::PauseIsNews(AsFallback("framegen_pause", *row)); };
	const auto format = rows({S::Paused, W::Format}); // no failure, which would open the dialog and set the row back: the row's word, the line below it and one message
	CHECK(!format.failed && news(format.waits) && paused(format.waits, Because::PictureFormat));
	for (const S s: {S::Starting, S::Running}) CHECK(!rows({s, W::TooSlow}).failed && news(rows({s, W::TooSlow}).waits)); // (the same)
	CHECK(Step({S::Running, W::Frames}, Event::Worked) == Machine {S::Running} && Step({S::Running, W::Frames}, Event::Idle) == Machine {S::Running});
	const auto failed = rows({S::Failed});
	CHECK(failed.failed && failed.failed->runs.value == "off" && failed.failed->why.code == Because::Stopped && failed.failed->state == FallbackState::Off && !failed.waits);
	for (const S s: {S::Waiting, S::Refused, S::Paused}) {
		const auto upscaler = rows({s, W::Upscaler}), memory = rows({s, W::Memory});
		CHECK(!upscaler.failed && paused(upscaler.waits, Because::UpscalerFirst));
		CHECK(paused(memory.waits, Because::Memory));
		for (const W w: {W::GpuWindow, W::Pressure, W::Settling}) CHECK(FrameGenWaitsFor({s, w}) == Because::Memory); // one reason, so one message
		const auto late = rows({s, W::Late});
		CHECK(!late.failed && paused(late.waits, Because::NoAnswer));
		// (the menu writes over the player's choice only for one that lasts)
		CHECK(!Picture::Control::FallbackLasting(AsFallback("framegen_pause", *late.waits)));
		CHECK(FrameGenWaitsFor({s, W::Measuring}) == Because::Learning);
		CHECK(FrameGenWaitsFor({s, W::Unusable}) == Because::SceneUnusable);
	}
}
