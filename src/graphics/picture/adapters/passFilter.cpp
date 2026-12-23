#include "graphics/picture/adapters/passFilter.h"

#if defined(__linux__)
#include <algorithm>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters {
namespace {
constexpr size_t   kMaxShaders = 4096;
constexpr unsigned kMaxTold    = 32;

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
	// The passes that only have to be seen to run (composite/keepTaa.h).
	Add(p.taa_keep_taa_hashes, Cut::OnceB, "keep_taa");
	Add(p.taa_keep_taa_hashes_hdr, Cut::OnceB, "keep_taa");
}

PassRoles::Role PassRoles::Of(uint64_t hash) const {
	const auto it = std::find_if(roles_.begin(), roles_.end(), [hash](const Role& r) { return r.hash == hash; });
	return it != roles_.end() ? *it : Role {};
}

void PassFilter::Log(uint64_t shader, const PassRoles::Role& role) {
	if (role.cut == Cut::No || told_ >= kMaxTold) return;
	told_++;
	LogJson("{\"event\":\"passthrough_hook_shader\",\"shader\":\"0x%llx\",\"hash\":\"0x%016llx\",\"entry\":\"%s\",\"cut\":\"%s\"}",
	        static_cast<unsigned long long>(shader), static_cast<unsigned long long>(role.hash), role.name, HowOften(role.cut));
}

Cut PassFilter::Of(uint64_t shader) {
	if (shader == 0) return Cut::No;
	struct Entry { // a small table a thread, in front of the map
		const PassFilter* owner      = nullptr;
		uint64_t          shader     = 0;
		uint32_t          generation = 0;
		Cut               cut        = Cut::No;
	};
	thread_local std::array<Entry, 64> cache {};
	Entry&                             e = cache[(shader >> 8u) & 63u];
	if (e.owner == this && e.shader == shader && e.generation == generation_.load(std::memory_order_acquire)) return e.cut;

	std::lock_guard lock(mutex_);
	auto            it = shaders_.find(shader);
	if (it == shaders_.end()) {
		const uint64_t hash = Gpu::CodeHash64(shader);
		if (hash == 0) return Cut::No;
		if (shaders_.size() >= kMaxShaders) {
			shaders_.clear();
			generation_.fetch_add(1, std::memory_order_acq_rel);
		}
		const PassRoles::Role role = roles_.Of(hash);
		it                         = shaders_.emplace(shader, role.cut).first;
		Log(shader, role);
	}
	e = {this, shader, generation_.load(std::memory_order_acquire), it->second};
	return it->second;
}

DepthWrite DepthWriteOf(const uint32_t* context) {
	const uint32_t size = context[0x007], z_info = context[0x010], base = context[0x014], base_hi = context[0x01C], control = context[0x200];
	const bool     has_format = (z_info & 3u) != 0, tested_and_written = (control & 6u) == 6u;
	if (!has_format || !tested_and_written) return {};
	return {(static_cast<uint64_t>(base) << 8u) | (static_cast<uint64_t>(base_hi & 0xffu) << 40u), (size & 0x3fffu) + 1u, ((size >> 16u) & 0x3fffu) + 1u, z_info};
}

} // namespace Picture::Adapters
#endif
