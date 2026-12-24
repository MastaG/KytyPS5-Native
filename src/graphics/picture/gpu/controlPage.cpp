#include "graphics/picture/gpu/controlPage.h"

#if defined(__linux__)
#include "graphics/picture/base/base.h"

#include <cstring>

namespace Picture::Gpu {

uint32_t ControlPage::Place(SetId set, uint32_t i) {
	const Set& s = Get(set);
	if (i < s.count) return s.at + i * s.stride;
	// A mistake of the caller's. Past the end is another region, a program or a table the GPU is reading, and writing there stops the GPU. An
	// entry of the set's own at worst shows a wrong picture.
	static FirstFew tell {4};
	if (tell()) LogJson("{\"event\":\"error\",\"what\":\"control buffer: no such entry\",\"set\":%u,\"entry\":%u}", static_cast<unsigned>(set), i);
	return s.at + i % s.count * s.stride;
}

bool ControlPage::Open(const Options& options) {
	std::lock_guard lock(open_mutex_);
	if (Ready()) return true;
	buffer_.Keep();
	if (!buffer_.Create(kControlBytes, true)) {
		LogJson("{\"event\":\"error\",\"what\":\"control buffer\"}");
		return false;
	}
	uint8_t* const p = buffer_.Cpu();
	std::memset(p, 0, kControlBytes);
	if (options.transparent_ui_alpha_one) {
		const Set& ui   = Get(SetId::TransparentUi);
		auto*      rgba = reinterpret_cast<uint16_t*>(p + ui.at);
		for (uint32_t i = 3; i < ui.stride / 2u; i += 4) rgba[i] = 0x3c00; // half float 1.0
	}
	for (const Program& program: kPrograms) std::memcpy(p + program.at, program.words.data(), program.words.size_bytes());
	__builtin_ia32_sfence(); // out of the write-combining buffers, before anyone tells the GPU about it
	cpu_.store(p, std::memory_order_release);
	return true;
}

} // namespace Picture::Gpu
#endif
