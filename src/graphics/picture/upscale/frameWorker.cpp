#include "graphics/picture/upscale/frameWorker.h"

#if defined(__linux__)
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include <poll.h>
#include <sched.h>

#include "graphics/picture/base/base.h"
#include "graphics/picture/memory/keptForGpu.h"
#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Upscale {
namespace {
constexpr std::chrono::milliseconds kLook {100}; // how often a stop is looked for when there are no frames
constexpr int                       kNoteMs    = 20; // the note follows a submission within a fraction of a millisecond
constexpr int                       kPriority  = 15; // as the helper's own frame loop (KYTY_HLX_RT)

uint32_t SlotOf(uint64_t id) {
	return static_cast<uint32_t>(id % Gpu::kSlots);
}
unsigned long long Printed(uint64_t v) {
	return v;
}
bool WorthALine(uint64_t count) { // the first two, then one a minute or so
	return count <= 2 || count % 3000 == 0;
}

// The worker hands the GPU its next work: late by a scheduler's turn, the GPU stands idle. What it starts stays normal.
void MakeRealtime() {
	sched_param p {};
	p.sched_priority = kPriority;
	const int r      = sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &p);
	std::fprintf(stderr, "[native upscaler] KYTY_HLX_RT: hand-off worker %s\n", r == 0 ? "SCHED_FIFO 15" : std::strerror(errno));
}
} // namespace

// ---- What it is told ----

void FrameWorker::Start() {
	std::call_once(started_, [this] {
		std::thread([this] {
			if (realtime_) MakeRealtime();
			for (;;) Turn(kLook);
		}).detach();
	});
}

void FrameWorker::Queue(Work work) {
	{
		std::lock_guard lock(work_mutex_);
		work_.push_back(std::move(work));
	}
	work_added_.notify_one();
}

void FrameWorker::Owe(std::shared_ptr<OwedFrame> frame) {
	const uint64_t id        = frame->id;
	const bool     prerecord = pipelining_.prerecord && frame->pipelining && frame->gated && takes_prepared_.load(std::memory_order_relaxed);
	std::optional<uint64_t> overrun;
	{
		std::lock_guard lock(owed_mutex_);
		// (one that was given up stays in the list until the worker gets to it, which may be busy with another: it is not counted, nor named again)
		const auto waited_for = [](const auto& o) { return !o.second.given_up; };
		if (std::count_if(owed_.begin(), owed_.end(), waited_for) >= static_cast<std::ptrdiff_t>(Gpu::kSlots)) {
			const auto oldest       = std::find_if(owed_.begin(), owed_.end(), waited_for);
			oldest->second.given_up = true;
			overrun                 = oldest->first;
		}
		if (frame->late_reader) readers_[SlotOf(id)] = {.id = id};
		owed_[id] = {.frame = std::move(frame)};
	}
	if (overrun) Queue({.id = *overrun, .kind = Kind::NotReached, .fence = {}});
	if (prerecord) Queue({.id = id, .kind = Kind::Recorded, .fence = {}});
}

std::shared_ptr<const OwedFrame> FrameWorker::Withdraw(uint64_t id) {
	std::shared_ptr<const OwedFrame> frame;
	{
		std::lock_guard lock(owed_mutex_);
		if (LateReader& r = readers_[SlotOf(id)]; r.id == id) r = {};
		const auto it = owed_.find(id); // (the worker holds on to a frame in this list only between Submitted and the end of its turn)
		if (it == owed_.end()) return nullptr;
		frame = std::move(it->second.frame);
		owed_.erase(it);
	}
	if (frame->gated) Queue({.id = id, .kind = Kind::Withdrawn, .fence = {}, .withdrawn = frame}); // (what the server has recorded for it goes)
	return frame;
}

void FrameWorker::InputsDone(uint64_t id, bool reached) {
	Queue({.id = id, .kind = reached ? Kind::InputsDone : Kind::NotReached, .fence = {}});
}

void FrameWorker::Submitted(uint64_t id, OwnedFd fence) {
	if (pipelining_.early_start && fence) Queue({.id = id, .kind = Kind::Submitted, .fence = std::move(fence)});
}

void FrameWorker::ReaderPassed(uint64_t id, bool reached) {
	const uint32_t  run = session_.Now().generation;
	std::lock_guard lock(owed_mutex_);
	if (reached) {
		for (LateReader& r: readers_) {
			if (r.id == id || (r.given_up_in != 0 && r.id < id)) r = {};
		}
	} else if (LateReader& r = readers_[SlotOf(id)]; r.id == id && r.given_up_in == 0) { // (else GiveUpWaiting was first: it may still read that run's images)
		r.given_up_in = run;
	}
}

