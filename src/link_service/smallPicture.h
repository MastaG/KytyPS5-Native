#ifndef EMULATOR_SRC_LINK_SERVICE_SMALLPICTURE_H_
#define EMULATOR_SRC_LINK_SERVICE_SMALLPICTURE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

// Makes a title's own picture small for another device. Without the graphics card, and with a bound for all that it takes of memory.
namespace Libs::LinkService {

struct PictureSize {
	uint32_t width  = 0;
	uint32_t height = 0;

	bool operator==(const PictureSize&) const = default;
};

inline constexpr size_t      MOST_PICTURE_BYTES = size_t {32} << 20u; // of the title's own
inline constexpr PictureSize MOST_PICTURE       = {3840, 2160};

// The title's own, a piece after the other: how many bytes there were, 0 at the end.
using PictureBytes = std::function<size_t(uint8_t* into, size_t size)>;

struct SmallPicture {
	std::vector<uint8_t> bytes;
	PictureSize          size;
	bool                 jpeg = false;
};
enum class Kept : uint8_t {
	Whole,
	Logo // only what there is of it, without the clear parts around it; none when that is no small, whole thing: some titles have a figure or nothing in that place
};
// `within`: never larger than it is, and in its own shape. `jpeg`: when nothing in it is clear; else it is a PNG. `most_bytes`: smaller still when it has more than that.
// False: that is no PNG of 8 bits for each colour within the sizes above, or it is damaged.
[[nodiscard]] bool MakeSmall(const PictureBytes& own, PictureSize within, Kept kept, bool jpeg, size_t most_bytes, SmallPicture& out);

[[nodiscard]] PictureSize Inside(PictureSize own, PictureSize within);

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_SMALLPICTURE_H_
