#include "graphics/presentation/link/overlayEnd.h"

#include <chrono>
#include <cstring>
#include <optional>
#include <thread>

namespace Libs::Link {

using KytyLink::OverlayTaken;

// The session codes one part while this one waits: a few milliseconds, unless the network stands still.
OverlayTaken OverlayEnd::Set(const KytyLink::OverlayPicture& picture) {
	auto taken = m_session.SetOverlay(picture);
	for (int i = 0; i < 500 && taken == OverlayTaken::Later; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		taken = m_session.SetOverlay(picture);
	}
	return taken;
}

bool OverlayEnd::Show(const uint8_t* pixels, Vr::OverlaySize size, bool wants_input, size_t& bytes) {
	const size_t                   row = size_t {size.width} * 4;
	std::optional<Vr::OverlayPart> part;
	if (m_size != size || m_sent.size() != row * size.height) {
		m_sent.assign(pixels, pixels + row * size.height);
		part = Vr::OverlayPart {0, 0, size.width, size.height};
	} else if (part = Vr::ChangedPart(m_sent.data(), pixels, size); part) {
		for (uint32_t y = part->y; y < part->y + part->height; y++) {
			const size_t at = row * y + size_t {part->x} * 4;
			std::memcpy(m_sent.data() + at, pixels + at, size_t {part->width} * 4);
		}
	} else if (wants_input == m_wants_input) {
		return true;
	}
	KytyLink::OverlayPicture picture {.rgba = m_sent.data(), .stride = row, .width = size.width, .height = size.height, .wants_input = wants_input};
	if (part) {
		picture.x           = part->x;
		picture.y           = part->y;
		picture.part_width  = part->width;
		picture.part_height = part->height;
	}
	auto taken = Set(picture);
	if (taken == OverlayTaken::Whole) {
		picture.x = picture.y = 0;
		picture.part_width    = size.width;
		picture.part_height   = size.height;
		taken                 = Set(picture);
	}
	const bool shown = taken == OverlayTaken::Yes;
	m_size           = shown ? size : Vr::OverlaySize {}; // (else all of it with the next one)
	m_wants_input    = wants_input;
	bytes            = shown ? size_t {picture.part_width} * picture.part_height / 4 : 0; // (coded; what a menu comes to, roughly)
	return taken != OverlayTaken::Nobody;
}

void OverlayEnd::Gone() {
	(void)Set({});
	m_size = {};
}

} // namespace Libs::Link
