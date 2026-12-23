// What a command buffer that runs as the game wrote it is scanned for (KYTY_NATIVE_GPU_PASSTHROUGH), and the GPU's end marks of a frame.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/passFilter.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/run/pssrRoute.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/upscale/frameWorker.h"

namespace NativeUpscaler {

// ---- KYTY_NATIVE_GPU_PASSTHROUGH: which draws and dispatches the functions of nativeUpscaler.h act on (picture/adapters/passFilter.h) ----
uint32_t PassthroughHookMask() {
	static const bool by_shader = !PassRoles(Prof()).Empty();
	uint32_t          m         = 0;
	if (by_shader) m |= kPtHookShader;
	if (FgWatchDisplay()) m |= kPtHookDisplay; // (not for FgPssrDisplayDraw, eight log lines)
	if (Enabled()) m |= kPtHookPacket;
	if (DepthTargetWanted()) m |= kPtHookDepth;
	return m;
}
void PassthroughDepthNote(bool dispatch, uint64_t shader, const uint32_t* ctx, const uint32_t* sh) {
	if (!DepthTargetWanted()) return;
	if (dispatch) { // (its user data registers, all taken as set: one of them may name a depth image)
		if (sh != nullptr && !PssrSession()) DepthDonorScan(shader, sh + 0x240u, 0xffffu);
	} else if (ctx != nullptr) {
		if (const DepthWrite t = DepthWriteOf(ctx); t.base != 0) NoteDepthTarget(t.base, t.w, t.h, t.z_info);
	}
}
uint32_t PassthroughHookShader(uint64_t addr) {
	static PassFilter filter {PassRoles(Prof())};
	switch (filter.Of(addr)) {
		case Cut::No: return kPtShaderNone;
		case Cut::Every: return kPtShaderCut;
		case Cut::OnceA: return kPtShaderOnce;
		case Cut::OnceB: return kPtShaderOnceB;
		case Cut::OnceEach: return kPtShaderHl;
	}
	return kPtShaderNone;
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
bool PassthroughHookPacket(uint64_t packet) {
	// As TakeBoundary and SkipFsr3Dispatch find them: a snapshot's packet, the invocation's other FSR3 jobs, the TAA
	// output consumer's packet.
	std::lock_guard guard(g_mutex);
	if (g_consumer_taa != nullptr && g_consumer_taa->packet == packet) {
		return true;
	}
	return std::any_of(g_pending.begin(), g_pending.end(), [&](const auto& s) {
		return s->packet == packet || s->job_packets[0] == packet || s->job_packets[1] == packet || s->job_packets[2] == packet;
	});
}

void GpuComplete(uint64_t id, bool reached) {
	if (reached) { // (tracker thread, in GPU order with the flips: FgNoteFlip)
		uint64_t last = g_last_boundary.load(std::memory_order_relaxed);
		while (id > last && !g_last_boundary.compare_exchange_weak(last, id, std::memory_order_acq_rel)) {}
	}
	g_worker.InputsDone(id, reached);
}

bool EarlyStartWanted() {
	return g_pipelining.early_start && g_pipelining.prerecord && !PssrSession();
}

bool BoundaryGated(uint64_t id) {
	const auto f = g_worker.Find(id);
	return f != nullptr && f->gated;
}

void BoundarySubmitted(uint64_t id, int fence_fd) {
	Picture::OwnedFd fence(fence_fd);
	if (EarlyStartWanted()) g_worker.Submitted(id, std::move(fence));
}

} // namespace NativeUpscaler
