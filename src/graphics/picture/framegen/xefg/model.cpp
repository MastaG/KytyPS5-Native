#include "graphics/picture/framegen/xefg/model.h"

#include "graphics/picture/framegen/xefg/device.h"
#include "graphics/picture/framegen/xefg/sha256.h"
#include "graphics/picture/framegen/xefg/winLibrary.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <utility>

namespace Picture::FrameGen::Xefg {
namespace {

#define KYTY_WIN __attribute__((ms_abi))

constexpr const char* kLibraryHash  = "ec5e0c65e075570c6ede72618bb666d0be0c2e10b2ea9762c0fe8cb8e375ab27";
constexpr const char* kProgramsHash = "daee2cdffd826c2d6158c2104a49228e8e28d246cc1e9c0d7c5c06827da21963";

constexpr uintptr_t kCreate = 0x1853b0, kInitialize = 0x1871c0, kExecute = 0x185800, kDestroy = 0x1874c0;

constexpr uint32_t kRgba8 = 28, kRgb10A2 = 24, kR32F = 41, kRg16F = 34;

using Matrix = std::array<float, 16>;

struct Region {
	Object*  resource = nullptr;
	uint32_t origin[2] {}, size[2] {};
};
struct FrameArguments {
	Region   color, depth, motion, ui, scene;
	Matrix   view {}, projection {};
	float    size[2] {}, jitter[2] {}, mv_scale[2] {};
	uint32_t unused[2] {};
};
struct ExecuteArguments {
	FrameArguments  pair[2];
	Object* const*  outputs = nullptr;
	const uint32_t* bases   = nullptr;
	uint32_t        count   = 1;
	uint32_t        unused[7] {};
};
static_assert(sizeof(FrameArguments) == 280 && sizeof(ExecuteArguments) == 608);

std::vector<uint8_t> ReadFile(const std::string& path) {
	std::ifstream f(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(f), {}};
}

Matrix Projection(const FrameNumbers& f, float aspect, bool inverted, bool infinite) {
	float fov = f.fov_y, near = std::min(f.near_plane, f.far_plane), far = std::max(f.near_plane, f.far_plane);
	if (!(fov > 0 && fov < 3.14159265F)) fov = 1.04719755F;
	if (!(near > 0)) {
		near = far > 0 && std::isfinite(far) ? far : 0.1F;
		far  = 0;
	}
	infinite      = infinite || !std::isfinite(far) || far <= near;
	const float y = 1.0F / std::tan(fov * 0.5F), x = y / aspect;
	float       a = inverted ? 0.0F : 1.0F, b = inverted ? near : -near;
	if (!infinite) {
		a = inverted ? near / (near - far) : far / (far - near);
		b = inverted ? -far * near / (near - far) : -near * far / (far - near);
	}
	return {x, 0, 0, 0, 0, y, 0, 0, 0, 0, a, 1, 0, 0, b, 0};
}

class Running final: public Model {
public:
	Running(std::shared_ptr<Library> library, const ModelShape& shape): library_(std::move(library)), shape_(shape) {}
	~Running() override;
	bool Start(std::string* why);
	bool Run(const FrameNumbers& before, const FrameNumbers& now, Recorded* out, std::string* why) override;

private:
	[[nodiscard]] FrameArguments ArgumentsOf(size_t first, const FrameNumbers& f) const;
	template <class Function>
	[[nodiscard]] Function* At(uintptr_t offset) const {
		return reinterpret_cast<Function*>(library_->Code().Base() + offset);
	}
	bool Lost(std::string* why, const char* what, int code) const {
		*why = library_->Code().Broken() ? "the library wants " + library_->Code().Wanted() : std::string(what) + " says " + std::to_string(code);
		return false;
	}

