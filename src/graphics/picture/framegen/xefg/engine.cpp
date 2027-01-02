#include "graphics/picture/framegen/xefg/engine.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"

#include <chrono>
#include <cstdio>

namespace Picture::FrameGen::Xefg {
namespace {

Making Failed(const std::string& why) {
	std::fprintf(stderr, "[XeFG] %s; frame generation stays off\n", why.c_str());
	return Making::Failed;
}

} // namespace

void Shared::Make(const std::string& folder) {
	std::string why;
	library = Library::Open(folder, &why);
	if (!library) {
		state.store(Failed(why), std::memory_order_release);
		return;
	}
	if (const char* what = passes.Create(Mako::Model {}); what != nullptr) {
		state.store(Failed(what), std::memory_order_release);
		return;
	}
	std::fprintf(stderr, "[XeFG] Intel XeSS Frame Generation from %s, %zu programs\n", folder.c_str(), library->Shaders().Count());
	state.store(Making::Made, std::memory_order_release);
}

Engine::Engine(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, const ModelShape& of, bool both_queues)
    : shape(of), graph(graphics, [&scheduler](uint64_t tick) { if (!scheduler.IsFree(tick)) scheduler.Wait(tick); }, of.hdr, both_queues) {}

void Engine::Make(const std::shared_ptr<Library>& library, const FrameNumbers& numbers) {
	const auto  began = std::chrono::steady_clock::now();
	std::string why;
	Recorded    first;
	if (!library) {
		state.store(Making::Failed, std::memory_order_release);
		return;
	}
	model = Model::Make(library, shape, &why);
	if (!model || !model->Run(numbers, numbers, &first, &why)) {
		state.store(Failed(why), std::memory_order_release);
		return;
	}
	if (first.work.empty() || !graph.Make(first, &why)) {
		state.store(Failed(first.work.empty() ? "the library makes nothing of this size" : why), std::memory_order_release);
		return;
	}
	std::fprintf(stderr, "[XeFG] %ux%u (%s), depth and motion %ux%u, %zu passes, %.1f MiB, made in %.0f ms\n", shape.frame.w, shape.frame.h, shape.hdr ? "HDR10" : "SDR",
	             shape.guides.w, shape.guides.h, first.work.size(), static_cast<double>(graph.Bytes()) / 1048576.0,
	             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
	state.store(Making::Made, std::memory_order_release);
}

} // namespace Picture::FrameGen::Xefg