std::shared_ptr<const OwedFrame> FrameWorker::Find(uint64_t id) const {
	std::lock_guard lock(owed_mutex_);
	const auto      it = owed_.find(id);
	return it != owed_.end() ? it->second.frame : nullptr;
}

bool FrameWorker::SlotRead(uint64_t id) const {
	std::lock_guard lock(owed_mutex_);
	return readers_[SlotOf(id)].id != 0;
}

bool FrameWorker::Reads(uint64_t id) const {
	std::lock_guard lock(owed_mutex_);
	return readers_[SlotOf(id)].id == id;
}

ImageUse FrameWorker::ImagesUse() const {
	const uint32_t  run = session_.Now().generation;
	std::lock_guard lock(owed_mutex_);
	if (std::any_of(owed_.begin(), owed_.end(), [](const auto& o) { return o.second.frame->gated; })) return ImageUse::Frames;
	ImageUse use = given_up_in_ == run ? ImageUse::Unknown : ImageUse::None;
	for (const LateReader& r: readers_) {
		if (r.id != 0 && r.given_up_in == 0) return ImageUse::Read;
		if (r.given_up_in == run) use = ImageUse::Unknown;
	}
	return use;
}

// ---- What it does ----

std::optional<FrameWorker::Work> FrameWorker::Next(std::chrono::milliseconds wait) {
	std::unique_lock lock(work_mutex_);
	if (!work_added_.wait_for(lock, wait, [this] { return !work_.empty(); })) return std::nullopt;
	Work w = std::move(work_.front());
	work_.pop_front();
	return w;
}

void FrameWorker::Turn(std::chrono::milliseconds wait) {
	auto work = Next(wait);
	if (session_.Now().phase != Phase::Draining) {
		stop_waits_since_.reset();
	} else if (!stop_waits_since_) {
		stop_waits_since_ = MonoSec();
	} else if (MonoSec() - *stop_waits_since_ > Memory::kMarkSec) {
		GiveUpWaiting();
	}
	hooks_.between_frames();
	HelperLink* const link = session_.Link();
	const bool        takes_prepared = link != nullptr && link->TakesPrepared();
	if (!takes_prepared_.exchange(takes_prepared) && takes_prepared) {
		LogJson("{\"event\":\"hlx_pipelining_ready\",\"prerecord\":%d,\"early_release\":%d,\"early_start\":%d}", pipelining_.prerecord ? 1 : 0,
		        pipelining_.early_release ? 1 : 0, pipelining_.early_start && link->TakesFence() ? 1 : 0);
	}
	if (!work) return;
	switch (work->kind) {
		case Kind::InputsDone: Finish(work->id, true, link); break;
		case Kind::NotReached: Finish(work->id, false, link); break;
		case Kind::Recorded:
			if (link != nullptr) Prerecord(work->id, *link);
			break;
		case Kind::Submitted:
			if (link != nullptr) StartEarly(*work, *link);
			break;
		case Kind::Withdrawn:
			if (link != nullptr && link->Prepared(work->id)) link->DropPrepared();
			hooks_.withdrawn(*work->withdrawn);
			break;
	}
}

// The end marks of what a stop still waits for are so late that they will not come. The frames keep the game's picture, should the GPU get to them
// after all, and the stop goes on.
void FrameWorker::GiveUpWaiting() {
	const uint32_t        run = session_.Now().generation;
	std::vector<uint64_t> frames, readers;
	{
		std::lock_guard lock(owed_mutex_);
		for (const auto& [id, owed]: owed_) {
			if (owed.frame->gated) frames.push_back(id);
		}
		for (LateReader& r: readers_) {
			if (r.id == 0 || r.given_up_in != 0) continue;
			r.given_up_in = run;
			readers.push_back(r.id);
		}
	}
	for (const uint64_t id: readers) LogJson("{\"event\":\"hlx_reader_given_up\",\"invocation\":%llu}", Printed(id));
	for (const uint64_t id: frames) Finish(id, false, session_.Link());
}

void FrameWorker::Complete(OwedFrame& frame) {
	hooks_.complete(frame.numbers);
	const std::string replaced = usable_.Mend(frame.numbers);
	if (!replaced.empty() && tell_replaced_()) {
		LogJson("{\"event\":\"numbers_replaced\",\"invocation\":%llu,\"not_finite\":\"%s\"}", Printed(frame.id), replaced.c_str());
	}
}

