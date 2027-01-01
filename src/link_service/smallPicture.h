#ifndef EMULATOR_SRC_LINK_SERVICE_SMALLPICTURE_H_
#define EMULATOR_SRC_LINK_SERVICE_SMALLPICTURE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Makes a title's own picture small for another device. Without the graphics card, and with a bound for all that it takes of memory.
namespace Libs::LinkService {

struct PictureSize {
	uint32_t width  = 0;
	uint32_t height = 0;

	bool operator==(const PictureSize&) const = default;
};

inline constexpr size_t      MOST_PICTURE_BYTES = size_t {32} << 20u; // of one before it is made small
inline constexpr PictureSize MOST_PICTURE       = {3840, 2160};

// The title's own, a piece after the other: how many bytes there were, 0 at the end.
using PictureBytes = std::function<size_t(uint8_t* into, size_t size)>;

struct SmallPicture {
	std::vector<uint8_t> bytes;
	PictureSize          size;
	bool                 jpeg = false;
};
enum class Is : uint8_t {
	Picture,
	Layer // lies over another one, so it stays whole, in its own shape: where something is in it counts. None when nothing in it can be seen, as in some titles
};
// `within`: never larger than it is, and in its own shape. `jpeg`: when nothing in it is clear; else it is a PNG. `most_bytes`: smaller still when it has more than that.
// It is a PNG of 8 bits for each colour, or a DDS of one picture in BC7 and nothing behind it, within the sizes above. False: it is none of these or damaged, and `why` says it, or it is a layer
// with nothing in it, and `why` is empty.
[[nodiscard]] bool MakeSmall(const PictureBytes& own, PictureSize within, Is what, bool jpeg, size_t most_bytes, SmallPicture& out, std::string& why);

// One that is unpacked: four bytes for each pixel, row by row.
struct WholePicture {
	PictureSize          size;
	std::vector<uint8_t> rgba;
};
// A PNG, a JPEG or a TGA within the sizes above. Not for a title's own, which are only what MakeSmall takes.
[[nodiscard]] bool         Unpack(const PictureBytes& own, WholePicture& out, std::string& why);
[[nodiscard]] WholePicture Resized(const WholePicture& own, PictureSize to);
[[nodiscard]] bool         MakeSmall(const WholePicture& own, PictureSize within, Is what, bool jpeg, size_t most_bytes, SmallPicture& out, std::string& why);

[[nodiscard]] PictureSize Inside(PictureSize own, PictureSize within);

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_SMALLPICTURE_H_
