// What a generator needs done and PRESENT must not do itself, because it takes long: files read, shaders compiled, a program started, waited
// for and ended. The stage's thread does it, a step at each look, so that its watch over the memory goes on between them. During a step it does
// not: the stage then neither pauses for memory nor starts another choice. The long ones are MAKO FG's model, read and compiled in one, and the
// child launcher's answer when a program is started (5 s at most) or its first process has to be killed (2 s).
#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <utility>

namespace Picture::FrameGen {

class Errands {
public:
	// One step. What it would wait for it looks for again at its next call. True: the errand is over, and the step is destroyed, with all it
	// holds; else it is called again.
	using Step = std::function<bool()>;
	explicit Errands(std::function<void()> wake): wake_(std::move(wake)) {}

	// Any thread. They are done in their order. (There are two at most: what a generator is at, and its end.)
	void Add(Step step) {
		{
			std::lock_guard lock(mutex_);
			steps_.push_back(std::move(step));
		}
		wake_();
	}
	[[nodiscard]] bool Empty() const { // all are over, and nothing of them is left
		std::lock_guard lock(mutex_);
		return steps_.empty();
	}
	// Until it is Empty. For the end of the device alone.
	void WaitForAll() {
		std::unique_lock lock(mutex_);
		over_.wait(lock, [this] { return steps_.empty(); });
	}

	// The stage's thread, which alone takes them out: the others only add behind, and that moves none.
	void Turn() {
		for (Step* first = First(); first != nullptr && (*first)(); first = First()) {
			*first = nullptr;
			std::lock_guard lock(mutex_);
			steps_.pop_front();
			over_.notify_all();
		}
	}

	// The stage's thread, as the next. What a generator had to leave behind, for Kyty cannot end it: a program that hangs, with the memory it has. `there` says
	// whether it still is. Only one: before it has gone no other is started that could leave one more (Stage::Ask).
	void LeaveBehind(std::function<bool()> there) { left_ = std::move(there); }
	[[nodiscard]] bool HasLeft() {
		if (left_ && !left_()) left_ = nullptr;
		return left_ != nullptr;
	}

private:
	Step* First() {
		std::lock_guard lock(mutex_);
		return steps_.empty() ? nullptr : &steps_.front();
	}

	const std::function<void()> wake_;
	mutable std::mutex          mutex_;
	std::condition_variable     over_;
	std::deque<Step>            steps_;
	std::function<bool()>       left_;
};

} // namespace Picture::FrameGen
