#include "graphics/presentation/window/frameGenPresenter.h"

#include <cstdio>

namespace Libs::Graphics {

bool FrameGenPresenter::Flip(std::span<const Presenter::Layer> layers) {
	if (FrameGen::Enabled() && (++m_flips <= 3 || m_flips % 600 == 0)) {
		std::fprintf(stderr, "[frame generation] present layers=%zu first_bus=%d active=%d\n", layers.size(),
		             layers.empty() ? -1 : layers[0].bus, FrameGen::Active() ? 1 : 0);
	}
	m_common.generators.Retire();
	(void)m_fixed.ShowPending();
	Presenter::Frame* real = layers.size() == 1 && layers[0].bus == 0 ? layers[0].frame : nullptr;
	if (real == nullptr) {
		m_dynamic.Flush();
		return false;
	}
	if (!FrameGen::DynamicSet()) m_dynamic.Stop(); // (its generator's memory is back before Chosen looks at what is free)
	const FrameGen::Choice choice = FrameGen::Chosen();
	if (m_dynamic.Flip(*real, choice)) return true;
	m_dynamic.Flush();
	return m_fixed.Flip(*real, choice.maker);
}

void FrameGenPresenter::Leave(const Presenter::Frame* next) {
	m_fixed.GiveUp(next);
	m_dynamic.Flush();
}

} // namespace Libs::Graphics
