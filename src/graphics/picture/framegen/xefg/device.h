#pragma once
#include "graphics/picture/framegen/xefg/model.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace Picture::FrameGen::Xefg {

struct ResourceShape {
	uint32_t dimension = 0;
	uint64_t alignment = 0;
	uint64_t width     = 0;
	uint32_t height    = 0;
	uint16_t layers = 0, mips = 0;
	uint32_t format = 0, samples = 0, quality = 0, layout = 0, flags = 0;
};
static_assert(sizeof(ResourceShape) == 56);

struct DeviceData {
	const Programs*       programs = nullptr;
	std::vector<Tensor>   tensors;
	std::vector<uint32_t> views;
	std::vector<Work>     work;
	bool                  failed = false;
};

struct Object {
	const void* const*            methods = nullptr;
	std::atomic<uint32_t>         references {1};
	Object*                       device = nullptr;
	std::shared_ptr<DeviceData>   data;
	ResourceShape                 shape {};
	uint32_t                      index = 0;
	std::shared_ptr<const Kernel> kernel;
	std::vector<uint8_t>          upload;
	std::array<uint64_t, 16>      tables {};
	std::array<uint32_t, 64>      push {};
	uint64_t                      fence = 0;
};

[[nodiscard]] Object*     MakeDevice(const Programs& programs);
[[nodiscard]] Object*     MakeCommandList(Object* device);
[[nodiscard]] Object*     MakeTensor(Object* device, const ResourceShape& shape, uint32_t index);
void                      LetGo(Object* object);
[[nodiscard]] const void* FactoryFunction();
void                      TellAdapter(uint32_t vendor, uint32_t device);

} // namespace Picture::FrameGen::Xefg
