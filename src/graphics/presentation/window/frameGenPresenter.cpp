#include "graphics/presentation/window/frameGenPresenter.h"

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/presentation/window/frameGenSetting.h"

#include <cstdio>
#include <utility>

namespace Libs::Graphics {

FrameGen::Grant FrameGenPresenter::TakeGrant() {
	m_common.generators.TellLost();
	const FrameGen::Grant grant = NativeUpscaler::FgAllowed();
	if (!grant.choice.dynamic) m_dynamic.Stop();
	m_common.generators.KeepOnly(grant);
	return grant;
}

// The dynamic cadence has a picture for every vblank of the title's. Where the display takes fewer (gamescope's frame limit), they would wait in line, and the
// game's frames with them: none is made, and the player reads why.
bool FrameGenPresenter::DynamicRoom() {
	const double shortest = m_fixed.Shortest(), vblank = m_common.host.vblank(); // (the title's own rate, not a measured one: a single early vblank would do)
	const double was      = std::exchange(m_too_long, vblank > 0 && shortest > 1.1 * vblank ? shortest : 0);
	if (was != 0 && was != m_too_long) m_common.host.room(FrameGenHost::Room::There);
	if (m_too_long != 0 && was != m_too_long) m_common.host.room(FrameGenHost::Room::None); // (another frame limit too: the reason names it)
	return m_too_long == 0;
}

bool FrameGenPresenter::Flip(std::span<const Presenter::Layer> layers) {
	m_common.generators.Retire();
	(void)ShowPending();
	Presenter::Frame* real = layers.size() == 1 && layers[0].bus == 0 ? layers[0].frame : nullptr;
	NativeUpscaler::FgScreenIs({m_common.host.graphics.screen_width, m_common.host.graphics.screen_height});
	if (real != nullptr && !real->blank && FrameGen::LookOf(*real) != m_look) {
		m_look = FrameGen::LookOf(*real);
		NativeUpscaler::FgFramesAre(m_look.size);
		m_fixed.Another(); // (the dynamic cadence looks at every pair itself)
	}
	const FrameGen::Grant grant = TakeGrant();
	if (FrameGen::Enabled() && (++m_flips <= 3 || m_flips % 600 == 0)) {
		std::fprintf(stderr, "[frame generation] present layers=%zu first_bus=%d active=%d\n", layers.size(),
		             layers.empty() ? -1 : layers[0].bus, grant.choice.maker != FrameGen::Maker::None ? 1 : 0);
	}
	if (real == nullptr) {
		m_fixed.GiveUp(nullptr);
		m_fixed.NotOurs();
		m_dynamic.Flush();
		return false;
	}
	if (!grant.choice.dynamic && std::exchange(m_too_long, 0) != 0) m_common.host.room(FrameGenHost::Room::There);
	if (grant.choice.dynamic) {
		m_fixed.Rest();
		m_fixed.GiveUp(nullptr); // (the player changed the cadence: those that still wait for a refresh are older)
		if (!DynamicRoom()) {
			m_dynamic.Stop(); // (with VRR the vblanks follow the game's frames again)
		} else if (m_dynamic.Flip(*real, grant)) {
			return true;
		} else {
			m_dynamic.Flush();
		}
	} else if (m_fixed.Flip(*real, grant)) {
		return true;
	}
	if (m_fixed.Slots().Empty()) return false;
	m_fixed.Slots().Alone(*real, m_fixed.Interval()); // (behind those that wait, not in the same refresh as one of them)
	return true;
}

void FrameGenPresenter::ShownAsItIs() {
	if (!m_common.log.Wanted()) return;
	const double now = Picture::MonoSec();
	m_common.log.Line('P', now);
	m_common.counts.At(now);
	if (!m_fixed.Follows()) m_common.counts.Held(m_fixed.Slots().Now(), false);
	m_common.CountShown(false);
}

// (A game that does not flip still has its vblanks, at a fixed rate and with VRR: a pause for memory must not wait for its next frame.)
bool FrameGenPresenter::Vblank() {
	(void)TakeGrant();
	return m_dynamic.Vblank();
}

void FrameGenPresenter::Leave(const Presenter::Frame* next) {
	m_fixed.GiveUp(next);
	m_dynamic.Flush();
}

} // namespace Libs::Graphics
