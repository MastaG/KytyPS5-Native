// Scales the generator's pictures: with a blit on the graphics queue, or, for a queue that has none, with a compute pass that gives the same picture
// (fgScale.comp).
#pragma once
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/fsr3/report.h"

#include <deque>
#include <functional>

namespace Picture::FrameGen::Fsr3 {

class Scaler {
public:
	// `passed`: whether the GPU is through the submission with this tick.
	Scaler(GraphicContext& graphics, Queues queues, Health& health, std::function<bool(uint64_t)> passed)
	    : g(graphics), queues(queues), health(health), passed(std::move(passed)) {}
	Scaler(const Scaler&)            = delete;
	Scaler& operator=(const Scaler&) = delete;

	// The whole of `from` (TRANSFER_SRC_OPTIMAL, to be read by transfers) to the whole of `to` (TRANSFER_DST_OPTIMAL, by transfers), `filter`; both are left so.
	// Both have this format, and with Queues::Any `from` is made to be sampled and `to` for storage. What fails is Health's.
	void Scale(vk::CommandBuffer command, vk::Image from, vk::Extent2D from_size, vk::Image to, vk::Extent2D to_size, vk::Format format,
	           vk::Filter filter = vk::Filter::eLinear);
	void Submitted(uint64_t tick); // what was recorded since the last call went in with it
	bool Made() const { return pipeline || layout || set_layout || sampler || nearest || !views.empty(); }
	void Free(); // once the GPU is idle

private:
	struct View {
		vk::ImageView view;
		uint64_t      tick = 0; // 0: not submitted yet
	};
	bool          Make();
	vk::ImageView See(vk::Image image, vk::Format format, vk::ImageUsageFlags usage); // null: failed

	GraphicContext&                     g;
	const Queues                        queues;
	Health&                             health;
	const std::function<bool(uint64_t)> passed;
	std::deque<View>                    views; // of pictures that come and go, in the order in which they were made
	vk::Sampler                         sampler {}, nearest {};
	vk::DescriptorSetLayout             set_layout {};
	vk::PipelineLayout                  layout {};
	vk::Pipeline                        pipeline {};
};

} // namespace Picture::FrameGen::Fsr3
