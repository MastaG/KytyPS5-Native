#include "graphics/picture/adapters/taa/keepTaa.h"

#include <algorithm>

#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Taa {
namespace {
constexpr double   kHoldSeconds = 0.12; // 3 or 4 frames at 30 a second: a pass may miss one
constexpr size_t   kMostLogged  = 1024;
constexpr unsigned kMostTold    = 64;

bool In(const std::vector<uint64_t>& list, uint64_t hash) {
	return std::find(list.begin(), list.end(), hash) != list.end();
}
} // namespace

KeepTaa::Listing KeepTaa::ListingOf(uint64_t hash) const {
	if (hash == 0) return {};
	if (In(rules_.passes, hash)) return {hash, List::Both};
	if (In(rules_.hdr_passes, hash)) return {hash, List::Hdr};
	return {};
}

void KeepTaa::LogCandidate(uint64_t shader, uint64_t hash, List list, bool dispatch, const Now& now, LogLater& say) {
	std::lock_guard lock(log_mutex_);
	if (hash == 0 || log_full_ || logged_.count(hash) != 0) return;
	if (logged_.size() >= kMostLogged) {
		log_full_ = true;
		say("{\"event\":\"keep_taa_candidate_log_full\",\"hashes\":%zu}", logged_.size());
		return;
	}
	logged_.insert(hash);
	say("{\"event\":\"keep_taa_candidate\",\"hash\":\"%016llx\",\"shader\":\"0x%llx\",\"kind\":\"%s\",\"hdr\":%d,\"hdr_by\":\"%s\","
	    "\"listed\":\"%s\",\"taa_frame\":%llu,\"t\":%.3f}",
	    static_cast<unsigned long long>(hash), static_cast<unsigned long long>(shader), dispatch ? "dispatch" : "draw", now.hdr ? 1 : 0,
	    now.hdr_from_pass ? "final_pass" : "video_out", list == List::Both ? "both" : list == List::Hdr ? "hdr" : "no",
	    static_cast<unsigned long long>(now.taa_runs), MonoSec());
}

void KeepTaa::Saw(uint64_t shader, bool dispatch, const Now& now) {
	if (shader == 0 || !Watching()) return;
	LogLater   say;
	const auto listing = listings_.Of(shader, [&](uint64_t address, uint64_t hash) {
		const Listing l = ListingOf(hash);
		if (rules_.log) LogCandidate(address, hash, l.list, dispatch, now, say);
		return l;
	});
	if (!rules_.by_pass || !listing || listing->list == List::None || (listing->list == List::Hdr && !now.hdr)) return;
	const double time  = MonoSec();
	const double until = until_.exchange(time + kHoldSeconds, std::memory_order_relaxed);
	if (time <= until || told_.fetch_add(1) >= kMostTold) return; // (it goes on)
	LogJson("{\"event\":\"keep_taa\",\"why\":\"post shader\",\"shader\":\"0x%llx\",\"hash\":\"%016llx\",\"list\":\"%s\"}",
	        static_cast<unsigned long long>(shader), static_cast<unsigned long long>(listing->hash), listing->list == List::Hdr ? "hdr" : "both");
}

bool KeepTaa::NextFrame() const {
	return rules_.always || (rules_.by_pass && MonoSec() < until_.load(std::memory_order_relaxed));
}

} // namespace Picture::Adapters::Taa
