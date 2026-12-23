// A game whose TAA was found in its files but never studied: whether it is still being measured, and then what was found.
#pragma once
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>

#include "graphics/picture/adapters/calibration/findingsFile.h"
#include "graphics/picture/adapters/calibration/measurement.h"

namespace Picture::Adapters::Calibration {

// One for the process, and it stays until its end: its thread is not waited for.
class Calibrator {
public:
	struct Options {
		bool               wanted = false; // false: the game needs none; everything below answers so
		Measurement::Rules rules;
		uint32_t           buffer_bytes = 2048; // what is read of a constant buffer
		FindingsFile       file;
		// The constants are read by a thread that may wait for the lock on guest memory, not at the dispatch. For a game that streams so much
		// that the lock is often taken; the constants are still the frame's own when the thread is quick.
		bool own_thread = false;
	};
	explicit Calibrator(Options options);

	// What an earlier start of the game has found, from the file; else the measurement begins. On a thread that may read files, before the
	// game's first frame. A second call does nothing.
	void ReadFile();

	// Any thread. Whether anything about the TAA is still not known, so that it must stay the game's: also before ReadFile.
	[[nodiscard]] bool Measuring() const {
		const State state = state_.load(std::memory_order_acquire);
		return state == State::Measuring || state == State::NotRead;
	}
	// What was found; null while there is nothing. It never changes afterwards.
	[[nodiscard]] const Findings* Found() const { return state_.load(std::memory_order_acquire) == State::Found ? &findings_ : nullptr; }

	// While it is measured: a frame at the TAA, with its user data registers (`have`: a bit for each of the 32 that is known; the others are not
	// read), and its picture once the GPU has written it.
	void AtDispatch(uint64_t frame, const uint32_t* ud, uint32_t have, Size render);
	void AddPicture(PictureSample sample); // one thread

private:
	enum class State { NotRead, Measuring, Found, NotWanted };
	struct Job {
		uint64_t                 frame = 0;
		std::array<uint32_t, 32> ud {};
		uint32_t                 have = 0;
		Size                     render;
	};
	void Read(uint64_t frame, const uint32_t* ud, uint32_t have, Size render);
	void ReadLater(Job job);
	void ReadJobs();
	void Log(const char* how) const;

	const Options      options_;
	Measurement        measurement_;
	std::atomic<State> state_;
	std::once_flag     file_read_;
	Findings           findings_; // written before state_ says Found, not after

	std::mutex              jobs_mutex_;
	std::condition_variable jobs_there_;
	std::deque<Job>         jobs_; // under jobs_mutex_
	std::once_flag          reader_started_;
};

} // namespace Picture::Adapters::Calibration
