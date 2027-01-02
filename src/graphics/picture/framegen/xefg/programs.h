#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Picture::FrameGen::Xefg {

enum class Binding : uint8_t { StorageBuffer, UniformBuffer, SampledImage, StorageImage, Sampler };

struct Program {
	struct Slot {
		uint32_t binding;
		Binding  kind;
	};
	uint32_t              id   = 0;
	uint32_t              push = 0;
	std::vector<uint32_t> words;
	std::vector<Slot>     slots;
};

struct SamplerOf {
	uint32_t filter, address_u, address_v, address_w;
	float    mip_bias;
	uint32_t anisotropy, comparison, border;
	float    min_lod, max_lod;
};

struct Kernel {
	struct Source {
		uint32_t table = 0, slot = 0;
		bool     array = false;
	};
	const Program*           program = nullptr;
	std::vector<Source>      sources;
	std::optional<SamplerOf> sampler;
};

class Programs {
public:
	[[nodiscard]] static std::optional<Programs> Read(std::span<const uint8_t> archive);
	[[nodiscard]] std::shared_ptr<const Kernel>  KernelOf(std::span<const uint8_t> blob) const;
	[[nodiscard]] size_t                         Count() const { return programs_.size(); }

private:
	std::map<std::string, Program> programs_;
};

} // namespace Picture::FrameGen::Xefg
