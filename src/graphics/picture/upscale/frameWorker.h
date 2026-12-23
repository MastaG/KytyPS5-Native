// The frames that wait for their picture. Each one stands at a gate: the GPU has done the game's work up to the upscaler, the rest is held back
// until the frame worker, a thread of its own, has the picture or knows that there will be none.
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/usableNumbers.h"

namespace Picture::Upscale {

struct OwedFrame {
	uint64_t     id = 0;
	FrameNumbers numbers;
	bool         gated        = true;  // false: nothing is held back; only the end of its commands is waited for
	bool         compute_ring = false; // the gate is on a compute ring
	bool         pipelining   = true;
	bool         late_reader  = false; // the output image is still read behind the gate, until ReaderPassed
	std::shared_ptr<const void> carried; // the caller's: what it wants to find again in the hooks. Nobody here looks at it
};

// What a gated frame gets once its inputs are there. Asked for each frame then: the player may have changed the choice since.
enum class Way : uint8_t { Upscale, Copy /* the work behind the gate needs no upscaler */, None };

// One for the process, never destroyed.
class FrameWorker {
public:
	struct Hooks { // called on the worker, which holds no lock then
		// Before each piece of work, and every 100 ms: the time for Session::StopWhenDrained.
		std::function<void()> between_frames;
		std::function<Way()>  way;
		// What may change until the server is told of the frame.
		std::function<void(FrameNumbers& numbers)> complete;
		// The GPU has passed the frame's inputs, or never will. The gate, if there is one, is still closed, unless it was opened early.
		std::function<void(const OwedFrame& frame, bool reached)> inputs_done;
		// The frame's commands were thrown away (Withdraw). Its numbers are as `complete` has left them.
		std::function<void(const OwedFrame& frame)> withdrawn;
		// The server has answered, or failed. The gate is open.
		std::function<void(const OwedFrame& frame, const FrameAnswer& answer)> served;
		// The GPU path's: look at the gates again.
		void (*wake_held)() = nullptr;
		// The fence of the job that writes this image, a sync_file (Gpu::WriterFence); and: the graphics ring's next work waits for that. False: it
		// cannot.
		int (*writer_fence)(int image)        = nullptr;
		bool (*graphics_waits_for)(int fence) = nullptr;
	};
	using Gates = uint32_t[Gpu::kSlots];

	FrameWorker(Session& session, const Gpu::ControlPage& page, const Hooks& hooks, const Pipelining& pipelining, bool realtime)
	    : session_(session), page_(page), hooks_(hooks), pipelining_(pipelining), realtime_(realtime), early_(hooks_) {}
	FrameWorker(const FrameWorker&)            = delete;
	FrameWorker& operator=(const FrameWorker&) = delete;

	void Start(); // its thread; the first call does it
	void Turn(std::chrono::milliseconds wait); // one piece of work, or none within `wait`: all that thread does

	// The word a frame waits for, at its slot (id % kSlots): open once it is the frame's id.
	[[nodiscard]] const Gates& GateWords() const { return gates_; }

	// ---- The thread that translates; under the lock Session::StopWhenDrained's question takes ----
	// With as many waited for as there are slots the oldest is given up, as if its inputs had not been reached: its slot is this frame's now.
	void Owe(std::shared_ptr<OwedFrame> frame);
	// The commands with this frame's work will never be given to the GPU: it is not owed any more, its gate and its slot are free, and its id can be owed again.
	// Not once Submitted has been told of it. The frame; null: it was not owed.
	std::shared_ptr<const OwedFrame> Withdraw(uint64_t id);

	// ---- Any thread ----
	[[nodiscard]] std::shared_ptr<const OwedFrame> Find(uint64_t id) const; // null: not owed
	[[nodiscard]] bool                             SlotRead(uint64_t id) const; // a former frame still reads what the slot of `id` holds
	[[nodiscard]] bool                             Reads(uint64_t id) const;    // that is `id` itself
	[[nodiscard]] ImageUse                         ImagesUse() const;           // by the frames let in so far

