#include "graphics/picture/adapters/composite/keepTaa.h"

#if defined(__linux__)
#include <algorithm>
#include <array>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Composite {
namespace {
using NativeUpscaler::Profiles::TitleProfile;
constexpr size_t   kMaxShaders = 4096;
constexpr size_t   kMaxLogged  = 1024; // hashes (a session of one game drew about 190)
constexpr unsigned kMaxTold    = 64;
} // namespace

KeepTaa::Listing KeepTaa::ListingOf(const TitleProfile& profile, uint64_t hash) {
	const auto on = [hash](const std::vector<uint64_t>& list) { return std::find(list.begin(), list.end(), hash) != list.end(); };
	if (hash == 0) return {};
	if (on(profile.taa_keep_taa_hashes)) return {hash, List::Both};
	if (on(profile.taa_keep_taa_hashes_hdr)) return {hash, List::HdrOnly};
	return {};
}

void KeepTaa::LogCandidate(const Use& use, uint64_t hash, List list) {
	if (hash == 0 || log_full_ || logged_.count(hash) != 0) return;
	if (logged_.size() >= kMaxLogged) {
		log_full_ = true;
		LogJson("{\"event\":\"keep_taa_candidate_log_full\",\"hashes\":%zu}", logged_.size());
		return;
	}
	logged_.insert(hash);
	LogJson("{\"event\":\"keep_taa_candidate\",\"hash\":\"%016llx\",\"shader\":\"0x%llx\",\"kind\":\"%s\",\"hdr\":%d,\"hdr_by\":\"%s\","
	        "\"listed\":\"%s\",\"taa_frame\":%llu,\"t\":%.3f}",
	        static_cast<unsigned long long>(hash), static_cast<unsigned long long>(use.shader), use.dispatch ? "dispatch" : "draw", use.hdr ? 1 : 0,
	        use.hdr_seen ? "final_pass" : "video_out", list == List::Both ? "both" : list == List::HdrOnly ? "hdr" : "no",
	        static_cast<unsigned long long>(use.taa_frame), use.now);
}

// False: the shader cannot be read now, and is asked for again at its next use.
bool KeepTaa::Find(const Use& use, const TitleProfile& profile, bool log, Listing* out) {
	// In front of the map, one small table a thread: this is asked at every full-screen draw.
	struct Entry {
		const KeepTaa* owner = nullptr;
		uint64_t       shader     = 0;
		uint32_t       generation = 0;
		Listing        listing;
	};
	thread_local std::array<Entry, 64> cache {};
	Entry&                             e = cache[((use.shader >> 8u) ^ (use.shader >> 14u)) & 63u];
	if (e.owner != this || e.shader != use.shader || e.generation != generation_.load(std::memory_order_acquire)) {
		std::lock_guard lock(mutex_);
		auto            it = shaders_.find(use.shader);
		if (it == shaders_.end()) {
			const uint64_t hash = Gpu::CodeHash64(use.shader);
			if (hash == 0 && !Gpu::NeverHashed(use.shader)) return false;
			if (shaders_.size() >= kMaxShaders) {
				shaders_.clear();
				generation_.fetch_add(1, std::memory_order_release);
			}
			it = shaders_.emplace(use.shader, ListingOf(profile, hash)).first;
			if (log) LogCandidate(use, hash, it->second.list);
		}
		e = {this, use.shader, generation_.load(std::memory_order_acquire), it->second};
	}
	*out = e.listing;
	return true;
}

void KeepTaa::Seen(const Use& use, const TitleProfile& profile, bool act, bool log) {
	if ((!act && !log) || use.shader == 0 || !profile.taa_composite_table) return;
	if (!log && profile.taa_keep_taa_hashes.empty() && profile.taa_keep_taa_hashes_hdr.empty()) return;
	Listing listing;
	if (!Find(use, profile, log, &listing) || !act) return;
	if (listing.list == List::None || (listing.list == List::HdrOnly && !use.hdr)) return;
	const double before = until_.exchange(use.now + kHoldSeconds, std::memory_order_relaxed);
	const bool   begins = before == 0 || use.now > before;
	if (begins && told_.fetch_add(1) < kMaxTold) {
		LogJson("{\"event\":\"keep_taa\",\"why\":\"post shader\",\"shader\":\"0x%llx\",\"hash\":\"%016llx\",\"list\":\"%s\"}",
		        static_cast<unsigned long long>(use.shader), static_cast<unsigned long long>(listing.hash), listing.list == List::HdrOnly ? "hdr" : "both");
	}
}

} // namespace Picture::Adapters::Composite
#endif
