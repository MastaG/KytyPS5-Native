#include "graphics/picture/adapters/passFilter.h"

#if defined(__linux__)
#include <algorithm>

namespace Picture::Adapters {
namespace {
const char* HowOften(Cut cut) {
	return cut == Cut::Every ? "every" : cut == Cut::ForTone ? "every, with another tone curve" : cut == Cut::OnceEach ? "first, and first into each display" : "first";
}
} // namespace

void PassRoles::Add(uint64_t hash, Cut cut, const char* name) {
	if (hash != 0 && Of(hash).cut == Cut::No) roles_.push_back({hash, cut, name});
}
void PassRoles::Add(const std::vector<uint64_t>& hashes, Cut cut, const char* name) {
	for (const uint64_t hash: hashes) Add(hash, cut, name);
}

PassRoles::PassRoles(const Facts::TitleProfile& p) {
	// The passes whose images or whose picture change hands: each one of them.
	if (p.taa) {
		Add(p.taa->shader, Cut::Every, "taa");
		Add(p.taa->upscaling_shaders, Cut::Every, "taa, upscaling");
		Add(p.taa->readers, Cut::Every, "taa, reader");
		if (p.taa->converter) Add(p.taa->converter->shader, Cut::Every, "taa, converter");
	}
	if (p.last_pass) {
		Add(p.last_pass->sdr.shader, Cut::Every, "last pass");
		if (p.last_pass->hdr) Add(p.last_pass->hdr->shader, Cut::Every, "last pass, HDR");
		Add(p.last_pass->effects.shader, Cut::Every, "effects");
	}
	Add(p.pssr.scene_pass.shader_hash, Cut::Every, "pssr scene");
	if (p.tone) Add(p.tone->shader, Cut::ForTone, "tone table");
	// The passes that draw the scene before its UI: frame generation copies one picture a frame.
	if (const auto& hud = p.framegen.without_hud) {
		Add(hud->composite, Cut::OnceEach, "without hud");
		Add(hud->other_composites, Cut::OnceEach, "without hud, other size");
		Add(hud->hdr_composites, Cut::OnceEach, "without hud, HDR");
		Add(hud->hdr_hud_passes, Cut::OnceA, "hud pass, HDR");
	}
	// The passes that only have to be seen to run (taa/keepTaa.h).
	if (p.last_pass) {
		Add(p.last_pass->keep_taa, Cut::OnceB, "keep_taa");
		Add(p.last_pass->keep_taa_hdr, Cut::OnceB, "keep_taa");
	}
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
