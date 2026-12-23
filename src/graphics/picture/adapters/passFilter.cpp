#include "graphics/picture/adapters/passFilter.h"

#if defined(__linux__)
#include <algorithm>

namespace Picture::Adapters {
namespace {
const char* HowOften(Cut cut) {
	return cut == Cut::Every ? "every" : cut == Cut::OnceEach ? "first, and first into each display" : "first";
}
} // namespace

void PassRoles::Add(uint64_t hash, Cut cut, const char* name) {
	if (hash != 0 && Of(hash).cut == Cut::No) roles_.push_back({hash, cut, name});
}
void PassRoles::Add(const std::vector<uint64_t>& hashes, Cut cut, const char* name) {
	for (const uint64_t hash: hashes) Add(hash, cut, name);
}

PassRoles::PassRoles(const NativeUpscaler::Profiles::TitleProfile& p, uint64_t scene_pass) {
	// The passes whose images or whose picture change hands: each one of them.
	Add(p.taa_hash, Cut::Every, "taa_hash");
	Add(p.taa_upsampling_hashes, Cut::Every, "taa_upsampling_hashes");
	Add(p.taa_consumer_hash, Cut::Every, "taa_consumer_hash");
	Add(p.taa_out_consumer_hash, Cut::Every, "taa_out_consumer_hash");
	Add(p.taa_composite_hash, Cut::Every, "taa_composite_hash");
	Add(p.taa_composite_hash_hdr, Cut::Every, "taa_composite_hash_hdr");
	Add(scene_pass, Cut::Every, "pssr_scene_cs");
	Add(p.taa_consumer_hashes, Cut::Every, "taa_consumer_hashes");
	// The passes that draw the scene before its UI: frame generation copies one picture a frame.
	Add(p.taa_hl_hash, Cut::OnceEach, "taa_hl_hash");
	Add(p.taa_hl_hashes, Cut::OnceEach, "taa_hl_hashes");
	Add(p.taa_hl_hashes_hdr, Cut::OnceEach, "taa_hl_hashes_hdr");
	Add(p.taa_hl_hashes_hdr_ui, Cut::OnceA, "taa_hl_hashes_hdr_ui");
	// The passes that only have to be seen to run (taa/keepTaa.h).
	Add(p.taa_keep_taa_hashes, Cut::OnceB, "keep_taa");
	Add(p.taa_keep_taa_hashes_hdr, Cut::OnceB, "keep_taa");
}

PassRoles::Role PassRoles::Of(uint64_t hash) const {
	const auto it = std::find_if(roles_.begin(), roles_.end(), [hash](const Role& r) { return r.hash == hash; });
	return it != roles_.end() ? *it : Role {};
}

void PassFilter::Log(uint64_t shader, const PassRoles::Role& role) {
	if (role.cut == Cut::No || !tell_()) return;
	LogJson("{\"event\":\"passthrough_hook_shader\",\"shader\":\"0x%llx\",\"hash\":\"0x%016llx\",\"entry\":\"%s\",\"cut\":\"%s\"}",
	        static_cast<unsigned long long>(shader), static_cast<unsigned long long>(role.hash), role.name, HowOften(role.cut));
}

Cut PassFilter::Of(uint64_t shader) {
	if (shader == 0) return Cut::No; // (a draw without a pixel shader)
	const auto cut = cuts_.Of(shader, [this](uint64_t at, uint64_t hash) {
		const PassRoles::Role role = roles_.Of(hash);
		Log(at, role);
		return role.cut;
	});
	return cut.value_or(Cut::No);
}

DepthWrite DepthWriteOf(const uint32_t* context) {
	const uint32_t size = context[0x007], z_info = context[0x010], base = context[0x014], base_hi = context[0x01C], control = context[0x200];
	const bool     has_format = (z_info & 3u) != 0, tested_and_written = (control & 6u) == 6u;
	if (!has_format || !tested_and_written) return {};
	return {(static_cast<uint64_t>(base) << 8u) | (static_cast<uint64_t>(base_hi & 0xffu) << 40u), (size & 0x3fffu) + 1u, ((size >> 16u) & 0x3fffu) + 1u, z_info};
}

} // namespace Picture::Adapters
#endif
