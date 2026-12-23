// Whether what a game really hands to its upscaler is what its profile says. Until enough frames of a run have shown that, nothing of
// the game's work is replaced; the result is also kept in a file, for the launcher.
#pragma once
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace Picture::Adapters {

struct CheckRules {
	bool taa            = false; // the frame comes from the game's TAA: no reactive and composition masks
	bool motion_rebuilt = false; // the motion image is encoded: only its shape is asked for
};
// Why Kyty's upscalers cannot take this frame; empty: they can. Every image is there, a plain 2D one in a format the copies handle, and the
// sizes agree with the images.
std::string Unfit(const CapturedFrame& frame, const CheckRules& rules);

// What the result file says. The names in it are read by the launcher and by tools/upscaler-scan.
struct CheckResult {
	bool                            passed = false;
	std::string                     reason; // the last frame that was refused
	std::array<uint32_t, kResCount> formats {};
	Size                            render, output;
	int                             good = 0, refused = 0, mismatched = 0;
};
struct CheckedTitle {
	std::string sha256, title;
};
// Written whole or not at all. A title that has passed once keeps that: a later failure is written beside it, as last_failure.
void WriteCheckResult(const std::string& path, const CheckedTitle& title, const CheckResult& result);
// Where it is unless a file was named: beside the profile. Empty: nowhere (a built-in one has no file).
std::string CheckResultPath(const std::string& profile);

class LiveCheck {
public:
	static constexpr int      kPasses        = 60;  // good frames: about two seconds
	static constexpr int      kGivesUp       = 600; // bad frames, before it is said that it does not work
	static constexpr unsigned kJitterRefusals = 120; // in a row, before that is said on screen

	// On the frame's thread, once a run each. Neither may wait.
	struct Events {
		void (*passed)()  = nullptr;
		void (*gave_up)() = nullptr;
	};
	explicit LiveCheck(const Events& events): events_(events) {}

	void Frame(const CapturedFrame& frame, const CheckRules& rules);
	enum class Failure {
		Mismatch, // a pass binds another image than the description names
		Refused,
	};
	void Failed(Failure kind, std::string why);
	// A frame refused because its jitter cannot be one, or a frame whose jitter can.
	void JitterRefused(float x, float y, float most);
	void JitterFine() { jitter_refused_.store(0, std::memory_order_relaxed); }

	// Any thread.
	[[nodiscard]] bool Passed() const { return passed_.load(std::memory_order_acquire); }
	[[nodiscard]] bool GaveUp() const { return gave_up_.load(); } // (it may still pass later)
	[[nodiscard]] bool JitterIsRefused() const { return jitter_refused_.load(std::memory_order_relaxed) >= kJitterRefusals; }
	[[nodiscard]] const std::atomic<int>& GoodFrames() const { return good_; } // goes on after it has passed: one a frame of the game
	[[nodiscard]] CheckResult             Result() const;

private:
	const Events          events_;
	std::atomic<bool>     passed_ {false}, gave_up_ {false};
	std::atomic<int>      good_ {0}, refused_ {0}, mismatched_ {0};
	std::atomic<int>      logged_ {0};
	std::atomic<unsigned> jitter_refused_ {0}; // in a row

	mutable std::mutex              mutex_; // the rest
	std::string                     reason_, jitter_reason_;
	std::array<uint32_t, kResCount> formats_ {}; // of the last good frame, like the sizes
	Size                            render_, output_;
};

} // namespace Picture::Adapters
