// What is noted of a picture when its image is drawn, until it can be written down: the picture was handed to the display, and the GPU has finished
// what was recorded with it. A real frame's image can be drawn long before its time (frame generation's PaceSettings::draw_ahead, RenderAhead).
#pragma once
#include <cstdint>
#include <deque>
#include <utility>

namespace Libs::Graphics {

// Present thread, or under the presenter's lock. Pictures go by the number they left the pool with.
template <class T>
class HandedQueue {
public:
	// Noted and not written yet, or the last one handed over: drawn once more, it is no other picture.
	[[nodiscard]] bool Knows(uint64_t serial) const {
		for (const Entry& e: entries_) {
			if (e.serial == serial) return true;
		}
		return serial == last_;
	}
	void Drawn(uint64_t serial, T what) { entries_.push_back({serial, std::move(what)}); }
	// All that were drawn since the last call are part of this submission.
	void Submitted(uint64_t tick) {
		for (Entry& e: entries_) {
			if (e.tick == 0) e.tick = tick;
		}
	}
	// The picture went to the display. Those drawn before it that did not are never shown: pictures are drawn in the order they are shown in.
	void Handed(uint64_t serial, double now) {
		last_ = serial;
		for (size_t i = 0; i < entries_.size(); i++) {
			if (entries_[i].serial != serial || entries_[i].state != State::Drawn) continue;
			entries_[i].state = State::Handed;
			entries_[i].time  = now;
			for (size_t k = 0; k < i; k++) {
				if (entries_[k].state == State::Drawn) entries_[k].state = State::Gone;
			}
			return;
		}
	}
	// In order, as far as they are finished: write(what, serial, time) for one that was handed over, drop(what) for one that never was.
	template <class IsFree, class Write, class Drop>
	void Collect(const IsFree& is_free, const Write& write, const Drop& drop) {
		while (!entries_.empty() && entries_.front().state != State::Drawn && entries_.front().tick != 0 && is_free(entries_.front().tick)) {
			const Entry e = std::move(entries_.front());
			entries_.pop_front();
			if (e.state == State::Handed) {
				write(e.what, e.serial, e.time);
			} else {
				drop(e.what);
			}
		}
	}

private:
	enum class State : uint8_t { Drawn, Handed, Gone };
	struct Entry {
		uint64_t serial = 0;
		T        what;
		uint64_t tick  = 0; // 0: not submitted
		State    state = State::Drawn;
		double   time  = 0;
	};
	std::deque<Entry> entries_;
	uint64_t          last_ = 0;
};

} // namespace Libs::Graphics
