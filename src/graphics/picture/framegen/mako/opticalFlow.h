// Motion measured between two frames: FidelityFX optical flow by AMD (MIT), the pass FSR 3 frame generation runs; Kyty's own call of it,
// not MAKO FG code. It runs on the frame MAKO FG interpolates (the picture without HUD where the title has one).
//
// Why: the title's motion vectors miss what moves only on screen (a vehicle's shadow on the road moves with the vehicle, the road's
// vectors say it stays; dust, reflections); optical flow follows the picture, as MAKO FG's own program does, and its blend was trained on
// optical flow. The title's depth still orders the surfaces (makoFlow.comp).
//
// Bounded: one FidelityFX context, a half-size copy of the frame, the vector image (about 0.06 bytes per output pixel).
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/mako/motion.h"

#include <memory>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Mako {

class OpticalFlow {
public:
	static bool Built(); // this build has the FidelityFX SDK (CMake KYTY_NATIVE_UPSCALER)

	// `asked`: the player chose it, for the text when it cannot run.
	OpticalFlow(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, bool asked);
	~OpticalFlow();

	bool Failed() const { return m_failed; } // said once; it is not tried again
	void Forget() { m_has_frame = false; }   // the next frame does not follow the last one

	// Measures from the frame before to this one, copies the vectors behind the flow tensor's planes and points the flow pass at them.
	// False: `flow` is as it was (the first frame, or a failure). `last_tick`: the last submission that may use what a new size replaces.
	struct Frame {
		vk::Image    image; // in GENERAL
		vk::Extent2D extent;
		vk::Format   format;
	};
	bool Record(vk::CommandBuffer command, const Frame& frame, uint64_t last_tick, vk::Buffer tensor, FlowConstants* flow);
	void Destroy(); // the GPU is done with it

private:
	struct Context;
	bool Fail(const char* why);
	bool Ensure(const Frame& frame, uint64_t last_tick);
	bool Start();
	void TakeFrame(vk::CommandBuffer command, const Frame& frame);
	bool Measure(vk::CommandBuffer command, bool hdr);

	Libs::Graphics::GraphicContext&   m_graphics;
	Libs::Graphics::CommandScheduler& m_scheduler;
	const bool                        m_asked;
	bool                              m_failed = false, m_has_frame = false;
	std::unique_ptr<Context>          m_context; // null in a build without the SDK
};

} // namespace Picture::FrameGen::Mako
