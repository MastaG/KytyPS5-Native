#include "graphics/picture/upscale/qssr/inputs.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "graphics/picture/gpu/image.h"

namespace Picture::Upscale::Qssr {
namespace {
using Libs::LibPsml::Mfsr2::DispatchParameters;

constexpr uint32_t kReversedDepth = 1u << 0u, kAutoExposure = 1u << 1u, kSharpen = 1u << 3u; // DispatchParameters::flags. (Bit 2: motion at output size, refused)
constexpr uint32_t kEncodings       = 4;
constexpr uint32_t kOutputFormats[] = {30, 36, 50, 56, 65, 71}; // by the T#'s number

Gpu::Texture Tex(const Inputs::Image& words) {
	Gpu::Texture t;
	static_assert(sizeof(t.fields) == sizeof(words));
	std::memcpy(t.fields, words.data(), sizeof(t.fields));
	return t;
}
bool Given(const Inputs::Image& words) {
	return std::ranges::any_of(words, [](uint32_t w) { return w != 0; });
}
// One level and one layer of a 2D image.
bool Single(const Gpu::Texture& t) {
	return t.Type() == Libs::Graphics::Prospero::ImageType::kColor2D && t.BaseLevel() == 0 && t.LastLevel() == 0 && t.BaseArray5() == 0 && t.Depth() == 0;
}

std::string ImageTrouble(const Inputs& in, Size output) {
	const auto of  = [](const char* image, const char* what) { return std::string("the ") + image + " image " + what; };
	const auto out = Tex(in.output);
	if (!Given(in.output)) return of("output", "is missing");
	if (!Single(out)) return of("output", "has more than one level or layer");
	if (std::ranges::find(kOutputFormats, Gpu::FormatOf(out)) == std::end(kOutputFormats)) return of("output", "has a format that it cannot write");
	if (out.MetaCompress()) return of("output", "is compressed"); // (writes from a shader do not keep it right)
	if (const Size size = Gpu::SizeOf(out); size.w < output.w || size.h < output.h) return of("output", "is too small");

	const struct {
		const char*          name;
		const Inputs::Image& image;
		bool                 needed, holds_picture;
	} inputs[] = {{"colour", in.color, true, true},
	              {"motion", in.motion, true, true},
	              {"depth", in.depth, true, true},
	              {"exposure", in.exposure, false, false},
	              {"particle mask", in.particle_mask, false, true}};
	for (const auto& i: inputs) {
		if (!Given(i.image)) {
			if (i.needed) return of(i.name, "is missing");
			continue;
		}
		const auto t = Tex(i.image);
		if (!Single(t)) return of(i.name, "has more than one level or layer");
		if (t.Base40() == out.Base40()) return of(i.name, "is the output as well");
		const Size size = Gpu::SizeOf(t);
		if (i.holds_picture && (in.x > size.w || in.render.w > size.w - in.x || in.y > size.h || in.render.h > size.h - in.y)) {
			return of(i.name, "is smaller than the picture");
		}
	}
	return {};
}

std::string NumberTrouble(const Inputs& in) {
	const float finite[] = {in.jitter[0],        in.jitter[1],        in.motion_scale[0], in.motion_scale[1],
	                        in.motion_offset[0], in.motion_offset[1], in.pre_exposure,    in.near_plane};
	if (!std::ranges::all_of(finite, [](float f) { return std::isfinite(f); })) return "a number is not finite";
	if (in.pre_exposure <= 0) return "the exposure is not positive";
	if (in.near_plane <= 0 || !(in.far_plane > in.near_plane)) return "the camera's planes make no sense";
	if (in.encoding >= kEncodings) return "there is no such encoding of colours";
	if (in.encoding != 0 && in.auto_exposure) return "encoded colours have no automatic exposure";
	if (in.particle_bits != 0 && !Given(in.particle_mask)) return "the particle mask has bits, but no image";
	if (in.sharpen && !(in.sharpness >= 0 && in.sharpness <= 1)) return "the sharpness is not between 0 and 1";
	return {};
}
} // namespace

std::string OutputTrouble(Size output) {
	const bool fits = output.w != 0 && output.h != 0 && output.w <= kLargestOutput.w && output.h <= kLargestOutput.h && output.w % kOutputSideMultiple == 0 &&
	                  output.h % kOutputSideMultiple == 0;
	return fits ? "" : "it cannot make a picture of this size";
}

std::string NetworkTrouble(Size network, Size output) {
	if (std::string wrong = OutputTrouble(output); !wrong.empty()) return wrong;
	return OutputTrouble(network.w <= output.w && network.h <= output.h ? network : Size {});
}

std::string Trouble(const Inputs& in, Size output, Size network) {
	const Size r = in.render;
	if (r.w == 0 || r.h == 0 || r.w > network.w || r.h > network.h) return "the picture is larger than the output, or empty";
	if (r.w * kMostScale < output.w || r.h * kMostScale < output.h) return "the picture is smaller than a fifth of the output";
	if (std::string wrong = NumberTrouble(in); !wrong.empty()) return wrong;
	return ImageTrouble(in, output);
}

DispatchParameters ParametersOf(const Inputs& in, bool reset) {
	DispatchParameters p {};
	p.output        = in.output.data();
	p.color         = in.color.data();
	p.motion        = in.motion.data();
	p.depth         = in.depth.data();
	p.exposure      = in.encoding == 0 && Given(in.exposure) ? in.exposure.data() : nullptr; // (encoded colours have their exposure in them)
	p.particle_mask = Given(in.particle_mask) ? in.particle_mask.data() : nullptr;
	p.pre_exposure  = in.pre_exposure;
	p.x             = in.x;
	p.y             = in.y;
	p.width         = in.render.w;
	p.height        = in.render.h;
	std::ranges::copy(in.jitter, p.jitter);
	std::ranges::copy(in.motion_scale, p.motion_scale);
	std::ranges::copy(in.motion_offset, p.motion_offset);
	p.depth_range[0] = in.near_plane;
	p.depth_range[1] = in.far_plane;
	p.reset          = reset ? 1 : 0;
	p.encoding       = in.encoding;
	p.particle_bits  = in.particle_bits;
	p.flags          = (in.reversed_depth ? kReversedDepth : 0u) | (in.auto_exposure ? kAutoExposure : 0u) | (in.sharpen ? kSharpen : 0u);
	p.sharpness      = in.sharpness;
	return p;
}

} // namespace Picture::Upscale::Qssr