	const std::shared_ptr<Library>      library_;
	const ModelShape                    shape_;
	uint64_t                            handle_ = 0;
	Object*                             device_ = nullptr;
	Object*                             list_   = nullptr;
	std::array<Object*, kExternals - 1> externals_ {};
};

bool Running::Start(std::string* why) {
	TellAdapter(shape_.vendor, shape_.device);
	device_ = MakeDevice(library_->Shaders());
	list_   = MakeCommandList(device_);
	for (uint32_t i = 0; i < externals_.size(); i++) {
		const bool    picture = i % 3 == 0;
		const Size    size    = picture ? shape_.frame : shape_.guides;
		ResourceShape s;
		s.dimension   = 3;
		s.width       = size.w;
		s.height      = size.h;
		s.layers      = 1;
		s.mips        = 1;
		s.samples     = 1;
		s.flags       = 4;
		s.format      = picture ? (shape_.hdr ? kRgb10A2 : kRgba8) : i % 3 == 1 ? kR32F : kRg16F;
		externals_[i] = MakeTensor(device_, s, i + 1);
	}
	int32_t    code = 0;
	const bool made = library_->Code().Enter([&] { code = At<KYTY_WIN int32_t(Object*, uint64_t*)>(kCreate)(device_, &handle_); });
	if (!made || code != 0 || handle_ == 0) return Lost(why, "its start", code);
	std::array<uint32_t, 20> given {shape_.frame.w, shape_.frame.h, shape_.hdr ? kRgb10A2 : kRgba8, shape_.depth_inverted ? 1u : 0u, 1, 1, 1};
	given[18]        = 1;
	const bool began = library_->Code().Enter([&] { code = At<KYTY_WIN int32_t(uint64_t, const uint32_t*)>(kInitialize)(handle_, given.data()); });
	return (began && code == 0) || Lost(why, "its setup", code);
}

Running::~Running() {
	if (handle_ != 0) (void)library_->Code().Enter([&] { At<KYTY_WIN int32_t(uint64_t)>(kDestroy)(handle_); });
	for (auto* e: externals_) LetGo(e);
	LetGo(list_);
	LetGo(device_);
}

FrameArguments Running::ArgumentsOf(size_t first, const FrameNumbers& f) const {
	const auto region = [&](size_t i, Size size) { return Region {externals_[first + i], {0, 0}, {size.w, size.h}}; };
	FrameArguments a;
	a.color      = region(0, shape_.frame);
	a.depth      = region(1, shape_.guides);
	a.motion     = region(2, shape_.guides);
	a.view       = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
	a.size[0]    = static_cast<float>(shape_.frame.w);
	a.size[1]    = static_cast<float>(shape_.frame.h);
	a.projection = Projection(f, a.size[0] / a.size[1], shape_.depth_inverted, shape_.depth_infinite);
	for (int i = 0; i < 2; i++) {
		a.jitter[i]   = f.jitter[i];
		a.mv_scale[i] = f.mv_scale[i];
	}
	return a;
}

bool Running::Run(const FrameNumbers& before, const FrameNumbers& now, Recorded* out, std::string* why) {
	const uint32_t   bases[2] {};
	ExecuteArguments a;
	a.pair[0]  = ArgumentsOf(0, before);
	a.pair[1]  = ArgumentsOf(3, now);
	a.outputs  = &externals_[6];
	a.bases    = bases;
	auto& data = *device_->data;
	data.work.clear();
	int32_t    code = 0;
	const bool ran  = library_->Code().Enter([&] { code = At<KYTY_WIN int32_t(uint64_t, Object*, const ExecuteArguments*)>(kExecute)(handle_, list_, &a); });
	if (!ran || code != 0 || data.failed) return Lost(why, data.failed ? "a call that Kyty does not know" : "a frame", code);
	out->work = std::move(data.work);
	out->tensors.clear();
	if (!out->work.empty() && data.tensors.size() > kExternals) {
		out->tensors.assign(std::make_move_iterator(data.tensors.begin() + kExternals), std::make_move_iterator(data.tensors.end()));
		data.tensors.resize(kExternals);
	}
	return true;
}

} // namespace

Library::Library(std::unique_ptr<WinLibrary> code, Programs programs): code_(std::move(code)), programs_(std::move(programs)) {}
Library::~Library() = default;

std::shared_ptr<Library> Library::Open(const std::string& folder, std::string* why) {
	const auto code = ReadFile(folder + "/" + kLibraryFile), shaders = ReadFile(folder + "/" + kProgramsFile);
	if (code.empty() || shaders.empty()) {
		*why = "no " + std::string(code.empty() ? kLibraryFile : kProgramsFile) + " in " + folder;
		return nullptr;
	}
	if (Sha256(code) != kLibraryHash || Sha256(shaders) != kProgramsHash) {
		*why = "the files in " + folder + " are of another version";
		return nullptr;
	}
	auto programs = Programs::Read(shaders);
	if (!programs) {
		*why = "its programs cannot be read";
		return nullptr;
	}
	const WinFunction given[] {{"CreateDXGIFactory1", FactoryFunction()}};
	auto              loaded = WinLibrary::Load(code, given, why);
	if (loaded == nullptr) return nullptr;
	return std::shared_ptr<Library>(new Library(std::move(loaded), std::move(*programs)));
}

std::unique_ptr<Model> Model::Make(std::shared_ptr<Library> library, const ModelShape& shape, std::string* why) {
	auto m = std::make_unique<Running>(std::move(library), shape);
	if (!m->Start(why)) return nullptr;
	return m;
}

} // namespace Picture::FrameGen::Xefg
