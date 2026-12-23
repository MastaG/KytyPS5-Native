// Whose guides belong to a flip, by the boundary before it on the GPU and by the display buffer that was drawn into: the way before the frame
// ledger (picture/ledger), which decides with KYTY_FRAME_LEDGER=2.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

namespace {
using Picture::Gpu::CodeHash64;
} // namespace

void FgNoteFlip(int index) {
	g_guides.Stage().FlipPassed();
	g_flip_boundary[static_cast<unsigned>(index) & 15u].store(g_last_boundary.load(std::memory_order_acquire), std::memory_order_release);
}

namespace {
uint64_t FgFlipBoundary(int index) { // (0: none known)
	return index >= 0 ? g_flip_boundary[static_cast<unsigned>(index) & 15u].load(std::memory_order_acquire) : 0;
}

// The one `address` lies in; 0: none.
uint64_t DisplayBufferAt(uint64_t address) {
	for (unsigned i = 0; i < g_disp_addr.size() && address != 0; i++) {
		const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire);
		if (a != 0 && address >= a && address < a + g_disp_size[i].load(std::memory_order_acquire)) return a;
	}
	return 0;
}
} // namespace

void FgAddDisplayBuffer(uint64_t addr, uint64_t size) {
	if (addr == 0 || size == 0) {
		return;
	}
	for (unsigned i = 0; i < g_disp_addr.size(); i++) { // (filled in order, never emptied: its entry, or the first free one)
		const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire);
		if (a != 0 && a != addr) continue;
		g_disp_size[i].store(size, std::memory_order_release);
		g_disp_addr[i].store(addr, std::memory_order_release);
		g_disp_any.store(true, std::memory_order_release);
		return;
	}
}
bool FgWatchDisplay() {
	return g_disp_any.load(std::memory_order_relaxed) && g_guides.Images().Ready();
}

bool FgDisplayRecorded() {
	const bool r          = t_fg_display_recorded;
	t_fg_display_recorded = false;
	return r;
}
bool FgNoteDisplayWrite(uint64_t target) {
	const uint64_t id = g_guides.Images().sets.Newest();
	if (target == 0 || !g_guides.Images().Ready()) {
		return false;
	}
	const uint64_t buffer = DisplayBufferAt(target);
	if (buffer == 0) {
		return false;
	}
	if (id == 0) {
		return true;
	}
	std::lock_guard  lock(g_fg_display_mutex);
	const auto r = std::find_if(g_fg_display.begin(), g_fg_display.end(), [&](const auto& e) { return e.addr == buffer || e.addr == 0; });
	if (r == g_fg_display.end()) {
		return true;
	}
	r->addr = buffer; // (filled in order, never emptied)
	if (r->n > 0 && r->ids[(r->n - 1) % 4] == id) {
		return true; // the same frame's further draws (its UI)
	}
	t_fg_display_recorded = true;
	r->ids[r->n % 4] = id;
	r->n++;
	return true;
}
// (frame generation on the PSSR route, diagnostic) The first 8 distinct shaders that draw a full-screen triangle into a registered
// video-out buffer, with the target's CB format: which final pass the HUD-less frame can come from (FgHudlessShaderMatch says
// whether the profile knows it). Ends after 8 lines; at most 64 shader addresses looked at.
void FgPssrDisplayDraw(uint64_t ps, uint64_t target, uint32_t format) {
	static std::atomic<bool> done {false};
	if (done.load(std::memory_order_relaxed) || ps == 0 || target == 0 || !g_guides.ForPackets()) return;
	if (DisplayBufferAt(target) != target) return;
	static std::mutex          m;
	static std::vector<uint64_t> seen;
	std::lock_guard            lock(m);
	if (std::find(seen.begin(), seen.end(), ps) != seen.end()) return;
	if (seen.size() >= 64) {
		done.store(true, std::memory_order_relaxed);
		return;
	}
	seen.push_back(ps);
	static unsigned logged = 0;
	const uint64_t  hash   = CodeHash64(ps);
	LogJson("{\"event\":\"pssr_display_draw\",\"hash\":\"0x%016llx\",\"format\":%u}", static_cast<unsigned long long>(hash), format);
	if (++logged >= 8) done.store(true, std::memory_order_relaxed);
}
// The image decides: the guides of the frame that drew the flipped buffer, the newest one no later than the flip
// itself (its GPU-order tag). Titles that flip the previous frame's buffer (the flip follows the next frame's TAA)
// get their own frame's guides, not the next one's; the tag alone is the fallback.
uint64_t FgFlipGuides(uint64_t buffer, int index) {
	const uint64_t tag   = FgFlipBoundary(index);
	const uint64_t limit = tag != 0 ? tag : g_last_boundary.load(std::memory_order_acquire);
	uint64_t       image = 0;
	std::lock_guard lock(g_fg_display_mutex);
	for (const auto& e: g_fg_display) {
		if (e.addr != buffer || buffer == 0) {
			continue;
		}
		for (unsigned i = 0; i < std::min(e.n, 4u); i++) {
			if (e.ids[i] <= limit && e.ids[i] > image) {
				image = e.ids[i];
			}
		}
		break;
	}
	auto& p = g_fg_pairing;
	p.flips++;
	// An image far behind the flip's own tag is stale: the title has stopped drawing this buffer in a way the watch
	// sees (PPSA03671 in play, after its menus), and its guides were recycled long ago. Asking for them
	// would stop frame generation for good; the tag stands in, as it does when there is no image.
	if (image != 0 && tag != 0 && image + 8 < tag) {
		image = 0;
		p.stale++;
	}
	p.no_tag += tag == 0 ? 1 : 0;
	p.no_image += image == 0 ? 1 : 0;
	if (image != 0 && tag != 0) {
		p.same += image == tag ? 1 : 0;
		p.earlier += image < tag ? 1 : 0;
		p.later += image > tag ? 1 : 0;
	}
	if (p.flips <= 6 || p.flips % 600 == 0) {
		LogJson("{\"event\":\"framegen_pairing\",\"flips\":%llu,\"buffer\":\"0x%llx\",\"index\":%d,\"tag\":%llu,\"image\":%llu,"
		        "\"same\":%llu,\"image_earlier\":%llu,\"image_later\":%llu,\"no_image\":%llu,\"no_tag\":%llu,\"stale\":%llu}",
		        static_cast<unsigned long long>(p.flips), static_cast<unsigned long long>(buffer), index,
		        static_cast<unsigned long long>(tag), static_cast<unsigned long long>(image), static_cast<unsigned long long>(p.same),
		        static_cast<unsigned long long>(p.earlier), static_cast<unsigned long long>(p.later),
		        static_cast<unsigned long long>(p.no_image), static_cast<unsigned long long>(p.no_tag), static_cast<unsigned long long>(p.stale));
	}
	return image != 0 ? image : tag;
}

uint32_t PassthroughHookDisplayBits(const uint64_t* cb) {
	uint64_t lo[16], hi[16];
	unsigned n = 0;
	for (unsigned i = 0; i < g_disp_addr.size(); i++) {
		if (const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire); a != 0) {
			lo[n]   = a;
			hi[n++] = a + g_disp_size[i].load(std::memory_order_acquire);
		}
	}
	uint32_t bits = 0;
	for (uint32_t c = 0; c < 8 && n != 0; c++) {
		for (unsigned k = 0; k < n && cb[c] != 0; k++) {
			if (cb[c] >= lo[k] && cb[c] < hi[k]) {
				bits |= 1u << c;
				break;
			}
		}
	}
	return bits;
}

} // namespace NativeUpscaler
