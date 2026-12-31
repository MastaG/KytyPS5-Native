// A translation whose commands never get to the GPU: what it has done with the game's frames is undone, and when the same buffer is translated once more it
// finds them as the first time.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/inFlight.h"
#include "graphics/picture/run/written.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/sharedImages.h"

namespace Picture::Run {

// Round every change of what the last pass gets from its TAA. Under the frames' lock.
Frames::LastPassChange::LastPassChange(Frames& frames, WrittenNow written): frames_(frames), written_(written) {
	if (!written_) return;
	if (auto& kept = written_->last_pass; !kept) {
		kept = {.handover = frames_.handover_.Now(), .other = frames_.other_pass_};
	} else if (kept->turn != frames_.handover_.Turn()) {
		kept->shared = true;
	}
}
Frames::LastPassChange::~LastPassChange() {
	if (written_) written_->last_pass->turn = frames_.handover_.Turn();
}

// A run of the TAA that was captured by a translation which was thrown away: that frame is used again, for a second reading would find another time and jitter.
bool Frames::CapturedBefore(uint64_t packet, WrittenNow written) {
	if (!taken_back_.load(std::memory_order_relaxed)) return false;
	const auto is = [packet](const FramePtr& s) { return s != nullptr && s->again && s->run_packet == packet; };
	FramePtr   s;
	{
		const QuietLock lock(mutex_);
		const auto      it = std::find_if(pending_.begin(), pending_.end(), is);
		s                  = it != pending_.end() ? *it : is(consumer_taa_) ? consumer_taa_ : nullptr;
		if (s == nullptr) return false;
		s->again = false;
		if (written) written->runs.push_back(s);
	}
	NoteRun(s->n.render, true, written);
	return true;
}

// One of its frames: nobody waits for it any more, and it waits for its pass again.
void Frames::TakeBack(Written::Taken& taken) {
	const auto owed = taken.id != 0 ? flight_.Worker().Withdraw(taken.id) : nullptr;
	if (owed != nullptr) {
		const Frame& s = InFlight::Captured(*owed);
		guides_.Withdraw(s.fg_set, taken.id);
		dumps_.TakeBack(s.dump);
		if (s.gated) withdrawn_.push_back(taken.id);
		if (taken.before != nullptr) taken.before->n.reset |= s.n.reset; // (MissedFrames says it once)
	}
	packet_outputs_.Withdraw(taken.id);
	if (taken.id != 0) {
		calls_in_frame_.TakenBack(taken.id);
		upscaler_.TakeUseBack(Upscale::ImageWork::Frame, taken.id);
	} else {
		upscaler_.TakeUseBack(Upscale::ImageWork::EarlyCopies, taken.before->id);
	}
	const bool counted_here = taken.before == nullptr || taken.before->for_last_pass; // (else the frame has had its number since it was captured, and keeps it)
	if (counted_here && taken.id != 0 && sequence_ == taken.id) sequence_--; // (it gets the same number again: a gap would be a missed frame to frame generation)
	if (taken.before == nullptr) return;
	taken.before->again = true;
	if (taken.before->job_packets[0] != 0) calls_.fetch_add(1, std::memory_order_release);
	pending_.push_front(std::move(taken.before));
}
void Frames::TakeBack(Written& written) {
	const QuietLock lock(mutex_);
	for (auto it = written.frames.rbegin(); it != written.frames.rend(); ++it) TakeBack(*it);
	for (const uint64_t id: written.effects_draws) upscaler_.TakeUseBack(Upscale::ImageWork::EffectsDraw, id);
	strays_.insert(strays_.end(), written.strays.begin(), written.strays.end());
	FramesWait();
	for (const auto& s: written.runs) {
		if (s == consumer_taa_ || std::find(pending_.begin(), pending_.end(), s) != pending_.end()) s->again = true; // (not taken yet)
	}
	if (const auto& last_pass = written.last_pass; last_pass && !last_pass->shared && last_pass->turn == handover_.Turn()) {
		handover_.PutBack(last_pass->handover);
		other_pass_ = last_pass->other;
	}
	if (written.packets) packets_.PutBack(*written.packets);
	taken_back_ = true;
	if (told_.taken_back()) {
		LogJson("{\"event\":\"translation_taken_back\",\"frames\":%zu,\"runs\":%zu,\"first\":%llu}", written.frames.size(), written.runs.size(),
		        static_cast<unsigned long long>(written.frames.empty() ? 0 : written.frames.front().id));
	}
}
// No other translation of the buffer comes. The game's passes in it run as the game wrote them, or not at all: its frames are over.
void Frames::BufferEnds() {
	if (!taken_back_.load(std::memory_order_relaxed)) return;
	const QuietLock lock(mutex_);
	std::erase_if(pending_, [](const FramePtr& s) { return s->again; });
	if (consumer_taa_ != nullptr && consumer_taa_->again) consumer_taa_ = nullptr;
	FramesWait();
	if (!withdrawn_.empty()) history_ends_ = true;
	withdrawn_.clear();
	calls_in_frame_.BufferEnds();
	taken_back_ = false;
}

} // namespace Picture::Run
