// The motion check: before FidelityFX reads the game's motion vectors, they are held against the two real frames, and those the pictures
// contradict become zero (fgMvCheck.comp: a character the camera follows whose vectors hold only the camera's motion, a HUD over a moving
// scene). Owns the shader, its two small copies of the frames and its verdicts; the vectors are the caller's image, changed in place.
#pragma once
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/fsr3/motionCheckRules.h"
#include "graphics/picture/framegen/fsr3/scaler.h"

namespace Picture::FrameGen::Fsr3 {

class MotionCheck {
public:
	// `from_flow_copy`: Settings::check_from_flow_copy.
	MotionCheck(GraphicContext& graphics, bool from_flow_copy, Queues queues): g(graphics), from_flow_copy(from_flow_copy), queues(queues) {}

	// For frames of this format and guides up to the size of `motion` and `depth`. False: failed, and Free is due.
	[[nodiscard]] bool Make(vk::Format format, const OwnedImage& motion, const OwnedImage& depth);
	void               Free(); // once the GPU is idle

	// `frame` in TRANSFER_SRC_OPTIMAL, the guides and `flow_color` (optical flow's copy of that frame, if there is one) in
	// SHADER_READ_ONLY_OPTIMAL; all are left so. Nothing when the check was not made.
	void Record(vk::CommandBuffer command, const Target& frame, const Guides& guides, const OwnedImage& motion, const OwnedImage& flow_color, Scaler& scaler);

private:
	bool MakeImages(vk::Format format, const OwnedImage& motion, const OwnedImage& depth);
	bool MakePipeline();
	bool MakeSets();
	void CopyFrame(vk::CommandBuffer command, const Target& frame, vk::Extent2D size, const OwnedImage& flow_color, Scaler& scaler);

	GraphicContext& g;
	const bool      from_flow_copy;
	const Queues    queues;

	OwnedImage              small[2], mask, offsets; // the frames in turn (FramePair); pass 0's verdicts and offsets
	vk::ImageView           small_view[2] {}, mask_view {}, motion_view {}, depth_view {}, offsets_view {};
	vk::Sampler             sampler {};
	vk::ShaderModule        module {};
	vk::DescriptorSetLayout set_layout {};
	vk::PipelineLayout      layout {};
	vk::Pipeline            pipeline {};
	vk::DescriptorPool      pool {};
	vk::DescriptorSet       sets[2] {}; // for each turn
	bool                    made = false;
	FramePair               pair;
};

} // namespace Picture::FrameGen::Fsr3
