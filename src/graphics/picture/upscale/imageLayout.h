// The images an upscaler works on: how large each is and where it lies in the shared memory, from plain facts about the game's frame and
// the player's choice. No GPU, no settings.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Upscale {

// The first six are what an upscaler takes and gives, in the order of its messages; the last two only the diagnostic modes copy.
enum class Role : uint8_t { Colour, Depth, Motion, Reactive, Composition, Output, DilatedMotion, DilatedDepth, Count };
inline constexpr size_t kRoles = static_cast<size_t>(Role::Count);

struct Source {
	Size     extent {1, 1}; // the game's image, all of it
	uint32_t format = 0;    // its T#'s number
	bool     present = false;
	bool     usable  = false; // present, and Kyty's programs can read it
};

struct LayoutFacts {
	std::array<Source, kRoles> source {};
	Size                       output;       // what the game asks the upscaler for
	Size                       fixed_render; // the render size when it cannot change in this run; 0 x 0: it can
	Size                       target;       // with a fixed render size: what the upscaler makes of it
	uint32_t                   output_lines = 2160; // the player's "Upscale to"; 2160: all of the output

	bool upscales = false; // an upscaler runs (else: a diagnostic mode's copies)
	// A PSSR packet: its images are copied through their own T#s into fixed formats, and it brings no masks.
	bool packet = false;
	Size packet_render; // the largest its render size can become
	bool packet_keeps_output = false; // the tonemap bridge writes at the output's size only
	// The game's own TAA.
	bool taa            = false; // it brings no masks, and its frame size changes in play
	bool own_reactive   = false; // it has a reactive mask that a later copy fills in
	bool motion_two     = false; // its motion is stored with four 16-bit channels; two are enough
	bool motion_rebuilt = false; // Kyty writes the motion (two 16-bit floats)
	// The upscaler works before the game's last pass: the TAA's output is render-sized there, so it does not size the upscaler's.
	bool before_last_pass = false;
	// The upscaler reads the colours where the game has them: no image for them, and no masks. Its output has this format then.
	bool     colour_in_place = false;
	uint32_t output_format   = 0;
};

// What the job needs beyond the frame that starts it, from frames that did not fit (FitPolicy).
struct Fit {
	bool on = false; // job-sized images; else every image takes the largest size a game of its kind reaches
	Size inputs, output;
};

enum class OutputNote : uint8_t { None, Scaled, KeptForBridge, KeptForRender }; // what became of "Upscale to"

struct ImageLayout {
	std::array<Gpu::LinearPlane, kRoles> plane {}; // bytes 0: not part of the job
	uint64_t   bytes             = 0;
	uint64_t   bytes_unfitted    = 0;     // the same without Fit, for the log
	bool       output_as_target  = false; // the output took the size of the game's target: a larger one does not fit, it is not scaled
	OutputNote note              = OutputNote::None;

	[[nodiscard]] const Gpu::LinearPlane& At(Role r) const { return plane[static_cast<size_t>(r)]; }
};

ImageLayout Plan(const LayoutFacts& facts, const Fit& fit);

// A height of the output at the output's own shape.
constexpr Size AtLines(Size output, uint32_t lines) {
	return {output.h != 0 ? static_cast<uint32_t>(static_cast<uint64_t>(output.w) * lines / output.h) : lines * 16u / 9u, lines};
}

// Counts the frames a layout was too small for, and says when to start again with a larger one. A layout only grows; after the second growth
// the next one is the largest there is, so that a game that keeps moving cannot restart the upscaler without end.
class FitPolicy {
public:
	explicit FitPolicy(bool on): on_(on) {}
	[[nodiscard]] bool On() const { return on_; }
	[[nodiscard]] Fit  Need() const;
	[[nodiscard]] int  Grows() const { return grows_.load(); }

	void Fitted(); // a frame fitted
	// A frame needed `need` where the layout has `have`. True: start again now.
	bool Missed(bool output, Size need, Size have);

private:
	static constexpr int kMissesToGrow = 8, kGrows = 2;

	const bool            on_;
	std::atomic<uint32_t> inputs_ {0}, output_ {0}; // w << 16 | h
	std::atomic<int>      misses_ {0}, grows_ {0};
	std::atomic<bool>     largest_ {false};
};

} // namespace Picture::Upscale
