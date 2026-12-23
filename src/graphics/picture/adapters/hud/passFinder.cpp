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
	const auto& passes = title.framegen.without_hud;
	if (hash == 0 || !passes) return Pass::Other;
	if (hash == passes->composite || Lists(passes->other_composites, hash)) return Pass::Composite;
	return Lists(passes->hdr_composites, hash) ? Pass::HdrComposite : Pass::Other;
}

Pass HudBlendOf(const TitleProfile& title, uint64_t hash) {
	const auto& passes = title.framegen.without_hud;
	return hash != 0 && passes && Lists(passes->hdr_hud_passes, hash) ? Pass::HudBlend : Pass::Other;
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