// Has the server record the frame's commands while the GPU still renders up to its gate.
void FrameWorker::Prerecord(uint64_t id, HelperLink& link) {
	// (one at a time)
	if (link.HasPrepared() || !link.TakesPrepared() || link.IsBehind() || hooks_.way() != Way::Upscale || session_.Now().failed != FailedAt::None) return;
	std::shared_ptr<OwedFrame> frame;
	{
		std::lock_guard lock(owed_mutex_);
		// The next one the server gets, no other: once started, its job would write the output image ahead of an older frame's.
		const auto next = std::find_if(owed_.begin(), owed_.end(), [](const auto& o) { return o.second.frame->gated; });
		if (next == owed_.end() || next->first != id) return;
		frame = next->second.frame;
	}
	Complete(*frame);
	(void)link.Prepare(id, frame->numbers);
}

// The game's commands up to the gate are submitted: the server submits the job it has recorded behind them, and where that goes the work behind
// the gate follows. All of it is with the kernel then before the GPU gets there. Otherwise the job is started when the inputs are there.
void FrameWorker::StartEarly(Work& work, HelperLink& link) {
	if (!link.TakesFence() || hooks_.way() != Way::Upscale || !link.StartOnFence(work.id, work.fence.Get())) return;
	work.fence.Reset();
	if (pipelining_.early_release && link.TakeNote(work.id, kNoteMs)) {
		Owed* owed = nullptr;
		{
			std::lock_guard lock(owed_mutex_);
			if (const auto it = owed_.find(work.id); it != owed_.end()) owed = &it->second; // (only this thread takes one away)
		}
		if (owed != nullptr) ReleaseEarly(*owed);
	}
	if (WorthALine(++early_starts_)) {
		LogJson("{\"event\":\"hlx_early_start\",\"invocation\":%llu,\"started\":%llu}", Printed(work.id), Printed(early_starts_));
	}
}

FrameWorker::Owed FrameWorker::Take(uint64_t id) {
	std::lock_guard lock(owed_mutex_);
	auto            node = owed_.extract(id);
	return node ? std::move(node.mapped()) : Owed {};
}

// The frame's inputs are there, or never will be: its gate is opened now, with a picture behind it or without.
void FrameWorker::Finish(uint64_t id, bool reached, HelperLink* link) {
	Owed owed = Take(id);
	if (owed.frame == nullptr) return;
	hooks_.inputs_done(*owed.frame, reached);
	if (!owed.frame->gated) return;
	if (!reached) {
		const uint32_t run = session_.Now().generation;
		{
			std::lock_guard lock(owed_mutex_);
			given_up_in_ = run; // (its copies into the images may still be ahead)
		}
		if (link != nullptr && link->Prepared(id)) link->DropPrepared();
		LogJson("{\"event\":\"fallback\",\"invocation\":%llu,\"why\":\"boundary_not_reached\"}", Printed(id));
		Open(owed, false);
		return;
	}
	switch (hooks_.way()) {
		case Way::Upscale: Serve(owed, link); break;
		case Way::Copy: Open(owed, true); break;
		case Way::None: Open(owed, false); break;
	}
}

void FrameWorker::Serve(Owed& owed, HelperLink* link) {
	OwedFrame&               frame = *owed.frame;
	const unsigned long long id    = frame.id;
	Complete(frame);
	FrameAnswer a {.end = FrameEnd::Send, .err = ENOTCONN};
	if (link != nullptr) a = link->Render(frame.id, frame.numbers, [&](uint64_t noted) {
		if (noted == frame.id) ReleaseEarly(owed);
	});
	if (a.end == FrameEnd::Behind) {
		LogJson("{\"event\":\"fallback\",\"invocation\":%llu,\"why\":\"behind\"}", id);
		Open(owed, false);
		hooks_.served(frame, a);
		return;
	}
	const bool ok = a.end == FrameEnd::Ok;
	if (ok && a.first) {
		LogJson("{\"event\":\"hlx_first_frame\",\"invocation\":%llu,\"backend\":%d,\"ms\":%.0f}", id,
		        static_cast<int>(Of(session_.Now().kind).backend), a.waited_ms);
	}
	trips_.Add(frame, a);
	if (ok) {
		session_.FrameOk();
	} else {
		const auto memory = Memory::ReadSystemMemory(false);
		session_.NoteMemory(memory);
		LogJson("{\"event\":\"hlx_failed\",\"invocation\":%llu,\"available_mib\":%ld,\"stall_ms\":%.0f,\"late_ms\":%.0f,\"why\":\"%s\",\"errno\":%d,\"status\":%d,"
		        "\"reply_id\":%llu,\"waited_ms\":%.1f,\"limit_ms\":%d}",
		        id, memory.available, a.stood_still.full_stall_ms, a.stood_still.late_ms, Name(a.end), a.err, a.status, Printed(a.reply_id), a.waited_ms, a.limit_ms);
		session_.FrameFailed(a);
	}
	if (owed.opened && !ok) early_.Failed(frame.id);
	Open(owed, ok);
	hooks_.served(frame, a);
}

