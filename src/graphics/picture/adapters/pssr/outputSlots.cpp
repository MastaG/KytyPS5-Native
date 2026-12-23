#include "graphics/picture/adapters/pssr/outputSlots.h"

#if defined(__linux__)
#include <algorithm>
#include <bit>

#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Pssr {

void OutputSlots::Upscaled(uint64_t id, bool compressed) {
	upscaled_[At(id)]   = id;
	compressed_[At(id)] = compressed;
}

bool OutputSlots::UpscalerRead() const {
	return std::any_of(upscaled_.begin(), upscaled_.end(), [](uint64_t id) { return id != 0; });
}

bool OutputSlots::ExposureJumped(uint64_t id, const Gpu::ControlPage& page) {
	if (upscaled_[At(id)] != id || !compressed_[At(id)] || !page.Ready()) return false;
	const float now = std::bit_cast<float>(uint32_t {*page.Table({Gpu::SetId::PssrExposure, static_cast<uint32_t>(At(id))})});
	if (!ValidExposure(now)) return false;
	const float before = last_exposure_;
	last_exposure_     = now;
	if (!ExposureJump(before, now)) return false;
	jumps_++;
	if (jumps_ <= 16 || jumps_ % 100 == 0) {
		LogJson("{\"event\":\"pssr_tonemap_bridge_reset\",\"id\":%llu,\"exposure\":[%.6g,%.6g],\"count\":%llu}", static_cast<unsigned long long>(id), before,
		        now, static_cast<unsigned long long>(jumps_));
	}
	return true;
}

bool OutputSlots::Passed(uint64_t id, bool reached, const Gpu::ControlPage& page) {
	if (!reached) return true; // (its commands may still run, or never have: the picture that the upscaler builds on is not known)
	const bool jumped = ExposureJumped(id, page);
	if (upscaled_[At(id)] == id) upscaled_[At(id)] = 0;
	if (scaled_[At(id)] == id) scaled_[At(id)] = 0;
	return jumped;
}

} // namespace Picture::Adapters::Pssr
#endif
