#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/xefg/programs.h"

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace Picture::FrameGen::Xefg {

class WinLibrary;

inline constexpr size_t kExternals = 8;
enum class External : uint8_t { None, OldColor, OldDepth, OldMotion, NewColor, NewDepth, NewMotion, Output };

struct Tensor {
	uint32_t             width = 0, height = 0, layers = 1, format = 0;
	std::vector<uint8_t> data;
};
struct View {
	uint32_t index = 0;
	bool     array = false;
};
struct Clear {
	uint32_t index;
};
struct Dispatch {
	std::shared_ptr<const Kernel> kernel;
	std::array<uint32_t, 3>       groups {};
	std::vector<View>             views;
	std::array<uint32_t, 64>      push {};
};
using Work = std::variant<Clear, Dispatch>;

struct Recorded {
	std::vector<Work>   work;
	std::vector<Tensor> tensors;
};

struct FrameNumbers {
	float jitter[2] {}, mv_scale[2] {};
	float fov_y = 0, near_plane = 0, far_plane = 0;
};

struct ModelShape {
	Size     frame {}, guides {};
	bool     hdr = false, depth_inverted = false, depth_infinite = false;
	uint32_t vendor = 0, device = 0;
	bool     operator==(const ModelShape&) const = default;
};

class Library {
public:
	[[nodiscard]] static std::shared_ptr<Library> Open(const std::string& folder, std::string* why);
	~Library();

	[[nodiscard]] WinLibrary&     Code() const { return *code_; }
	[[nodiscard]] const Programs& Shaders() const { return programs_; }

private:
	Library(std::unique_ptr<WinLibrary> code, Programs programs);
	std::unique_ptr<WinLibrary> code_;
	Programs                    programs_;
};

class Model {
public:
	[[nodiscard]] static std::unique_ptr<Model> Make(std::shared_ptr<Library> library, const ModelShape& shape, std::string* why);
	virtual ~Model() = default;

	[[nodiscard]] virtual bool Run(const FrameNumbers& before, const FrameNumbers& now, Recorded* out, std::string* why) = 0;
};

inline constexpr const char* kLibraryFile  = "libxess_fg.dll";
inline constexpr const char* kProgramsFile = "xefg-vulkan.bin";

} // namespace Picture::FrameGen::Xefg