	void InputsDone(uint64_t id, bool reached);
	// The game's commands up to the gate are with the kernel, which signals `fence` at their end.
	void Submitted(uint64_t id, OwnedFd fence);
	// `reached` false: the reader was given up. What it reads may still be read then: its slot stays taken, and a stop leaves the images. Until a
	// later one is passed: every late reader is on the graphics ring, which runs its commands in order.
	void ReaderPassed(uint64_t id, bool reached);

private:
	struct Owed {
		std::shared_ptr<OwedFrame> frame;
		bool                       opened = false;
		bool                       given_up = false; // by Owe, for a newer one's sake: the worker has been told, nobody waits for its inputs
	};
	struct LateReader {
		uint64_t id          = 0; // 0: none
		uint32_t given_up_in = 0; // the run (Machine::generation) in which it was; 0: it is waited for
	};
	enum class Kind : uint8_t { InputsDone, NotReached, Recorded /* its commands are written: the server may record its own */, Submitted, Withdrawn };
	struct Work {
		uint64_t id   = 0;
		Kind     kind = Kind::InputsDone;
		OwnedFd  fence;
		std::shared_ptr<const OwedFrame> withdrawn {};
	};

	// Whether the work behind a gate can go to the GPU while the server's job still runs. Only the kernel knows when that ends: the output
	// image's own fence, which the next work of the graphics ring is made to wait for.
	class EarlyRelease {
	public:
		explicit EarlyRelease(const Hooks& hooks): hooks_(hooks) {}
		// The server has submitted the frame's job: true when the ring now waits for it, so that the gate can open.
		bool Arm(const OwedFrame& frame, int output);
		void Released(uint64_t id);
		void Failed(uint64_t id); // released early, then no picture came: it shows what the output image held

	private:
		void TurnOff(const char* why, int err);

		const Hooks& hooks_;
		bool     on_ = true, told_ring_ = false;
		uint64_t released_ = 0, checked_ = 0, signalled_ = 0, failed_ = 0;
	};
	// The figures of the "hlx" log line: after the first frame, every 300, and at a failure.
	struct RoundTrips {
		void Add(const OwedFrame& frame, const FrameAnswer& answer);

		uint64_t all = 0, failures = 0, since = 0;
		double   waited = 0, longest = 0, gpu_total = 0, gpu = 0; // ms, over the frames `since` the last line
	};

	void               GiveUpWaiting();
	void               Queue(Work work);
	std::optional<Work> Next(std::chrono::milliseconds wait);
	Owed               Take(uint64_t id);
	void               Complete(OwedFrame& frame); // its numbers are what the server gets
	void               Prerecord(uint64_t id, HelperLink& link);
	void               StartEarly(Work& work, HelperLink& link);
	void               Finish(uint64_t id, bool reached, HelperLink* link);
	void               Serve(Owed& owed, HelperLink* link);
	void               ReleaseEarly(Owed& owed);
	void               Open(Owed& owed, bool picture);

	Session&                session_;
	const Gpu::ControlPage& page_;
	const Hooks             hooks_;
	const Pipelining        pipelining_;
	const bool              realtime_;

	alignas(64) Gates gates_ {};

	mutable std::mutex                  owed_mutex_;
	std::map<uint64_t, Owed>            owed_;         // in the order in which the server gets them; kSlots of them, and those given up that the worker has yet to let go
	std::array<LateReader, Gpu::kSlots> readers_ {};   // by slot
	uint32_t                            given_up_in_ = 0; // the last run with a frame whose inputs were given up; 0: none

	std::mutex              work_mutex_;
	std::condition_variable work_added_;
	std::deque<Work>        work_;

	std::once_flag    started_;
	std::atomic<bool> takes_prepared_ {false}; // the server's word (HelperLink::TakesPrepared), for Owe

	// The worker's own.
	EarlyRelease          early_;
	RoundTrips            trips_;
	UsableNumbers         usable_;
	FirstFew              tell_replaced_ {8};
	uint64_t              early_starts_ = 0;
	std::optional<double> stop_waits_since_; // MonoSec(): a stop has waited, and no gate has opened, since then
};

// Whether early release is to be given up: of `checked` jobs, this many had no unsignalled fence on the output image right after their
// submission. A job takes milliseconds, so then it is not the job's fence.
constexpr bool EarlyReleaseHopeless(uint64_t signalled, uint64_t checked) {
	return signalled >= 8 && signalled * 4 > checked;
}

} // namespace Picture::Upscale
