#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETUPTHERE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETUPTHERE_H_

#include <memory>

namespace Libs::Link {

// A one-time set-up that runs before a title, for some minutes (presentation/progressScreen.cpp): to KytyLink's service it is the title, and loads. Without
// that whoever has started it from another device is asked after two minutes whether to end a game that does not answer. What the
// screen says they do not see: the protocol has no words for it. Only with KYTY_KYTYLINK=1 (settings.h), and where there is a service.
class SetupThere {
public:
	explicit SetupThere(const char* title); // its id
	~SetupThere();                          // the title itself comes next, unless Asked was true
	SetupThere(const SetupThere&)            = delete;
	SetupThere& operator=(const SetupThere&) = delete;

	// The title is closed from there, and with it all that goes before it. True once.
	[[nodiscard]] bool Asked();

private:
	struct Inside;
	std::unique_ptr<Inside> m_inside;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETUPTHERE_H_
