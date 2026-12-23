// Which of a title's passes a shader is. A profile knows them by the hash of their code; a draw only has the code's address.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>

#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Adapters::Hud {
using NativeUpscaler::Profiles::TitleProfile;

enum class Pass : uint8_t {
	Other,
	Composite,    // draws the scene into the display
	HdrComposite, // the same in the game's HDR output
	HudBlend,     // blends the HUD into the scene's image, before HdrComposite
};
Pass CompositeOf(const TitleProfile& title, uint64_t hash); // Composite or HdrComposite, else Other
Pass HudBlendOf(const TitleProfile& title, uint64_t hash);  // HudBlend, else Other

// Remembers the answer for each address, so that code is read and hashed once. Asked at draws: RECORD.
class PassFinder {
public:
	using Classify = Pass (*)(const TitleProfile& title, uint64_t hash);
	using Note     = void (*)(const TitleProfile& title, uint64_t shader, uint64_t hash, Pass pass); // the log line for a pass that was found
	PassFinder(Classify classify, Note found): classify_(classify), found_(found) {}

	// Other also for a shader that cannot be read now; it is looked at again at its next draw.
	Pass Of(const TitleProfile& title, uint64_t shader);

private:
	// Games load and unload code, so there are always more addresses: at this many everything is looked up anew.
	static constexpr size_t kMost = 4096;

	const Classify           classify_;
	const Note               found_;
	std::mutex               mutex_;
	std::map<uint64_t, Pass> known_;
};

} // namespace Picture::Adapters::Hud
