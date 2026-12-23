// Which of a title's passes a shader is. A profile knows them by the hash of their code; a draw only has the code's address.
#pragma once
#include <atomic>
#include <cstdint>

#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters::Hud {
using Facts::TitleProfile;

enum class Pass : uint8_t {
	Other,
	Composite,    // draws the scene into the display
	HdrComposite, // the same in the game's HDR output
	HudBlend,     // blends the HUD into the scene's image, before HdrComposite
};
Pass CompositeOf(const TitleProfile& title, uint64_t hash); // Composite or HdrComposite, else Other
Pass HudBlendOf(const TitleProfile& title, uint64_t hash);  // HudBlend, else Other

// Asked at draws: RECORD.
class PassFinder {
public:
	using Classify = Pass (*)(const TitleProfile& title, uint64_t hash);
	using Note     = void (*)(const TitleProfile& title, uint64_t shader, uint64_t hash, Pass pass); // the log line for a pass that was found
	// `classify` is asked under a lock, `found` told after it.
	PassFinder(Classify classify, Note found): classify_(classify), found_(found) {}

	// Other also for a shader that cannot be read now; it is looked at again at its next draw.
	Pass Of(const TitleProfile& title, uint64_t shader);
	// Any thread: whether the game has drawn with such a pass.
	[[nodiscard]] bool Seen(Pass pass) const { return (seen_.load(std::memory_order_relaxed) & 1u << static_cast<unsigned>(pass)) != 0; }

private:
	const Classify           classify_;
	const Note               found_;
	Gpu::ShaderClasses<Pass> passes_ {4096};
	std::atomic<uint32_t>    seen_ {0}; // a bit for each Pass but Other
};

} // namespace Picture::Adapters::Hud
