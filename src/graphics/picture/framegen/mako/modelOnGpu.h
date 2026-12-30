// MAKO FG's model on Kyty's device: the runtime's passes, made of the model's files, and the two buffers they read that no frame changes. Made
// on the stage's thread, because it reads files and compiles shaders; used and left on PRESENT.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/mako/gpuBuffer.h"
#include "graphics/picture/framegen/mako/passes.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Mako {

class ModelOnGpu {
public:
	// `folder`: of the model's files. `use`: what the runtime does with it, for the log line that credits the model.
	ModelOnGpu(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, std::string folder, std::string use, bool both_queues)
	    : passes(graphics, scheduler, both_queues), m_graphics(graphics), m_folder(std::move(folder)), m_use(std::move(use)), m_both_queues(both_queues) {}

	void Make();  // the stage's thread, once. What fails is said in the log
	void Leave(); // PRESENT: it is not needed any more, made or not, and the GPU is done with it

	enum class State : uint8_t { Making, Made, Failed, Left };
	State Now() const { return m_state.load(std::memory_order_acquire); }

	// PRESENT, once it is Made.
	Passes    passes;
	GpuBuffer weights, camera; // MAKO FG's weights; its camera-motion block, to be filled with zeros

private:
	const char* TryMake(std::string* why); // null: made; else what could not be
	bool        UploadWeights(const std::vector<float>& values);
	void        Free();

	Libs::Graphics::GraphicContext& m_graphics;
	const std::string               m_folder, m_use;
	const bool                      m_both_queues;
	std::atomic<State>              m_state {State::Making};
};

} // namespace Picture::FrameGen::Mako
