#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/base/base.h"

namespace Picture::FrameGen::Xefg {

class PlaneImage {
public:
	[[nodiscard]] bool Create(Libs::Graphics::GraphicContext& graphics, vk::Format format, Size size, vk::ImageUsageFlags usage, bool both_queues);
	void               Destroy(Libs::Graphics::GraphicContext& graphics);
	void               Prepare(vk::CommandBuffer command);

	[[nodiscard]] bool          Is(Size size) const { return static_cast<bool>(view_) && size_ == size; }
	[[nodiscard]] vk::Image     Image() const { return image_.image; }
	[[nodiscard]] vk::ImageView View() const { return view_; }

private:
	Libs::Graphics::VulkanImage image_;
	vk::ImageView               view_ = nullptr;
	Size                        size_ {};
	bool                        prepared_ = false;
};

} // namespace Picture::FrameGen::Xefg
