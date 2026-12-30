#include "graphics/picture/upscale/qssr/commandBuffers.h"

#include <algorithm>
#include <cstring>

namespace Picture::Upscale::Qssr {
namespace {
bool KYTY_SYSV_ABI NoMoreRoom(CommandBuffer* /*buffer*/, uint32_t /*dwords*/, void* asked) {
	*static_cast<bool*>(asked) = true;
	return false;
}
} // namespace

CommandBuffer EmptyCommandBuffer(uint64_t at, bool* asked) {
	auto* const from = reinterpret_cast<uint32_t*>(at);
	auto* const to   = from + kCommandBytes / sizeof(uint32_t);
	std::memset(from, 0, kCommandBytes);
	return {.bottom = from, .top = to, .up = from, .down = to, .more_room = &NoMoreRoom, .user = asked, .reserved = 0};
}

CommandBuffers::Buffer* CommandBuffers::Of(uint64_t frame) {
	const auto it = std::ranges::find_if(buffers_, [frame](const Buffer& b) { return frame != 0 && b.frame.load() == frame; });
	return it != buffers_.end() ? &*it : nullptr;
}
CommandBuffers::Buffer* CommandBuffers::Claim(uint64_t frame) {
	const auto it = std::ranges::find_if(buffers_, [](const Buffer& b) { return b.frame.load() == 0; });
	if (it == buffers_.end()) return nullptr;
	it->frame.store(frame); // (only RECORD claims, so nobody else can have taken it)
	return &*it;
}
bool CommandBuffers::Release(uint64_t frame) {
	return frame != 0 && std::ranges::any_of(buffers_, [frame](Buffer& b) {
		       uint64_t its = frame;
		       return b.frame.compare_exchange_strong(its, 0);
	       });
}
uint32_t CommandBuffers::Owed() const {
	return static_cast<uint32_t>(std::ranges::count_if(buffers_, [](const Buffer& b) { return b.frame.load() != 0; }));
}

} // namespace Picture::Upscale::Qssr
