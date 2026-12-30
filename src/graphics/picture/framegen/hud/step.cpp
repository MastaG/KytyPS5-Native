#include "graphics/picture/framegen/hud/step.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace Picture::FrameGen::Hud {
namespace {

constexpr auto kHdr10 = vk::Format::eA2B10G10R10UnormPack32;

void Say(const char* text) {
	std::fprintf(stderr, "[frame generation] HUD that goes with the scene (KYTY_FRAMEGEN_HUD_MOVES): %s\n", text);
}

} // namespace

Step::Step(Libs::Graphics::GraphicContext& graphics, Errands& errands, std::function<bool(uint64_t)> passed)
    : m_graphics(graphics), m_passed(std::move(passed)), m_why(std::make_shared<std::atomic<const char*>>(nullptr)),
      m_moves(errands, m_passed, [&graphics, why = m_why](const Moves::Wanted& wanted) {
	      auto        made   = std::make_unique<Moves>(graphics);
	      const char* failed = made->Make(wanted);
	      why->store(failed);
	      return failed == nullptr ? std::move(made) : nullptr;
      }) {}

Step::~Step() {
	Free();
}

void Step::Free() {
	m_pair.Broken();
	FreeViews(true);
	m_moves.Free();
}

void Step::Want(Wish wish) {
	const bool on = wish != Wish::Off, skip = wish == Wish::OnSkip;
	if (std::exchange(m_skip, skip) != skip && on) Say(skip ? "looked for and put on only where there is any (KYTY_FRAMEGEN_HUD_SKIP=1)" : "looked for and put on over the whole picture (KYTY_FRAMEGEN_HUD_SKIP=0)");
	if (std::exchange(m_on, on) != on && !on) {
		if (m_moves.Now() != nullptr && m_generated != 0) Tell();
		m_failed = false; // (on again tries again)
		m_said.clear();
		Say("off");
	}
	if (on && !m_failed) return;
	m_pair.Broken();
	if (m_passed(m_last_tick)) m_moves.Free();
}

void Step::Cannot(const char* why) {
	if (std::find(m_said.begin(), m_said.end(), why) != m_said.end()) return;
	m_said.push_back(why);
	Say(why);
}

void Step::Fail(const char* why) {
	m_failed = true;
	m_pair.Broken();
	std::fprintf(stderr, "[frame generation] HUD that goes with the scene (KYTY_FRAMEGEN_HUD_MOVES): %s; the HUD stays unmoved\n", why);
}

void Step::Look(vk::CommandBuffer command, const Frame& frame, bool follows) {
	if (!m_on || m_failed) return Skip();
	using Is = MadeAside<Moves>::Is;
	switch (m_moves.For({frame.size}, m_last_tick)) {
		case Is::There: break;
		case Is::New: {
			const auto grid = GridFor(frame.size);
			char       text[160];
			std::snprintf(text, sizeof(text), "on, %ux%u cells of %u pixels, %.1f MiB", grid.cells.w, grid.cells.h, grid.cell, static_cast<double>(BytesFor(frame.size)) / kMiB);
			Say(text);
			m_pair.Broken();
			m_told      = {};
			m_generated = 0;
			break;
		}
		case Is::Coming: return Skip();
		case Is::Failed: return Fail(m_why->load());
	}
	m_format       = frame.format;
	const Seen real = See(frame.real), without_hud = See(frame.without_hud);
	if (!real.view || !without_hud.view) return Fail("a view of a frame could not be made");
	m_constants     = ConstantsFor(frame.size, frame.format == kHdr10, frame.limits, frame.motion);
	const auto pair = m_pair.Looked(follows);
	m_constants.turn = pair.turn;
	m_recorded = true;
	m_moves.Now()->Look(command, m_constants, pair.follows, m_skip, real, without_hud, frame.guides);
}

bool Step::Takes(const Image& real, const Image& without_hud, vk::Image out) {
	if (!m_pair.Moves()) return false;
	m_real        = See(real);
	m_without_hud = See(without_hud);
	m_out         = See({out, vk::ImageLayout::eGeneral});
	if (m_real.view && m_without_hud.view && m_out.view) return true;
	Fail("a view of a frame could not be made");
	return false;
}

void Step::Put(vk::CommandBuffer command, float t) {
	m_constants.t = t;
	m_recorded = true;
	m_moves.Now()->Put(command, m_constants, m_format == kHdr10, m_skip, m_real, m_without_hud, m_out.view);
	if (++m_generated % 1800 == 0) Tell();
}

void Step::Tell() {
	const Counts now = m_moves.Now()->Counted();
	Say(Text(now, m_told).c_str());
	m_told = now;
}

void Step::Submitted(uint64_t tick) {
	if (std::exchange(m_recorded, false)) m_last_tick = tick;
	for (auto& v: m_views) {
		if (v.tick == 0) v.tick = tick;
	}
	FreeViews(false);
}

Seen Step::See(const Image& image) {
	vk::ImageViewCreateInfo info {};
	info.image            = image.image;
	info.viewType         = vk::ImageViewType::e2D;
	info.format           = m_format;
	info.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	const auto made       = m_graphics.device.createImageView(info);
	if (made.result != vk::Result::eSuccess) return {};
	m_views.push_back({made.value});
	return {made.value, image.layout};
}

void Step::FreeViews(bool all) {
	while (!m_views.empty() && (all || (m_views.front().tick != 0 && m_passed(m_views.front().tick)))) {
		m_graphics.device.destroyImageView(m_views.front().view);
		m_views.pop_front();
	}
}

} // namespace Picture::FrameGen::Hud
