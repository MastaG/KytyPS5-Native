// up_bench: Kyty's FSR 3.1 upscaler without a game, pass by pass, on pictures made of a frame generation dump (fg_bench.cpp): the frame without its
// HUD, in linear light, read at the render size with a jitter of its own; the dump's depth and motion. 32-bit shaders against half precision in turns.
//
// up_bench <dump dir> <first n> <count> <render h> [--sharpen 0..1] [--loops N] [--depth FLAGS] [--out DIR] [--same] [--stats [--code DIR]]
#include "bench.h"

#include <FidelityFX/host/ffx_fsr3upscaler.h>

#include <cmath>

namespace {

struct Frame {
	Image          color, depth, motion;
	float          jitter[2];
	nlohmann::json j;
};
FfxResource Res(const Image& i, const wchar_t* name, bool write = false) {
	return ffxGetResourceVK(i.image, ffxGetImageResourceDescriptionVK(i.image, i.info, write ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY), name,
	                        write ? FFX_RESOURCE_STATE_UNORDERED_ACCESS : FFX_RESOURCE_STATE_COMPUTE_READ);
}
constexpr VkImageUsageFlags kWorking = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

struct Side {
	VkDeviceContext                         dc {};
	FfxInterface                            b {};
	alignas(64) FfxFsr3UpscalerContext      context {};
	Image                                   ddepth, dmotion, pdepth, reactive, composition;
	uint32_t                                rw, rh, ow, oh;
	uint64_t                                id = 0;

