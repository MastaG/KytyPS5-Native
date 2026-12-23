#include "graphics/picture/adapters/hud/passFinder.h"

#include <algorithm>
#include <vector>

#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Hud {
namespace {
bool Lists(const std::vector<uint64_t>& hashes, uint64_t hash) {
	return std::find(hashes.begin(), hashes.end(), hash) != hashes.end();
}
} // namespace

Pass CompositeOf(const TitleProfile& title, uint64_t hash) {
	if (hash == 0 || title.taa_hl_hash == 0) return Pass::Other;
	if (hash == title.taa_hl_hash || Lists(title.taa_hl_hashes, hash)) return Pass::Composite;
	return Lists(title.taa_hl_hashes_hdr, hash) ? Pass::HdrComposite : Pass::Other;
}

Pass HudBlendOf(const TitleProfile& title, uint64_t hash) {
	return hash != 0 && Lists(title.taa_hl_hashes_hdr_ui, hash) ? Pass::HudBlend : Pass::Other;
}

Pass PassFinder::Of(const TitleProfile& title, uint64_t shader) {
	if (shader == 0) return Pass::Other;
	{
		std::lock_guard lock(mutex_);
		if (const auto it = known_.find(shader); it != known_.end()) return it->second;
	}
	const uint64_t hash = Gpu::CodeHash64(shader);
	if (hash == 0 && !Gpu::NeverHashed(shader)) return Pass::Other;
	const Pass pass = classify_(title, hash);
	{
		std::lock_guard lock(mutex_);
		if (known_.size() >= kMost) known_.clear();
		if (!known_.emplace(shader, pass).second) return pass; // (another thread was faster, and logs it)
	}
	if (pass != Pass::Other) found_(title, shader, hash, pass);
	return pass;
}

} // namespace Picture::Adapters::Hud
