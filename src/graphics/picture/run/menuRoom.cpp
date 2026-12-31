#include "graphics/picture/run/menuRoom.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <thread>

#include "graphics/picture/base/base.h"
#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"

namespace Picture::Run {

Control::MemBudget MenuRoom::Now(const Control::ImageSettings* staged) {
	using Kind = RenderResolution::Kind;
	auto with  = choices_.Now(); // one of Kyty's, whichever: the sizes are the same for all of them
	if (with.upscaler == Control::UpscalerKind::Game) with.upscaler = Control::UpscalerKind::Fsr3;
	Control::MemBudget m {.now = choices_.SizesWith(with), .render_counts = choices_.RowSizesUpscaler(), .fit = upscaler_.Fits()};
	int between = 0; // the lines staged, which can lie between two levels
	if (staged != nullptr && m.render_counts) { // (a Scale of a table waits for the mode's best size: until then all stays)
		if (title_.Profile().render_sizes) {
			if (staged->render.kind != Kind::Scale) with.level = Control::WithRow(with, staged->render, choices_.Facts()).level;
		} else if (staged->render_h > 0) {
			with.level = RenderResolution::LevelForHeight(staged->render_h); // (the next step below it: the output comes to the same)
			between    = staged->render_h;
		}
	}
	m.staged = choices_.SizesWith(with);
	if (between > 0) m.staged.render_h = between;
	if (title_.PssrSession() && m.staged.output_h > with.output_h) m.kept_output = with.output_h; // (0: 4K is chosen)
	if (!title_.Switches().helper.room_guard) return m; // (no start is refused for memory then)
	if (const double read = read_.load(); read != 0 && MonoSec() - read < pace_.old) {
		m.budget_mib = static_cast<int>(budget_.load());
		m.own_mib    = static_cast<int>(own_.load());
	} else {
		waited_for_.store(true);
	}
	for (size_t i = 0; i < m.took.size(); i++) m.took[i] = upscaler_.LastTook(static_cast<Control::UpscalerKind>(i));
	if (const auto run = upscaler_.Session().Now(); !Upscale::StopAhead(run) && (Upscale::IsUp(run) || run.phase == Upscale::Phase::Starting)) m.upscaler = run.kind;
	if (guides_.Stage().Runs()) m.framegen = with.framegen;
	asked_.store(MonoSec());
	if (!runs_.exchange(true)) std::thread([this] { Run(); }).detach(); // (last: what it finds is for the next picture)
	return m;
}

void MenuRoom::Run() {
	do {
		while (MonoSec() - asked_.load() < pace_.asked) {
			Look();
			std::this_thread::sleep_for(std::chrono::duration<double>(pace_.every));
		}
		runs_.store(false);
	} while (MonoSec() - asked_.load() < pace_.asked && !runs_.exchange(true)); // (asked just now, by one who took this for running)
}

// What Memory::Judge would find for a start now, when all that Kyty holds had been given back: a start gives back what it replaces.
void MenuRoom::Look() {
	const long most = Memory::MostThatFits(Memory::ReadSystemMemory(true));
	if (most == std::numeric_limits<long>::max()) return; // (a board that says nothing of its memory)
	const auto& own = upscaler_.GameMemory();
	const long  all = most + upscaler_.HoldsMiB() + guides_.Stage().HeldMiB() + own.MiB(); // (MiB: nothing while it is lent, for then it is among what is free)
	const long budget = std::max(0L, all);
	budget_.store(budget);
	own_.store(own.Away() ? own.WholeMiB() : own.MiB());
	read_.store(MonoSec());
	if (!waited_for_.exchange(false) && std::labs(budget - told_) < kWorthMiB) return;
	told_ = budget;
	changes_.fetch_add(1, std::memory_order_acq_rel);
}

} // namespace Picture::Run
