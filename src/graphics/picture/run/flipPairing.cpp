#include "graphics/picture/run/flipPairing.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/run/guides.h"

namespace Picture::Run {

namespace {
unsigned long long Ull(uint64_t v) {
	return v;
}
} // namespace

void FlipPairing::AddBuffer(uint64_t address, uint64_t size) {
	if (address == 0 || size == 0) return;
	for (Buffer& b: buffers_) { // (filled in order, never emptied: its entry, or the first free one)
		const uint64_t a = b.address.load(std::memory_order_acquire);
		if (a != 0 && a != address) continue;
		b.size.store(size, std::memory_order_release);
		b.address.store(address, std::memory_order_release);
		any_.store(true, std::memory_order_release);
		return;
	}
}
uint64_t FlipPairing::BufferAt(uint64_t address) const {
	if (address == 0) return 0;
	for (const Buffer& b: buffers_) {
		const uint64_t a = b.address.load(std::memory_order_acquire);
		if (a == 0) break; // (filled in order)
		if (address >= a && address < a + b.size.load(std::memory_order_acquire)) return a;
	}
	return 0;
}
uint32_t FlipPairing::InDisplay(const uint64_t (&targets)[8]) const {
	uint32_t bits = 0;
	for (uint32_t i = 0; i < 8; i++) bits |= BufferAt(targets[i]) != 0 ? 1u << i : 0u;
	return bits;
}

void FlipPairing::FramePassed(uint64_t frame) {
	uint64_t last = passed_.load(std::memory_order_relaxed);
	while (frame > last && !passed_.compare_exchange_weak(last, frame, std::memory_order_acq_rel)) {}
}
void FlipPairing::FlipPassed(int index) {
	flips_.fetch_add(1, std::memory_order_relaxed);
	guides_.Stage().FlipPassed();
	at_flip_[static_cast<unsigned>(index) % kBuffers].store(Passed(), std::memory_order_release);
}

FlipPairing::Drawn FlipPairing::DrawInto(uint64_t target) {
	const uint64_t frame = guides_.Images().sets.Newest();
	if (target == 0 || !guides_.Images().Ready()) return {};
	const uint64_t buffer = BufferAt(target);
	if (buffer == 0) return {};
	if (frame == 0) return {.display = true};
	std::lock_guard lock(mutex_);
	const auto      h = std::find_if(holds_.begin(), holds_.end(), [&](const Holds& e) { return e.address == buffer || e.address == 0; });
	if (h == holds_.end()) return {.display = true};
	h->address = buffer; // (filled in order, never emptied)
	if (h->n > 0 && h->frames[(h->n - 1) % h->frames.size()] == frame) return {.display = true}; // the same frame's further draws (its UI)
	h->frames[h->n % h->frames.size()] = frame;
	h->n++;
	return {.display = true, .noted = true};
}

uint64_t FlipPairing::FrameOf(uint64_t buffer, int index) {
	const uint64_t tag   = index >= 0 ? at_flip_[static_cast<unsigned>(index) % kBuffers].load(std::memory_order_acquire) : 0; // (0: none known)
	const uint64_t limit = tag != 0 ? tag : Passed();
	uint64_t       image = 0;
	const QuietLock lock(mutex_);
	for (const Holds& h: holds_) {
		if (h.address != buffer || buffer == 0) continue;
		for (const uint64_t frame: h.frames) { // (0 where there has been none yet)
			if (frame <= limit) image = std::max(image, frame);
		}
		break;
	}
	counts_.flips++;
	// An image far behind the flip's own tag is stale: the title has stopped drawing this buffer in a way the watch
	// sees (PPSA03671 in play, after its menus), and its guides were recycled long ago. Asking for them
	// would stop frame generation for good; the tag stands in, as it does when there is no image.
	if (image != 0 && tag != 0 && image + 8 < tag) {
		image = 0;
		counts_.stale++;
	}
	counts_.no_tag += tag == 0 ? 1 : 0;
	counts_.no_image += image == 0 ? 1 : 0;
	if (image != 0 && tag != 0) {
		counts_.same += image == tag ? 1 : 0;
		counts_.earlier += image < tag ? 1 : 0;
		counts_.later += image > tag ? 1 : 0;
	}
	if (counts_.flips <= 6 || counts_.flips % 600 == 0) Log(buffer, index, tag, image);
	return image != 0 ? image : tag;
}
void FlipPairing::Log(uint64_t buffer, int index, uint64_t tag, uint64_t image) const {
	const Counts& c = counts_;
	LogJson("{\"event\":\"framegen_pairing\",\"flips\":%llu,\"buffer\":\"0x%llx\",\"index\":%d,\"tag\":%llu,\"image\":%llu,"
	        "\"same\":%llu,\"image_earlier\":%llu,\"image_later\":%llu,\"no_image\":%llu,\"no_tag\":%llu,\"stale\":%llu}",
	        Ull(c.flips), Ull(buffer), index, Ull(tag), Ull(image), Ull(c.same), Ull(c.earlier), Ull(c.later), Ull(c.no_image), Ull(c.no_tag), Ull(c.stale));
}

void FlipPairing::LogDisplayPass(uint64_t shader, uint64_t target, uint32_t format) {
	PassLog& log = pass_log_;
	if (log.done.load(std::memory_order_relaxed) || shader == 0 || target == 0 || !guides_.ForPackets()) return;
	if (BufferAt(target) != target) return;
	const QuietLock lock(log.mutex);
	if (std::find(log.seen.begin(), log.seen.end(), shader) != log.seen.end()) return;
	if (log.seen.size() >= 64) {
		log.done.store(true, std::memory_order_relaxed);
		return;
	}
	log.seen.push_back(shader);
	LogJson("{\"event\":\"pssr_display_draw\",\"hash\":\"0x%016llx\",\"format\":%u}", Ull(Gpu::CodeHash64(shader)), format);
	if (++log.logged >= 8) log.done.store(true, std::memory_order_relaxed);
}

} // namespace Picture::Run
