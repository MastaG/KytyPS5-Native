// Something large that a generator has for one kind of frames, made as an errand of the stage's thread (errands.h) because PRESENT must not wait for it:
// FidelityFX's contexts, whose making compiles all their shaders. One at a time: the former one goes first, once the GPU is through it, so that the two are never
// there together, for the stage has asked for the memory of one.
#pragma once
#include "graphics/picture/framegen/errands.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace Picture::FrameGen {

// T: made for a T::Wanted, says with Serves which others it does as well, and frees all it has at its end. PRESENT's, but for the making.
template <class T>
class MadeAside {
public:
	using Wanted = typename T::Wanted;
	using Make   = std::function<std::unique_ptr<T>(const Wanted&)>; // on the errand's thread. Null: it could not be
	// `passed`: whether the GPU is through the submission of this tick; any thread.
	MadeAside(Errands& errands, std::function<bool(uint64_t)> passed, Make make): errands_(errands), passed_(std::move(passed)), make_(std::move(make)) {}
	~MadeAside() { Free(); }
	MadeAside(const MadeAside&)            = delete;
	MadeAside& operator=(const MadeAside&) = delete;

	[[nodiscard]] T* Now() const { return now_.get(); } // null: none, or it is not there yet

	enum class Is : uint8_t {
		There,
		New, // it has just come: nothing is in it yet
		Coming,
		Failed, // the next question tries again
	};
	// The one for `wanted`, which is asked for where there is none. `last_tick`: the last submission that may use the former one.
	Is For(const Wanted& wanted, uint64_t last_tick) {
		if (now_ != nullptr && now_->Serves(wanted)) return Is::There;
		if (job_ == nullptr) Ask(wanted, last_tick);
		{
			std::lock_guard lock(job_->mutex);
			if (!job_->over) return Is::Coming;
			now_ = std::move(job_->made);
		}
		job_.reset();
		if (now_ == nullptr) return Is::Failed;
		return now_->Serves(wanted) ? Is::New : Is::Coming; // (the frames have changed again meanwhile: asked for with the next one)
	}
	void Free() { // the GPU is idle. What is being made goes when that has ended
		std::shared_ptr<T> made;
		if (const auto job = std::exchange(job_, nullptr)) {
			std::lock_guard lock(job->mutex);
			job->left = true;
			made      = std::move(job->made);
		}
		now_.reset();
	}

private:
	struct Job {
		std::mutex         mutex; // for the rest; not held while it is made
		bool               over = false, left = false;
		std::shared_ptr<T> made;
	};

	void Ask(const Wanted& wanted, uint64_t last_tick) {
		job_ = std::make_shared<Job>();
		errands_.Add([job = job_, former = std::exchange(now_, nullptr), passed = passed_, last_tick, make = make_, wanted]() mutable {
			if (former != nullptr && !passed(last_tick)) return false;
			former.reset();
			{
				std::lock_guard lock(job->mutex);
				if (job->left) return true;
			}
			std::shared_ptr<T> made = make(wanted);
			std::lock_guard    lock(job->mutex);
			job->over = true;
			if (!job->left) job->made = std::move(made); // (else it goes here, behind the lock)
			return true;
		});
	}

	Errands&                            errands_;
	const std::function<bool(uint64_t)> passed_;
	const Make                          make_;
	std::shared_ptr<T>                  now_;
	std::shared_ptr<Job>                job_; // what is being made, or has been
};

} // namespace Picture::FrameGen
