// What a command buffer that runs as the game wrote it is scanned for (KYTY_NATIVE_GPU_PASSTHROUGH), and the GPU's end marks of a frame.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

#include "graphics/picture/adapters/passFilter.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/upscale/frameWorker.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)
} // namespace

// ---- Which draws and dispatches the functions of record.h act on (adapters/passFilter.h) ----
PassRoles Frames::Roles() const { return PassRoles(title_.Profile()); }
uint32_t Frames::Hooks() {
	uint32_t m = 0;
	if (hooks_shaders_.Get([this] { return !Roles().Empty(); })) m |= kPtHookShader;
	if (choices_.Offered()) m |= kPtHookPacket;
	if (DepthTargetWanted()) m |= kPtHookDepth;
	return m;
}
void Frames::DepthNote(bool dispatch, uint64_t shader, const uint32_t* context, const uint32_t* sh) {
	if (!DepthTargetWanted()) return;
	if (dispatch) { // (its user data registers, all taken as set: one of them may name a depth image)
		if (sh != nullptr && !title_.PssrSession()) Taa().Depth().Dispatched(shader, sh + 0x240u, 0xffffu);
	} else if (context != nullptr) {
		if (const DepthWrite t = DepthWriteOf(context); t.base != 0) DepthTarget(t.base, {t.w, t.h}, t.z_info);
	}
}
uint32_t Frames::HookOf(uint64_t shader) {
	switch (filter_.Get([this] { return PassFilter(Roles()); }).Of(shader)) {
		case Cut::No: return kPtShaderNone;
		case Cut::Every: return kPtShaderCut;
		case Cut::OnceA: return kPtShaderOnce;
		case Cut::OnceB: return kPtShaderOnceB;
		case Cut::OnceEach: return kPtShaderHl;
		case Cut::ForTone: return choices_.Now().tone_curve != Control::ToneCurve::Game ? kPtShaderCut : kPtShaderNone;
	}
	return kPtShaderNone;
}
bool Frames::WaitsFor(uint64_t packet) {
	// As TakeBoundary and SkipDispatch find them: a snapshot's packet, the invocation's other FSR3 jobs, the TAA
	// output consumer's packet.
	if (!waits_.load(std::memory_order_acquire)) return false;
	const std::lock_guard lock(mutex_); // (no line of the log is made here)
	if (consumer_taa_ != nullptr && consumer_taa_->packet == packet) {
		return true;
	}
	if (std::any_of(strays_.begin(), strays_.end(), [&](const Stray& s) { return s.packet == packet; })) return true;
	return std::any_of(pending_.begin(), pending_.end(), [&](const auto& s) {
		return s->packet == packet || s->job_packets[0] == packet || s->job_packets[1] == packet || s->job_packets[2] == packet;
	});
}

bool Frames::StartsEarly() const {
	return upscaler_.Pipelining().early_start && upscaler_.Pipelining().prerecord && !title_.PssrSession();
}

bool Frames::Gated(uint64_t id) const {
	const auto f = flight_.Worker().Find(id);
	return f != nullptr && f->gated;
}

void Frames::Submitted(uint64_t id, OwnedFd fence) {
	if (StartsEarly()) flight_.Worker().Submitted(id, std::move(fence));
}

} // namespace Picture::Run
