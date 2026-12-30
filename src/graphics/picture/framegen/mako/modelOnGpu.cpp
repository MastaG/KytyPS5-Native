#include "graphics/picture/framegen/mako/modelOnGpu.h"

#include "graphics/picture/framegen/mako/model.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

namespace Picture::FrameGen::Mako {

// (Whichever of the two comes second frees it.)
void ModelOnGpu::Make() {
	if (Now() == State::Left) return;
	std::string       why;
	const char* const what = TryMake(&why);
	if (what != nullptr) {
		std::fprintf(stderr, "[MAKO FG] Kyty's runtime: %s; frame generation stays off\n", what);
		Free();
	}
	State making = State::Making;
	if (!m_state.compare_exchange_strong(making, what == nullptr ? State::Made : State::Failed)) Free();
}

void ModelOnGpu::Leave() {
	if (m_state.exchange(State::Left) == State::Made) Free();
}

const char* ModelOnGpu::TryMake(std::string* why) {
	const auto model = LoadModel(m_folder, why);
	if (!model) return why->c_str();
	std::fprintf(stderr,
	             "[MAKO FG] Kyty's runtime (MAKO FG variant: Kyty): MAKO FG by Eugenio Segala, CC BY-NC 4.0 "
	             "(https://creativecommons.org/licenses/by-nc/4.0/); %s. Changed: transport.spv's output image format for HDR10. %s\n",
	             model->origin.c_str(), m_use.c_str());
	if (const char* what = passes.Create(*model)) return what;
	if (!UploadWeights(model->weights)) return "weights buffer";
	if (!camera.Create(m_graphics, 2048, vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst, false, m_both_queues)) return "parameter buffer";
	return nullptr;
}

bool ModelOnGpu::UploadWeights(const std::vector<float>& values) {
	constexpr size_t kBytes = (kWeights + 1) * sizeof(float); // (one zero behind them)
	if (!weights.Create(m_graphics, kBytes, vk::BufferUsageFlagBits::eStorageBuffer, true, m_both_queues) || weights.mapped == nullptr) return false;
	std::memset(weights.mapped, 0, kBytes);
	std::memcpy(weights.mapped, values.data(), kWeights * sizeof(float));
	(void)vmaFlushAllocation(m_graphics.allocator, weights.allocation, 0, VK_WHOLE_SIZE);
	return true;
}

void ModelOnGpu::Free() {
	weights.Destroy(m_graphics);
	camera.Destroy(m_graphics);
	passes.Destroy();
}

} // namespace Picture::FrameGen::Mako
