#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_OVERLAYEND_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_OVERLAYEND_H_

#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/linkStatus.h"
#include "session/hostSession.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace Libs::Link {

// Kyty's menu, messages, a title's dialogs and keyboard on their way to an app (HeadsetOverlay draws them): finds what is new in each picture and gives it to
// the session. The overlay's thread.
class OverlayEnd final: public Vr::OverlayEnd {
public:
	// `room`: the app has a headset, where the menu hangs in front of the title's picture.
	OverlayEnd(KytyLink::HostSession& session, bool room): m_session(session), m_room(room) {}

	bool Show(const uint8_t* pixels, Vr::OverlaySize size, bool wants_input, size_t& bytes) override;
	void Gone() override;
	void Forget() override { m_sent = {}; }
	[[nodiscard]] bool     InRoom() const override { return m_room; }
	[[nodiscard]] uint32_t MostWidth() const override { return m_room ? Vr::MOST_OVERLAY_WIDTH : 2560; } // (a window can show more; its memory is there only while something is open)
	// Not one whose device may not start and close titles: whoever has it could let in another device of his by the code, and that one may.
	[[nodiscard]] bool SeesCodes() const override {
		const auto may = Vr::g_app_may_leave.load();
		return may == nullptr || may();
	}

private:
	KytyLink::OverlayTaken Set(const KytyLink::OverlayPicture& picture);

	KytyLink::HostSession& m_session;
	const bool             m_room;
	Vr::OverlaySize        m_size; // that the app has
	bool                   m_wants_input = false;
	std::vector<uint8_t>   m_sent;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_OVERLAYEND_H_
