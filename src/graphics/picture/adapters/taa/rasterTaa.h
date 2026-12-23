// A TAA that is a draw, not a dispatch. Its inputs are known at the draw, but the descriptor of its result only at the pass that reads it. So the
// first frames are taken at that reader; once it has shown the descriptor, the draw itself can be replaced.
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>

#include "graphics/picture/base/base.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Adapters::Taa {

// The copy of its result that a draw writes at `written`, for its next run: as the one it reads now, whose descriptor is in `ud`. Nothing: that one
// is not as the profile says, or of another size.
std::optional<Gpu::Texture> WrittenHistory(const uint32_t* ud, uint32_t have, const Facts::DrawHistory& known, uint64_t written, Size size);

class RasterTaa {
public:
	struct Draw {
		std::array<uint32_t, 32> ud {};
		uint32_t                 have   = 0; // a bit for each register that is known
		uint64_t                 output = 0; // the image it writes
		Gpu::Texture             history {}; // the second image it writes, when the draw is to be replaced; else null
	};
	void Drawn(const uint32_t* ud, uint32_t have, uint64_t output);

	// At the reader, with the descriptor of what it reads: the draw that wrote it. Each draw is given once: a frame never gets another's inputs.
	std::optional<Draw> AtReader(uint64_t reader, const Gpu::Texture& result);

	// Before a draw of `size` is replaced: the last one noted is this one, and its result's descriptor has been seen. `history`: the image
	// it would keep as its next run's history. The descriptor, and the reader that showed one last.
	struct Replaceable {
		Gpu::Texture result {};
		uint64_t     reader = 0;
	};
	std::optional<Replaceable> CanReplace(uint64_t output, Size size, const Gpu::Texture& history);

private:
	static constexpr size_t kMostResults = 17;

	std::mutex                       mutex_;
	std::optional<Draw>              draw_; // the last one, until its reader took it
	uint64_t                         reader_ = 0;
	std::map<uint64_t, Gpu::Texture> results_; // by the image's address
};

} // namespace Picture::Adapters::Taa
