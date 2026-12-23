// One job of a game's own FSR 3 as its executor hands it to the GPU, in the game's memory: FidelityFX 3.1's backend as it was built for this console. The
// offsets in the .cpp are that build's, read from verified dispatches; where the executor has its job on the stack is the title's (Facts::Fsr3Calls).
//
// Every function reads guest memory, and may wait for that (Gpu::Read): for the game's own thread that submits the job.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Adapters::Fsr3 {

// The passes of a frame that are looked at, in their order: prepare_inputs, prepare_reactivity, luma_instability, accumulate.
inline constexpr uint32_t kPasses[] = {0, 4, 5, 6};
// Whether the pass writes what the frame shows: accumulate, or accumulate_sharpen, behind which a sharpening pass comes.
constexpr bool MakesPicture(uint32_t pass) {
	return pass == 6 || pass == 7;
}

// An image that a job binds, by the name FidelityFX gives it.
struct Bound {
	static constexpr int kMostIndex = 65536;

	std::string              name;
	bool                     written = false; // else read
	int32_t                  index   = 0;     // of its descriptor in the backend's table
	bool                     known   = false; // it has been read:
	std::array<uint32_t, 21> words {};        // the table's entry, the T# first
	[[nodiscard]] Gpu::Texture Image() const;
};

class Job {
public:
	// `host_frame`: the frame of the function that the executor calls with a job, whose first word is the executor's.
	Job(uint64_t host_frame, const Facts::Fsr3Calls& calls);

	[[nodiscard]] bool     OfUpscaler() const { return of_upscaler_; } // a dispatch of one of its passes
	[[nodiscard]] uint32_t Pass() const { return pass_; }
	// Whether it comes from the game's dispatcher, with a shader where FSR 3's are. The questions below are for such a one.
	[[nodiscard]] bool     Known() const;
	[[nodiscard]] uint64_t Description() const; // where the dispatch description is (fsr3Description.h)
	[[nodiscard]] uint64_t Shader() const;      // the address of its code
	// What it binds, the images that are read first; nothing: a count that cannot be. `wanted`: whether the descriptor of an image of this name is read
	// as well.
	[[nodiscard]] std::optional<std::vector<Bound>> Images(bool (*wanted)(const std::string& name)) const;

private:
	[[nodiscard]] uint64_t Header() const; // its shader's

	const Facts::Fsr3Calls& calls_;
	uint64_t                frame_, job_, pipeline_; // the executor's frame; the job; its pipeline
	uint32_t                pass_;
	bool                    of_upscaler_;
};

} // namespace Picture::Adapters::Fsr3
