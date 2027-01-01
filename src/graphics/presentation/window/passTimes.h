// How long the presenter's compute passes take on the GPU: a stamp before each and one behind it, both behind all that the submission waits for (OwnQueueWatch).
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/window/ownQueueWatch.h"

#include <cstdint>

namespace Libs::Graphics {

class PassTimes { // present thread
public:
	explicit PassTimes(GraphicContext& graphics): m_graphics(graphics) {}
	~PassTimes(); // the GPU is done with it
	KYTY_CLASS_NO_COPY(PassTimes);

	// `number`: 1, 2, 3 ... `behind`: something else is recorded in front of it in these commands (KYTY_FKAT's marks): the time starts when that is done, for it is not the pass's.
	void Begin(vk::CommandBuffer command, uint64_t number, bool behind = false);
	void End(vk::CommandBuffer command, uint64_t number);
	// Of one of the last kSlots.
	[[nodiscard]] OwnQueueWatch::Pass Of(uint64_t number);

	static constexpr uint32_t kSlots = 64;
	static_assert(kSlots > OwnQueueWatch::kMost);

private:
	bool Make();

	GraphicContext& m_graphics;
	vk::QueryPool   m_pool     = nullptr;
	bool            m_failed   = false;
};

} // namespace Libs::Graphics
