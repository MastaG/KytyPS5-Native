// The depth for a TAA that reads none: the game's newest depth buffer of that size.
//
// A depth buffer can be compressed, and only the game knows how it is to be read. So its descriptor comes from the game too: from a pass that
// samples the same buffer and has the image's T# in its user data.
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Adapters::Taa {

class DepthDonor {
public:
	DepthDonor();
	// A draw that writes depth: where, how large, and the buffer's DB_Z_INFO for the log. Any thread, for every draw.
	void Wrote(uint64_t base, Size size, uint32_t z_info);
	// A dispatch: its first 16 user data registers, `have` a bit for each that is known. Any thread, for every dispatch.
	void Dispatched(uint64_t shader, const uint32_t* ud, uint32_t have);
	// The depth image for one of colour of that size.
	std::optional<Gpu::Texture> For(Size color);

private:
	struct Target {
		uint64_t base = 0;
		Size     size;
		uint32_t z_info = 0;
		uint64_t order = 0, draws = 0; // when it was last switched to; draws into it, about
	};
	static constexpr size_t kMost = 16; // targets, and descriptors

	Target*                   Find(uint64_t base);
	void                      LogChoice(Size color, const Target* newest, bool found, LogLater& say);
	[[nodiscard]] std::string TargetList() const;

	const uint64_t                   id_; // of this object, for what each thread remembers
	std::mutex                       mutex_;
	std::array<Target, kMost>        targets_ {};
	uint64_t                         order_ = 0;
	std::map<uint64_t, Gpu::Texture> descriptors_; // by the buffer's address
	uint64_t                         found_ = 0, missing_ = 0;
};

} // namespace Picture::Adapters::Taa
