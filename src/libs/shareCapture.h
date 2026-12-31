#ifndef EMULATOR_SRC_LIBS_SHARECAPTURE_H_
#define EMULATOR_SRC_LIBS_SHARECAPTURE_H_

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// A screenshot that a title asks for (sceShareCaptureScreenshot): the title's next frame, as it drew it, without Kyty's overlay and not a generated one.
namespace Libs::Share {

enum class TexelForm : uint8_t { Rgba8, Bgra8, Rgb10, Bgr10, Half }; // named from the lowest bits up

[[nodiscard]] constexpr uint32_t TexelBytes(TexelForm form) {
	return form == TexelForm::Half ? 8u : 4u;
}

struct Picture {
	uint32_t             width = 0, height = 0;
	TexelForm            form   = TexelForm::Rgba8;
	bool                 hdr    = false; // BT.2020, in PQ or, when `linear`, in nits
	bool                 linear = false;
	std::vector<uint8_t> texels; // the rows without a gap
};

// One request: the title's thread for it waits, the presenter gives.
class Capture {
public:
	void                                 Give(std::optional<Picture> picture); // nullopt: it could not be read
	[[nodiscard]] std::optional<Picture> Wait(std::chrono::milliseconds most);

private:
	std::mutex              m_mutex;
	std::condition_variable m_given;
	std::optional<Picture>  m_picture;
	bool                    m_done = false;
};

void Ask(std::shared_ptr<Capture> capture);
// GPU thread, at each of the title's frames: the oldest request that has none yet, or null. Without a request this is one atomic read.
[[nodiscard]] std::shared_ptr<Capture> TakeAsked();

// 8-bit RGB for an SDR screen. HDR is converted as the presenter does it (gpu_video_out_hdr10_to_sdr.inc, Natural).
[[nodiscard]] std::vector<uint8_t> ToRgb(const Picture& picture);

// Writes <folder>/<name>.jpg, or <name>_2.jpg and so on when that is there. The path, or an empty one when it cannot be written.
[[nodiscard]] std::filesystem::path SaveJpeg(const Picture& picture, const std::filesystem::path& folder, const std::string& name);

} // namespace Libs::Share

#endif // EMULATOR_SRC_LIBS_SHARECAPTURE_H_
