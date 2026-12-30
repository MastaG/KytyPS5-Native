// The generator's frames on disk, for a look at what it read and made: the real frame, the generated one shown before it, the guides and the
// picture without HUD (DumpSettings; the files: dumpFormat.h). Owns the host memory they pass through, only while a row of dumps runs.
#pragma once
#include "graphics/picture/framegen/fsr3/dumpFormat.h"
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/fsr3/settings.h"

#include <chrono>

namespace Picture::FrameGen::Fsr3 {

class FrameDump {
public:
	// `started`: when the emulator did; the settings' times count from there.
	FrameDump(GraphicContext& graphics, const DumpSettings& settings, std::chrono::steady_clock::time_point started, Queues queues);

	struct Pictures {
		const Target&     real;      // SHADER_READ_ONLY_OPTIMAL, as the guides and the picture without HUD
		const Target&     generated; // GENERAL
		const OwnedImage& depth;
		const OwnedImage& motion;
		vk::Image         without_hud; // of the frame's size; null: none
	};
	// When a dump is due: copies the pictures (their layouts stay) and gives true; Write must follow once the command buffer has completed.
	[[nodiscard]] bool Record(vk::CommandBuffer command, const Pictures& pictures, const Guides& guides, uint64_t frame_id);
	void               Write(); // on a thread of its own
	void               Free();

private:
	double SinceStart() const;
	bool   MakeMemory(uint64_t bytes);
	void   Copy(vk::CommandBuffer command, const Pictures& pictures) const;

	const Queues queues;
	GraphicContext&                             g;
	const std::string                           dir;
	const std::chrono::steady_clock::time_point started;

	DumpSchedule     schedule;
	bool             on      = false;
	bool             pending = false; // copied, not yet written
	vk::Buffer       buffer  = nullptr;
	vk::DeviceMemory memory  = nullptr;
	uint64_t         size    = 0;
	DumpLayout       layout;
	DumpNumbers      numbers; // of the copied frame
};

} // namespace Picture::FrameGen::Fsr3
