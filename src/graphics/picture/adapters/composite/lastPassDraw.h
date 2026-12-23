// The game's last pass, a draw that shows the scene and its UI over it: how it is recognised, what it reads, and how it is made to read the
// upscaler's picture instead.
#pragma once
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>

#include "graphics/picture/base/base.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters::Composite {

using Facts::TitleProfile;

// Which of a title's two last passes a full-screen draw is.
enum class LastPass : int8_t { None = -1, Sdr = 0, Hdr = 1 };
class LastPassShaders {
public:
	LastPass Of(uint64_t shader, const TitleProfile& profile); // None as well while the shader cannot be read

private:
	static constexpr size_t      kMaxShaders = 4096;
	Gpu::ShaderClasses<LastPass> passes_ {kMaxShaders};
	bool                         told_ = false; // that it was cleared; under the lock of passes_
};

// What the draw reads. There are two kinds. One gets a table that holds the scene's descriptor and a pointer to its constants (`table`). The
// other gets a root of two pointers, to its constants, the scene's descriptor among them, and to its UI (`ui`). The constants begin with the
// width and the height of the scene.
struct DrawInputs {
	Gpu::Texture             scene {};
	uint64_t                 scene_at = 0; // where its descriptor is
	std::array<uint32_t, 16> table {};
	std::array<uint32_t, 64> constants {};
	uint64_t                 ui     = 0;
	bool                     reused = false; // the last frame's: this one's could not be read
};
struct DrawExpected {
	uint32_t format = 0; // of the scene
	Size     render;
};
class LastPassReader {
public:
	static constexpr double kReuseSeconds = 0.5;

	// Nothing: it cannot be read now, or it is not what the profile says; the first few times the log says why. `ud`, `have`: the user data registers, and a bit for
	// each that is known. `needed`: the game's TAA was replaced in this frame, so without the upscaler the raw scene would show; then what the
	// last frame's draw read stands in for a while, since only its constants change, and those hardly.
	std::optional<DrawInputs> Read(const uint32_t* ud, uint32_t have, const TitleProfile& profile, const DrawExpected& expected, bool needed, double now);

private:
	bool           ReadTable(const uint32_t* ud, uint32_t have, const TitleProfile& profile, DrawInputs* in) const;
	std::nullopt_t Refuse(const char* why, float a, float b, Size scene);
	std::nullopt_t Unread(bool needed); // (not needed, nothing is lost: not logged)

	std::mutex                mutex_;
	std::optional<DrawInputs> last_;
	double                    last_time_ = 0;
	FirstFew                  tell_ {4}, tell_unread_ {4};
};

// Copies of what the draw reads, with `picture` as its scene, for the user data pair that LastPassUserData names: the address. The scene is then
// as large as the draw's output, which turns the pass's own scaling into a plain copy; everything else stays the game's.
uint64_t WriteDrawInputs(const Gpu::ControlPage& page, uint32_t slot, const DrawInputs& in, const TitleProfile& profile, const Gpu::Texture& picture, Size size);
inline uint32_t LastPassUserData(const TitleProfile& profile) {
	return profile.LastPassHasTable() ? profile.last_pass->table->user_data : 0u;
}

} // namespace Picture::Adapters::Composite
