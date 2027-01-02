#pragma once
#include "graphics/picture/framegen/mako/passes.h"
#include "graphics/picture/framegen/xefg/graph.h"
#include "graphics/picture/framegen/xefg/model.h"

#include <atomic>
#include <memory>
#include <string>

namespace Picture::FrameGen::Xefg {

enum class Making : uint8_t { Busy, Made, Failed };

struct Shared {
	Shared(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler): passes(graphics, scheduler, true) {}
	~Shared() { passes.Destroy(); }
	Shared(const Shared&)            = delete;
	Shared& operator=(const Shared&) = delete;

	void Make(const std::string& folder);

	std::shared_ptr<Library> library;
	Mako::Passes             passes;
	std::atomic<Making>      state {Making::Busy};
};

struct Engine {
	Engine(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, const ModelShape& of, bool both_queues);

	void Make(const std::shared_ptr<Library>& library, const FrameNumbers& numbers);

	const ModelShape       shape;
	std::unique_ptr<Model> model;
	Graph                  graph;
	std::atomic<Making>    state {Making::Busy};
};

} // namespace Picture::FrameGen::Xefg