	void Make(bool half, uint32_t rw_, uint32_t rh_, uint32_t ow_, uint32_t oh_, uint32_t depth) {
		rw = rw_, rh = rh_, ow = ow_, oh = oh_;
		half_now          = half;
		dc                = {dev, phys, &ProcAddr};
		const size_t size = (ffxGetScratchMemorySizeVK(phys, 1) + 63u) & ~size_t {63};
		void*        mem  = std::aligned_alloc(64, size);
		std::memset(mem, 0, size);
		CHECK(ffxGetInterfaceVK(&b, ffxGetDeviceVK(&dc), mem, size, 1));
		real_create_pipeline      = b.fpCreatePipeline;
		real_capabilities         = b.fpGetDeviceCapabilities;
		b.fpCreatePipeline        = &CreatePipeline;
		b.fpGetDeviceCapabilities = &Capabilities;
		FfxFsr3UpscalerContextDescription d {};
		d.flags = FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE | FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE | ((depth & 1u) ? FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED : 0u) |
		          ((depth & 2u) ? FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE : 0u);
		d.maxRenderSize    = {rw, rh};
		d.maxUpscaleSize   = {ow, oh};
		d.backendInterface = b;
		CHECK(ffxFsr3UpscalerContextCreate(&context, &d));
		ddepth      = MakeImage(VK_FORMAT_R32_SFLOAT, rw, rh, kWorking);
		dmotion     = MakeImage(VK_FORMAT_R16G16_SFLOAT, rw, rh, kWorking);
		pdepth      = MakeImage(VK_FORMAT_R32_UINT, rw, rh, kWorking);
		reactive    = MakeImage(VK_FORMAT_R8_UNORM, rw, rh, kWorking);
		composition = MakeImage(VK_FORMAT_R8_UNORM, rw, rh, kWorking);
		Start();
		for (Image* i: {&ddepth, &dmotion, &pdepth, &reactive, &composition}) {
			Move(command, *i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
			const VkClearColorValue       zero {};
			const VkImageSubresourceRange all {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			vkCmdClearColorImage(command, i->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
			Move(command, *i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, i == &reactive || i == &composition ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL);
		}
		Finish();
	}
	// As upscale/fsr31/context.cpp's Record.
	void Run(const Frame& f, const Image& output, bool reset, float sharpen) {
		const auto&                        j = f.j;
		FfxFsr3UpscalerDispatchDescription d {};
		d.commandList                   = ffxGetCommandListVK(command);
		d.color                         = Res(f.color, L"color");
		d.depth                         = Res(f.depth, L"depth");
		d.motionVectors                 = Res(f.motion, L"motion");
		d.reactive                      = Res(reactive, L"reactive");
		d.transparencyAndComposition    = Res(composition, L"composition");
		d.output                        = Res(output, L"output", true);
		d.dilatedDepth                  = Res(ddepth, L"ddepth", true);
		d.dilatedMotionVectors          = Res(dmotion, L"dmotion", true);
		d.reconstructedPrevNearestDepth = Res(pdepth, L"pdepth", true);
		d.jitterOffset                  = {f.jitter[0], f.jitter[1]};
		const float gw = j["gw"], gh = j["gh"], sx = j["mv_scale"][0], sy = j["mv_scale"][1];
		d.motionVectorScale             = {sx * rw / gw, sy * rh / gh};
		d.renderSize                    = {rw, rh};
		d.upscaleSize                   = {ow, oh};
		d.frameTimeDelta                = j["frame_ms"];
		d.preExposure                   = 1.0f;
		d.reset                         = reset;
		d.cameraNear                    = j["near"];
		d.cameraFar                     = j["far"];
		d.cameraFovAngleVertical        = j["fov"];
		d.viewSpaceToMetersFactor       = 1.0f;
		d.enableSharpening              = sharpen >= 0;
		d.sharpness                     = std::max(sharpen, 0.0f);
		CHECK(ffxFsr3UpscalerContextDispatch(&context, &d));
		id++;
	}
};

float Halton(int i, int base) {
	float f = 1, r = 0;
	for (; i > 0; i /= base) f /= base, r += f * (i % base);
	return r;
}
uint16_t Half(float v) { // of a positive number
	if (!(v > 6.1e-5f)) return 0;
	uint32_t u;
	std::memcpy(&u, &v, 4);
	return static_cast<uint16_t>(std::min<uint32_t>((u - 0x38000000u + 0x1000u) >> 13u, 0x7bffu));
}
std::vector<float> ToLight(int format) { // of each code: PQ with 1 = 203 nits, or sRGB
	std::vector<float> t(format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? 1024 : 256);
	for (size_t i = 0; i < t.size(); i++) {
		const float c = static_cast<float>(i) / (t.size() - 1);
		if (t.size() == 1024) {
			const float p = std::pow(c, 1 / 78.84375f);
			t[i]          = std::pow(std::max(p - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * p), 1 / 0.1593017578125f) * 10000 / 203;
		} else {
			t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
		}
	}
	return t;
}

} // namespace

int main(int argc, char** argv) {
	if (argc < 5) return std::fprintf(stderr, "up_bench <dump dir> <first n> <count> <render h> [options]\n"), 2;
	const std::string dir   = argv[1];
	const int         first = std::atoi(argv[2]), count = std::atoi(argv[3]);
	const uint32_t    rh = std::atoi(argv[4]), rw = rh * 16 / 9;
	int               loops   = 25;
	float             sharpen = -1;
	bool              same    = false;
	uint32_t          depth   = 3;
	std::string       out;
	for (int i = 5; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "--same") same = true;
		else if (a == "--stats") stats = true;
		else if (i + 1 < argc && a == "--code") code_dir = argv[++i];
		else if (i + 1 < argc && a == "--loops") loops = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--sharpen") sharpen = std::atof(argv[++i]);
		else if (i + 1 < argc && a == "--depth") depth = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--out") out = argv[++i];
		else return std::fprintf(stderr, "unknown option %s\n", argv[i]), 2;
	}
	MakeDevice();
	static Side side[2];
	if (stats) {
		std::map<std::string, std::map<std::string, uint64_t>> of_side[2];
		for (int s = 0; s < 2; s++) {
			pipelines.clear();
			side[s].Make(s == 1 && !same, rw, rh, 3840, 2160, depth);
			of_side[s] = Stats(s == 0 ? "up-full" : "up-half");
		}
		for (auto& [name, a]: of_side[0]) {
			std::printf("%-36s", name.c_str());
			for (const char* k: {"Instructions", "Latency", "Inverse Throughput", "VGPRs", "VMEM Clause"})
				std::printf(" %s %llu/%llu", k, static_cast<unsigned long long>(a[k]), static_cast<unsigned long long>(of_side[1][name][k]));
			std::printf("\n");
		}
		return 0;
	}

	std::vector<Frame> frames;
	uint32_t           ow = 0, oh = 0;
	{
		std::map<int, nlohmann::json> lines;
		std::ifstream                 in(dir + "/fg-dump.jsonl");
		for (std::string l; std::getline(in, l);)
			if (auto j = nlohmann::json::parse(l, nullptr, false); !j.is_discarded()) lines[j["n"]] = j;
		Buffer up = MakeBuffer(static_cast<VkDeviceSize>(rw) * rh * 16);
		for (int k = first; k < first + count; k++) {
			if (!lines.count(k)) return std::fprintf(stderr, "no dump %d\n", k), 1;
			char name[32];
			std::snprintf(name, sizeof(name), "/fg-%03d.bin", k);
			std::ifstream     bin(dir + name, std::ios::binary);
			std::vector<char> bytes((std::istreambuf_iterator<char>(bin)), {});
			Frame             f;
			f.j              = lines[k];
			const uint32_t w = f.j["w"], h = f.j["h"], gw = f.j["gw"], gh = f.j["gh"];
			const int      format = f.j["vk_format"];
			ow = w, oh = h;
			f.jitter[0] = Halton(k - first + 1, 2) - 0.5f, f.jitter[1] = Halton(k - first + 1, 3) - 0.5f;
			const auto  light  = ToLight(format);
			const auto* pixels = reinterpret_cast<const uint32_t*>(bytes.data() + f.j["off"][f.j["hudless"] == 1 ? 4 : 0].get<uint64_t>());
			const auto* depths = reinterpret_cast<const uint32_t*>(bytes.data() + f.j["off"][2].get<uint64_t>());
			const auto* motion = reinterpret_cast<const uint32_t*>(bytes.data() + f.j["off"][3].get<uint64_t>());
			const int   bits   = light.size() == 1024 ? 10 : 8;
			auto*       color  = reinterpret_cast<uint16_t*>(up.data);
			auto*       d      = reinterpret_cast<uint32_t*>(up.data + static_cast<size_t>(rw) * rh * 8);
			auto*       m      = d + static_cast<size_t>(rw) * rh;
			for (uint32_t y = 0; y < rh; y++) {
				for (uint32_t x = 0; x < rw; x++) {
					// (Where the renderer's sample lies: the pixel's middle, less the jitter, as FSR takes it.)
					const uint32_t px = std::clamp<int>((x + 0.5f - f.jitter[0]) * w / rw, 0, w - 1), py = std::clamp<int>((y + 0.5f - f.jitter[1]) * h / rh, 0, h - 1);
					const uint32_t c = pixels[static_cast<size_t>(py) * w + px];
					for (int i = 0; i < 3; i++) *color++ = Half(light[c >> (bits * i) & ((1u << bits) - 1)]);
					*color++         = 0x3c00;
					const size_t g   = static_cast<size_t>(y * gh / rh) * gw + x * gw / rw;
					*d++ = depths[g], *m++ = motion[g];
				}
			}
			const auto usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			f.color          = MakeImage(VK_FORMAT_R16G16B16A16_SFLOAT, rw, rh, usage);
			f.depth          = MakeImage(VK_FORMAT_R32_SFLOAT, rw, rh, usage);
			f.motion         = MakeImage(VK_FORMAT_R16G16_SFLOAT, rw, rh, usage);
			Start();
			for (auto [img, at]: {std::pair {&f.color, 0}, {&f.depth, 8}, {&f.motion, 12}}) {
				Move(command, *img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
				const auto r = Whole(*img, static_cast<VkDeviceSize>(rw) * rh * at);
				vkCmdCopyBufferToImage(command, up.buffer, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
				Move(command, *img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			}
			Finish();
			frames.push_back(f);
		}
	}
	std::printf("render %ux%u -> %ux%u, sharpening %s\n", rw, rh, ow, oh, sharpen < 0 ? "off" : "on");
	Image output = MakeImage(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, kWorking);
	Start();
	Move(command, output, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
	Finish();
	Buffer back = MakeBuffer(static_cast<VkDeviceSize>(ow) * oh * 8);
	for (int s = 0; s < 2; s++) side[s].Make(s == 1 && !same, rw, rh, ow, oh, depth);

	std::map<std::string, std::vector<double>> pass[2];
	std::vector<std::string>                   order;
	std::vector<double>                        whole[2];
	for (int loop = 0; loop < loops + 4; loop++) {
		for (int m = 0; m < 4; m++) {
			const int s = (m + loop) & 1;
			isolate     = m >= 2;
			for (int k = 0; k < count; k++) {
				Start();
				vkCmdResetQueryPool(command, queries, 0, kQueries);
				used = 0;
				names.clear();
				const uint32_t begin = used++;
				FullBarrier(command);
				vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, begin);
				side[s].Run(frames[k], output, side[s].id == 0, sharpen);
				FullBarrier(command);
				const uint32_t end = used++;
				vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, end);
				const bool write = !out.empty() && loop == loops + 3 && !isolate && k > 0;
				if (write) {
					const auto r = Whole(output, 0);
					vkCmdCopyImageToBuffer(command, output.image, VK_IMAGE_LAYOUT_GENERAL, back.buffer, 1, &r);
				}
				Finish();
				if (write) {
					char name[64];
					std::snprintf(name, sizeof(name), "/%s-%03d.f16", s == 0 ? "full" : "half", first + k);
					std::ofstream(out + name, std::ios::binary).write(reinterpret_cast<char*>(back.data), static_cast<std::streamsize>(ow) * oh * 8);
				}
				if (loop < 4) continue;
				std::vector<uint64_t> t(used);
				CHECK(vkGetQueryPoolResults(dev, queries, 0, used, used * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
				const auto ms = [&](uint32_t a, uint32_t b) { return static_cast<double>(t[b] - t[a]) * tick_ns * 1e-6; };
				if (!isolate) {
					whole[s].push_back(ms(begin, end));
					continue;
				}
				std::map<std::string, double> sum;
				for (size_t i = 0; i < names.size(); i++) {
					if (!pass[0].count(names[i]) && !pass[1].count(names[i]) && !sum.count(names[i])) order.push_back(names[i]);
					sum[names[i]] += ms(1 + 2 * static_cast<uint32_t>(i), 2 + 2 * static_cast<uint32_t>(i));
				}
				for (auto& [name, v]: sum) pass[s][name].push_back(v);
			}
		}
	}
	const auto line = [](const char* name, const std::vector<double>& a, const std::vector<double>& b) {
		const double x = Quantile(a, 0.5), y = Quantile(b, 0.5);
		std::printf("%-36s %8.3f %8.3f %+6.1f%%  (%.3f-%.3f, %.3f-%.3f)\n", name, x, y, 100 * (y / x - 1), Quantile(a, 0.1), Quantile(a, 0.9), Quantile(b, 0.1), Quantile(b, 0.9));
	};
	std::printf("%-36s %8s %8s   ms, median, n %zu\n", "pass, alone between barriers", "32-bit", same ? "again" : "half", whole[0].size());
	for (const auto& name: order) line(name.c_str(), pass[0][name], pass[1][name]);
	line("a whole upscaled picture", whole[0], whole[1]);
	return 0;
}
