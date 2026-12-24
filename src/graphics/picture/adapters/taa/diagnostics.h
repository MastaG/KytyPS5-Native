// Tools for writing a title's profile: which passes reach which images, and what a TAA's inputs hold. All off unless asked for, but for one
// look at the values of a 16-bit depth and a line for the first captures.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/taa/run.h"

namespace Picture::Adapters::Taa {

class Diagnostics {
public:
	struct Options {
		bool     log_images = false; // the images each TAA run reaches
		uint64_t images_of  = 0;     // the same of another shader, by its address
		uint64_t find_image = 0;     // every compute shader that reaches the image at this address
		bool     find_size  = false; // the constants in which engines keep their sizes
		bool     log_render = false; // the render size of every frame, with the time
		uint64_t scan_from = 0, scan_to = 0; // offsets in the executable's data, searched for the render size; 0, 0: not
	};
	explicit Diagnostics(const Options& options): options_(options) {}

	void OtherPass(const Pass&);
	void TaaRun(const Run&);
	void Sizes(const Run&, Size image);
	// A frame that was taken, `ring` that of its pass; `unread`: runs whose inputs could not be read, so far; `base`: the executable's address.
	void Taken(const CapturedFrame&, bool compute_ring, uint64_t unread, uint64_t base);

private:
	void FindImage(const Pass&);

	const Options                       options_;
	std::atomic<uint32_t>               runs_ {0}, others_ {0}, sizes_ {0};
	std::mutex                          mutex_;
	std::map<uint64_t, int>             looked_at_; // passes of each shader
	std::set<std::pair<uint64_t, int>>  found_;
};

} // namespace Picture::Adapters::Taa
