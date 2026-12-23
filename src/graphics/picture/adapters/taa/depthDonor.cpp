#include "graphics/picture/adapters/taa/depthDonor.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Taa {
namespace {
constexpr uint32_t kR32Float = 22;

bool IsDepthView(const Gpu::Texture& t) {
	return !t.IsNull() && static_cast<uint32_t>(t.Format()) == kR32Float && t.Type() == Libs::Graphics::Prospero::ImageType::kColor2D &&
	       t.BaseLevel() == 0 && t.Depth() == 0 && t.BaseArray5() == 0;
}
Size SizeOf(const Gpu::Texture& t) {
	return {t.Width5() + 1u, t.Height5() + 1u};
}
uint64_t NextId() {
	static std::atomic<uint64_t> last {0};
	return last.fetch_add(1) + 1;
}
} // namespace

DepthDonor::DepthDonor(): id_(NextId()) {}

DepthDonor::Target* DepthDonor::Find(uint64_t base) {
	for (Target& t: targets_) {
		if (t.base == base) return &t;
	}
	return nullptr;
}

void DepthDonor::Wrote(uint64_t base, Size size, uint32_t z_info) {
	struct Last { // most draws write the same buffer as the one before: no lock for them
		uint64_t donor = 0, base = 0, uncounted = 0;
	};
	thread_local Last last;
	const bool        same = last.donor == id_ && last.base == base;
	if (same && ++last.uncounted < 64) return;
	std::lock_guard lock(mutex_);
	if (same) {
		if (Target* t = Find(base)) t->draws += last.uncounted;
		last.uncounted = 0;
		return;
	}
	last      = {.donor = id_, .base = base};
	Target* t = Find(base);
	if (t == nullptr) { // in place of the one not used for longest
		t = &targets_[0];
		for (Target& other: targets_) {
			if (other.order < t->order) t = &other;
		}
		*t      = {};
		t->base = base;
	}
	t->size   = size;
	t->z_info = z_info;
	t->order  = ++order_;
	t->draws++;
}

void DepthDonor::Dispatched(uint64_t shader, const uint32_t* ud, uint32_t have) {
	for (uint32_t at = 0; at + 8 <= 16; at++) {
		if ((have >> at & 0xffu) != 0xffu) continue;
		Gpu::Texture t;
		std::memcpy(t.fields, ud + at, sizeof(t.fields));
		if (!IsDepthView(t)) continue;
		std::lock_guard lock(mutex_);
		const Target*   target = Find(t.Base40());
		if (target == nullptr || target->size != SizeOf(t)) continue;
		const bool known = descriptors_.count(t.Base40()) != 0;
		if (!known && descriptors_.size() >= kMost) descriptors_.erase(descriptors_.begin());
		descriptors_[t.Base40()] = t;
		if (known) continue;
		LogJson("{\"event\":\"taa_depth\",\"donor\":\"0x%016llx\",\"ud\":%u,\"base\":\"0x%llx\",\"size\":[%u,%u],\"meta_compress\":%d,"
		        "\"z_info\":\"0x%08x\"}",
		        static_cast<unsigned long long>(Gpu::CodeHash64(shader)), at, static_cast<unsigned long long>(t.Base40()), target->size.w, target->size.h,
		        t.MetaCompress() ? 1 : 0, target->z_info);
	}
}

std::optional<Gpu::Texture> DepthDonor::For(Size color) {
	std::lock_guard lock(mutex_);
	const Target*   newest = nullptr;
	for (const Target& t: targets_) {
		if (t.base != 0 && t.size == color && (newest == nullptr || t.order > newest->order)) newest = &t;
	}
	const auto it    = newest != nullptr ? descriptors_.find(newest->base) : descriptors_.end();
	const bool found = it != descriptors_.end();
	LogChoice(color, newest, found);
	return found ? std::optional(it->second) : std::nullopt;
}

void DepthDonor::LogChoice(Size color, const Target* newest, bool found) {
	const uint64_t n = ++(found ? found_ : missing_);
	if (found ? n > 2 && n % 1800 != 0 : n > 3 && n % 600 != 0) return;
	LogJson("{\"event\":\"taa_depth\",\"%s\":%llu,\"colour\":[%u,%u],\"chosen\":\"0x%llx\",\"targets\":[%s]}", found ? "found" : "missing",
	        static_cast<unsigned long long>(n), color.w, color.h, static_cast<unsigned long long>(newest != nullptr ? newest->base : 0), TargetList().c_str());
}

std::string DepthDonor::TargetList() const {
	std::string list;
	for (const Target& t: targets_) {
		if (t.base == 0) continue;
		char one[160];
		std::snprintf(one, sizeof(one), "%s{\"base\":\"0x%llx\",\"size\":[%u,%u],\"z_info\":\"0x%08x\",\"age\":%llu,\"draws\":%llu,\"descriptor\":%d}",
		              list.empty() ? "" : ",", static_cast<unsigned long long>(t.base), t.size.w, t.size.h, t.z_info,
		              static_cast<unsigned long long>(order_ - t.order), static_cast<unsigned long long>(t.draws), descriptors_.count(t.base) != 0 ? 1 : 0);
		list += one;
	}
	return list;
}

} // namespace Picture::Adapters::Taa
