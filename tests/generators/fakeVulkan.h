// A Vulkan device that does nothing but keep books: what lives and how much memory it has, which layout each image is in, what was pushed and
// dispatched. It breaks no command off: a wrong one is written down (Broken). For the generators' tests, which run the real generators and the
// real FidelityFX over it. One thread, one queue; a command counts as done when it is recorded.
#pragma once
#include "graphics/host_gpu/graphicContext.h"

#include <cstdint>
#include <string>
#include <vector>

namespace FakeVulkan {

// A new device. `fail_at`: that call of all that make something or take memory fails, counted from 1; 0: none.
void     Restart(long fail_at = 0);
void     FailAt(long call); // from now on, counted from here
long     Calls();           // of that kind so far
long     LastImage();       // which of them made the last image
uint64_t Bytes();           // device memory held now
int      Living(const char* kind = nullptr); // objects not destroyed yet: "Image", "Pipeline", ...; null: all
std::string Inventory();    // the same, as text
const std::vector<std::string>& Broken();

// An image of the presenter's in `layout`; it is not counted as living.
vk::Image PresenterImage(vk::Extent2D extent, vk::Format format, vk::ImageLayout layout);
void      MoveTo(vk::Image image, vk::ImageLayout layout); // the presenter's own barrier

struct Push { // a dispatch, with the constants pushed for it
	std::vector<uint8_t> constants;
	uint32_t             x = 0, y = 0;
};
std::vector<Push> TakePushes(); // since the last call
int               Fills();      // vkCmdFillBuffer so far

void Prepare(Libs::Graphics::GraphicContext& graphics); // points it to this device

} // namespace FakeVulkan