// ---- The gate ----

void FrameWorker::ReleaseEarly(Owed& owed) {
	if (!owed.frame->gated || owed.opened || !early_.Arm(*owed.frame, session_.OutputFile())) return;
	Open(owed, true);
	early_.Released(owed.frame->id);
}

// Lets the work behind the gate run, which looks at the two flags: the picture is there, or it is not. This order, and nowhere else. The first
// opening of a gate counts: after it the GPU may read the flags at any time, and a later one would change them under it.
void FrameWorker::Open(Owed& owed, bool picture) {
	if (owed.opened) return;
	const uint64_t id   = owed.frame->id;
	const uint32_t slot = SlotOf(id);
	session_.NoteUse();
	*page_.Table(Gpu::SetId::Flags, slot)     = picture ? 1u : 0u;
	*page_.Table(Gpu::SetId::FailFlags, slot) = picture ? 0u : 1u;
	__builtin_ia32_sfence(); // the flags are written before the gate opens
	std::atomic_ref<uint32_t>(gates_[slot]).store(static_cast<uint32_t>(id), std::memory_order_release);
	owed.opened = true;
	stop_waits_since_.reset();
	hooks_.wake_held();
}

bool FrameWorker::EarlyRelease::Arm(const OwedFrame& frame, int output) {
	if (!frame.pipelining || !on_ || output < 0) return false;
	if (frame.compute_ring) { // (the wait can be put on the graphics ring only)
		if (!std::exchange(told_ring_, true)) LogJson("{\"event\":\"hlx_early_release_skipped\",\"why\":\"compute ring boundary\"}");
		return false;
	}
	const OwnedFd fence(hooks_.writer_fence(output));
	if (!fence) {
		TurnOff("export_sync_file", errno);
		return false;
	}
	checked_++;
	pollfd signalled {fence.Get(), POLLIN, 0};
	if (poll(&signalled, 1, 0) != 0) {
		if (EarlyReleaseHopeless(++signalled_, checked_)) TurnOff("fence_already_signalled", 0);
		return false;
	}
	if (!hooks_.graphics_waits_for(fence.Get())) {
		TurnOff("import", 0);
		return false;
	}
	return true;
}

void FrameWorker::EarlyRelease::TurnOff(const char* why, int err) {
	on_ = false;
	LogJson("{\"event\":\"hlx_early_release_off\",\"why\":\"%s\",\"errno\":%d,\"released\":%llu,\"checked\":%llu,\"suspect\":%llu}", why, err,
	        Printed(released_), Printed(checked_), Printed(signalled_));
}

void FrameWorker::EarlyRelease::Released(uint64_t id) {
	if (!WorthALine(++released_)) return;
	LogJson("{\"event\":\"hlx_early_release\",\"invocation\":%llu,\"released\":%llu,\"checked\":%llu,\"suspect\":%llu,\"failed\":%llu}", Printed(id),
	        Printed(released_), Printed(checked_), Printed(signalled_), Printed(failed_));
}

void FrameWorker::EarlyRelease::Failed(uint64_t id) {
	failed_++;
	LogJson("{\"event\":\"hlx_early_release_failed_frame\",\"invocation\":%llu}", Printed(id));
}

void FrameWorker::RoundTrips::Add(const OwedFrame& frame, const FrameAnswer& a) {
	const bool ok = a.end == FrameEnd::Ok;
	if (ok) {
		all++;
		since++;
		waited += a.waited_ms;
		longest = std::max(longest, a.waited_ms);
		gpu_total += static_cast<double>(a.gpu_ms_total);
		gpu += static_cast<double>(a.gpu_ms);
	} else {
		failures++;
	}
	if (ok && all != 1 && since < 300) return;
	const double n       = since != 0 ? static_cast<double>(since) : 1.0;
	const auto & render = frame.numbers.render, &output = frame.numbers.output;
	LogJson("{\"event\":\"hlx\",\"invocation\":%llu,\"ok\":%d,\"frames\":%llu,\"failures\":%llu,\"roundtrip_ms_mean\":%.3f,"
	        "\"roundtrip_ms_max\":%.3f,\"gpu_ms_total_mean\":%.3f,\"gpu_ms_hlx_mean\":%.3f,\"render\":[%u,%u],\"output\":[%u,%u]}",
	        Printed(frame.id), ok ? 1 : 0, Printed(since), Printed(failures), waited / n, longest, gpu_total / n, gpu / n, render.w, render.h, output.w, output.h);
	if (ok) {
		since  = 0;
		waited = longest = gpu_total = gpu = 0;
	}
}

} // namespace Picture::Upscale

#endif
