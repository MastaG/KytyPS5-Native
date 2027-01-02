#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/mako/gpuBuffer.h"
#include "graphics/picture/framegen/xefg/model.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace Picture::FrameGen::Xefg {

class Graph {
public:
	using Views = std::array<vk::ImageView, kExternals>;

	Graph(Libs::Graphics::GraphicContext& graphics, std::function<void(uint64_t)> wait, bool hdr, bool both_queues)
	    : graphics_(graphics), wait_(std::move(wait)), hdr_(hdr), both_queues_(both_queues) {}
	~Graph() { Destroy(); }
	Graph(const Graph&)            = delete;
	Graph& operator=(const Graph&) = delete;

	[[nodiscard]] bool Make(const Recorded& first, std::string* why);
	[[nodiscard]] bool Record(vk::CommandBuffer command, const Views& views, const std::vector<Work>& work, std::string* why);
	void               Submitted(uint64_t tick);
	void               Destroy();

	[[nodiscard]] uint64_t Bytes() const { return bytes_; }
	[[nodiscard]] size_t   Pipelines() const { return pipelines_.size(); }

private:
	struct Pipeline {
		std::vector<vk::DescriptorType> types;
		vk::DescriptorSetLayout         set     = nullptr;
		vk::PipelineLayout              layout  = nullptr;
		vk::Pipeline                    program = nullptr;
		vk::Sampler                     sampler = nullptr;
	};
	struct Image {
		Libs::Graphics::VulkanImage image;
		vk::ImageView               view = nullptr, array = nullptr;
		uint32_t                    layers = 1;
	};
	struct Upload {
		uint32_t       index;
		vk::DeviceSize offset, bytes;
	};
	struct Recording {
		vk::DescriptorPool pool = nullptr;
		uint64_t           tick = 0;
	};

	bool MakePipeline(const Kernel& kernel);
	bool MakeSampler(const SamplerOf& from, vk::Sampler* out);
	bool MakeTensor(const View& view, const std::vector<Tensor>& tensors);
	bool MakeImage(uint32_t index, const Tensor& tensor);
	bool MakeArrayView(Image& image);
	bool MakeUploads(const std::vector<Tensor>& tensors);
	bool MakePools(size_t dispatches);
	void Begin(vk::CommandBuffer command);
	bool RecordOne(vk::CommandBuffer command, const Views& views, const Dispatch& dispatch, vk::DescriptorPool pool, std::string* why);

	static constexpr uint32_t kRing = 4;

	Libs::Graphics::GraphicContext&     graphics_;
	const std::function<void(uint64_t)> wait_;
	const bool                          hdr_, both_queues_;
	std::map<uint32_t, Pipeline>        pipelines_;
	std::map<uint32_t, Image>           images_;
	std::map<uint32_t, Mako::GpuBuffer> buffers_;
	Mako::GpuBuffer                     staging_;
	std::vector<Upload>                 uploads_;
	std::array<Recording, kRing>        ring_ {};
	uint32_t                            next_ = 0;
	bool                                begun_ = false, open_ = false;
	uint64_t                            bytes_ = 0, recorded_ = 0;
};

} // namespace Picture::FrameGen::Xefg
