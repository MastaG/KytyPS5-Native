#include "graphics/picture/framegen/mako/history.h"

namespace Picture::FrameGen::Mako {

void History::Restart() {
	m_has = false;
	m_hud = false;
}

void History::Add(const Frame& frame) {
	const uint32_t image = Older();
	// A frame without its HUD-less picture leaves the frame before's pair as it is: image 2 and image Newer(). That pair is used once,
	// so the generated frame gets the frame before's HUD in place of a half-blended one. (Never image 2 with another frame's picture.)
	m_stale = !frame.without_hud && m_hud && m_hudless == m_newer && frame.image2 && !frame.sample;
	m_hud   = frame.without_hud || m_stale;
	if (frame.without_hud) m_hudless = image;
	m_interpolates = m_has && frame.motion && !frame.held_out;
	m_has          = true;
	if (!frame.held_out) m_newer = image;
}

} // namespace Picture::FrameGen::Mako
