// A Vulkan device that does nothing but keep books: what lives and how much memory it has, which layout each image is in, what was pushed and
// dispatched. It breaks no command off: a wrong one is written down (Broken). For the generators' tests, which run the real generators and the
// real FidelityFX over it. One queue; a command counts as done when it is recorded. The presenter's thread asks and tells it what is
// below; the generators' threads call its Vulkan functions, and MAKO FG's program the shared timeline.
#pragma once
#include "graphics/host_gpu/graphicContext.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace FakeVulkan {

// A new device. `fail_at`: that call of all that make something or take memory fails, counted from 1; 0: none.
void     Restart(long fail_at = 0);
void     FailAt(long call); // from now on, counted from here
long     Calls();           // of that kind so far
void     AtCall(long call, std::function<void()> then); // what another thread does during that one, once
long     LastImage();       // which of them made the last image
uint64_t Bytes();           // device memory held now
int      Living(const char* kind = nullptr); // objects not destroyed yet: "Image", "Pipeline", ...; null: all
std::string Inventory();    // the same, as text
const std::vector<std::string>& Broken();

// An image of the presenter's in `layout`; it is not counted as living.
vk::Image PresenterImage(vk::Extent2D extent, vk::Format format, vk::ImageLayout layout);
vk::ImageView PresenterView(vk::Image image);
void      MoveTo(vk::Image image, vk::ImageLayout layout); // the presenter's own barrier

struct Push { // a dispatch, with the constants pushed for it
	std::vector<uint8_t> constants;
	uint32_t             x = 0, y = 0; // 0: as many as stand in a buffer, at `groups`
	uint64_t             groups = 0;
	struct Image {
		uint32_t w, h;
		bool     linear; // read through a sampler with a linear filter
		bool     operator==(const Image&) const = default;
	};
	std::vector<Image> images {}; // of the descriptor sets bound for it (not of pushed descriptors), in the order of their bindings
};
std::vector<Push> TakePushes(); // since the last call
std::vector<bool> TakeScaled(); // each vkCmdBlitImage since the last call: whether it read an image of the presenter's
int               Fills();      // vkCmdFillBuffer so far

// ---- 16-bit floats in shaders: a device has none until this, after Restart. A shader that uses them without is written down as broken.
void HasHalf(Libs::Graphics::GraphicContext& graphics);
// ---- The presenter has a compute queue of its own, after Restart: what such a queue cannot do, and what is made for one queue alone, is written down as broken.
void HasOwnQueue(Libs::Graphics::GraphicContext& graphics);
int  OwnQueueWaits(); // how often it was waited for until idle
void FailUsageView(int which); // the which-th view from now on that is made for a usage of its own (VkImageViewUsageCreateInfo)
int  HalfShaders(); // shaders made so far that use them

// ---- The shared timeline, one at a time
void Signal(uint64_t value);   // by the program's GPU, or by hand
void SignalInOrder(uint64_t value); // by a submission: it comes after what those before it on the queue wait for
void Await(uint64_t value);    // a submission that waits for it went in
bool AllSignalled();           // nothing on the GPU waits for it any more
bool TimelineLeft();           // the generator has looked at its value, which it does to release it in the program's place
void Uuids(uint8_t (&device)[VK_UUID_SIZE], uint8_t (&driver)[VK_UUID_SIZE]); // of this device

void Prepare(Libs::Graphics::GraphicContext& graphics); // points it to this device

} // namespace FakeVulkan
