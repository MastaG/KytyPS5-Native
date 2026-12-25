#include "graphics/picture/adapters/hud/passFinder.h"

#include <algorithm>
#include <vector>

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
	uint64_t   met  = 0; // its hash, when it is looked at for the first time
	const auto pass = passes_.Of(shader, [&](uint64_t, uint64_t hash) { return classify_(title, met = hash); }).value_or(Pass::Other);
	if (met != 0 && pass != Pass::Other) seen_.fetch_or(1u << static_cast<unsigned>(pass), std::memory_order_relaxed);
	if (met != 0 && pass != Pass::Other) found_(title, shader, met, pass); // (not under the finder's lock: it writes to the log)
	return pass;
}

} // namespace Picture::Adapters::Hud
