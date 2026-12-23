#include "graphics/picture/adapters/calibration/calibrator.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>

#include "graphics/picture/upscale/convention.h"

namespace Picture::Adapters::Calibration {

uint32_t CreationFlags(const Findings& found, bool linear_depth) {
	return Upscale::kHdr | (found.depth_inverted || linear_depth ? Upscale::kInverted | Upscale::kInfinite : 0u) | Upscale::kAutoExposure | Upscale::kDynamic;
}

Calibrator::Calibrator(Options options)
    : options_(std::move(options)), measurement_(options_.rules), state_(options_.wanted ? State::NotRead : State::NotWanted) {}

bool Calibrator::Measuring() {
	State state = state_.load(std::memory_order_acquire);
	if (state != State::NotRead) return state == State::Measuring;
	std::lock_guard lock(file_mutex_);
	state = state_.load(std::memory_order_relaxed);
	if (state != State::NotRead) return state == State::Measuring;
	if (auto kept = Load(options_.file, options_.rules.jitter_from_image)) {
		findings_ = std::move(*kept);
		Log("loaded");
		state = State::Found;
	} else {
		const auto& blocks  = options_.rules.blocks;
		const auto  buffers = std::count_if(blocks.begin(), blocks.end(), [](const Block& b) { return b.buffer; });
		LogJson("{\"event\":\"taa_calibration\",\"how\":\"started\",\"buffers\":%td,\"tables\":%td}", buffers, static_cast<ptrdiff_t>(blocks.size()) - buffers);
		state = State::Measuring;
	}
	state_.store(state, std::memory_order_release);
	return state == State::Measuring;
}

void Calibrator::AtDispatch(uint64_t frame, const uint32_t* ud, uint32_t have, Size render) {
	if (!options_.own_thread) {
		Read(frame, ud, have, render);
		return;
	}
	Job job {.frame = frame, .have = have & 0xffffu, .render = render};
	std::copy_n(ud, job.ud.size(), job.ud.begin());
	ReadLater(job);
}

void Calibrator::Read(uint64_t frame, const uint32_t* ud, uint32_t have, Size render) {
	// (what cannot be read never passes for a jitter: 0 does not cycle, and the fit to the picture leaves NaN out)
	const float missing = options_.rules.jitter_from_image ? NAN : 0.0f;
	measurement_.AddConstants(frame, render, ReadConstants(ud, have, options_.rules.blocks, options_.buffer_bytes, missing));
}

void Calibrator::ReadLater(Job job) {
	std::call_once(reader_started_, [this] { std::thread([this] { ReadJobs(); }).detach(); });
	{
		std::lock_guard lock(jobs_mutex_);
		if (jobs_.size() > 8) jobs_.pop_front();
		jobs_.push_back(job);
	}
	jobs_there_.notify_one();
}

void Calibrator::ReadJobs() {
	const Gpu::BlockingReads waits;
	for (;;) {
		Job job;
		{
			std::unique_lock lock(jobs_mutex_);
			jobs_there_.wait(lock, [this] { return !jobs_.empty(); });
			job = jobs_.back(); // the newest only: the game has written over what the others used
			jobs_.clear();
		}
		if (state_.load(std::memory_order_acquire) == State::Measuring) Read(job.frame, job.ud.data(), job.have, job.render);
	}
}

void Calibrator::AddPicture(PictureSample sample) {
	if (state_.load(std::memory_order_acquire) != State::Measuring) return;
	auto found = measurement_.AddPicture(std::move(sample));
	if (!found) return;
	findings_ = std::move(*found);
	state_.store(State::Found, std::memory_order_release);
	Log("measured");
	std::thread([this] { Save(options_.file, findings_); }).detach();
}

void Calibrator::Log(const char* how) const {
	const Findings& f    = findings_;
	const auto      kind = [](const Block& b) { return b.buffer ? "buffer" : "table"; };
	char            exposure[160] = "null";
	if (f.exposure) std::snprintf(exposure, sizeof(exposure), "{\"block\":\"%s\",\"dword\":%u}", kind(f.exposure->block), f.exposure->dword);
	const auto seen = measurement_.Seen();
	LogJson("{\"event\":\"taa_calibration\",\"how\":\"%s\",\"jitter\":{\"block\":\"%s\",\"path\":\"%s\",\"dword\":%u,\"dword_y\":%u,\"units\":\"%s\",\"scale\":[%.6g,%.6g]},"
	        "\"exposure\":%s,\"motion_vectors\":{\"sx\":%d,\"sy\":%d,\"units\":\"%s\"},\"depth_inverted\":%d,\"frames\":%zu,\"shifts\":%zu}",
	        how, kind(f.jitter), TextOf(f.jitter.path).c_str(), f.jitter_x, f.jitter_y, Name(f.jitter_units), f.jitter_kx, f.jitter_ky, exposure, f.motion.sx,
	        f.motion.sy, Name(f.motion.units), f.depth_inverted ? 1 : 0, seen.constants, seen.shifts);
}

} // namespace Picture::Adapters::Calibration
