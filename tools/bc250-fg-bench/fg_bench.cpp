// fg_bench: replays dumps of the FSR 3 frame generator's inputs (KYTY_FRAMEGEN_DUMP) through the FidelityFX build of this tree, without a game:
// the GPU time of each pass, 32-bit shaders against half precision in turns in one process, and the generated pictures on disk (compare.py).
//
// fg_bench <dump dir> <first n> <count> [--loops N] [--hdr 0|1] [--depth FLAGS] [--out DIR] [--divisor D] [--same] [--a SIDE] [--b SIDE] [--stats [--code DIR]]
//   --a, --b: what each side runs: "32-bit", "half", "reads" (the main pass reads through the texture filter) or "half+reads"; with
//   "+fill" the inpainting weight in an image of its own. Its pictures are
//   full-*.raw (a) and half-*.raw (b).
//   --local-a, --local-b: a side's fallbacks to the current frame (Side::local; default 15, all of them).
//   --bare-b: side b gets the frame without HUD alone, so its pictures have none.
//   --hud-b still|moves: that, and the emulator's own HUD step (hud_put.h) puts the HUD on, as with KYTY_FRAMEGEN_HUD_MOVES=1; still: as if every frame were the
//   first. Its time is in that of the whole picture. (hud_paste.py)
//   --hud-skip: ... with KYTY_FRAMEGEN_HUD_SKIP=1.
//   --scene: the scene change value of each frame (not with --out). After one FSR shows copies of the real frame for four frames.
//   --same: both sides alike (how far two equal sides differ: the noise).
#include "bench.h"
#include "hud_put.h"

#include <FidelityFX/host/ffx_frameinterpolation.h>
#include <FidelityFX/host/ffx_opticalflow.h>

namespace {

// ---- A frame of the dump, and one FidelityFX with its history
struct Frame {
	Image          real, depth, motion, hudless;
	HudPut::Frame  hud;
	nlohmann::json j;
};
FfxResource Res(const Image& i, const wchar_t* name, bool write = false) {
	return ffxGetResourceVK(i.image, ffxGetImageResourceDescriptionVK(i.image, i.info, write ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY), name,
	                        write ? FFX_RESOURCE_STATE_UNORDERED_ACCESS : FFX_RESOURCE_STATE_COMPUTE_READ);
}
struct Side {
	VkDeviceContext                          dc {};
	void*                                    scratch = nullptr;
	FfxInterface                             b {};
	alignas(64) FfxOpticalflowContext        of {};
	alignas(64) FfxFrameInterpolationContext fi {};
	uint32_t                                 shared = 0;
	FfxResourceInternal                      flow {}, scd {}, ddepth {}, dmotion {}, pdepth {};
	uint64_t                                 id = 0;
	uint32_t                                 w, h, fw, fh;
	bool                                     hdr = false;

	void Make(bool half, bool reads, bool fill, uint32_t w_, uint32_t h_, uint32_t gw, uint32_t gh, uint32_t divisor, VkFormat format, bool hdr_, uint32_t depth) {
		w = w_, h = h_, fw = w / divisor, fh = h / divisor, hdr = hdr_;
		half_now            = half;
		dc.vkDevice         = dev;
		dc.vkPhysicalDevice = phys;
		dc.vkDeviceProcAddr = &ProcAddr;
		const size_t size   = (ffxGetScratchMemorySizeVK(phys, 3) + 63u) & ~size_t {63};
		scratch             = std::aligned_alloc(64, size);
		std::memset(scratch, 0, size);
		CHECK(ffxGetInterfaceVK(&b, ffxGetDeviceVK(&dc), scratch, size, 3));
		real_create_pipeline      = b.fpCreatePipeline;
		real_capabilities         = b.fpGetDeviceCapabilities;
		b.fpCreatePipeline        = &CreatePipeline;
		b.fpGetDeviceCapabilities = &Capabilities;
		FfxOpticalflowContextDescription od {};
		od.backendInterface = b;
		od.resolution       = {fw, fh};
		CHECK(ffxOpticalflowContextCreate(&of, &od));
		FfxFrameInterpolationContextDescription d {};
		d.flags = ((depth & 1u) ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INVERTED : 0u) | ((depth & 2u) ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INFINITE : 0u) |
		          (hdr ? FFX_FRAMEINTERPOLATION_ENABLE_HDR_COLOR_INPUT : 0u) | (reads ? KYTY_FFX_FRAMEINTERPOLATION_FILTERED_READS : 0u) |
		          (fill ? KYTY_FFX_FRAMEINTERPOLATION_FILL_IMAGE : 0u);
		d.maxRenderSize    = {gw, gh};
		d.displaySize      = {w, h};
		d.backBufferFormat = d.previousInterpolationSourceFormat = ffxGetSurfaceFormatVK(format);
		d.backendInterface                                       = b;
		CHECK(ffxFrameInterpolationContextCreate(&fi, &d));
		CHECK(b.fpCreateBackendContext(&b, FFX_EFFECT_SHAREDRESOURCES, nullptr, &shared));
		FfxOpticalflowSharedResourceDescriptions o {};
		CHECK(ffxOpticalflowGetSharedResourceDescriptions(&of, &o));
		CHECK(b.fpCreateResource(&b, &o.opticalFlowVector, shared, &flow));
		CHECK(b.fpCreateResource(&b, &o.opticalFlowSCD, shared, &scd));
		FfxFrameInterpolationSharedResourceDescriptions r {};
		CHECK(ffxFrameInterpolationGetSharedResourceDescriptions(&fi, &r));
		CHECK(b.fpCreateResource(&b, &r.dilatedDepth, shared, &ddepth));
		CHECK(b.fpCreateResource(&b, &r.dilatedMotionVectors, shared, &dmotion));
		CHECK(b.fpCreateResource(&b, &r.reconstructedPrevNearestDepth, shared, &pdepth));
	}
	bool  bare  = false; // --bare-b
	float local = 15.0f; // the fallbacks to the current frame: 1 where the frames differ, + 2 at the border, + 4 at a still occluder, + 8 the steadier mask
	// As fsr3/generator.cpp's Record: fixed 2x, optical flow on the frame itself.
	void Run(const Frame& f, const Image& output, bool reset) {
		const auto  list = ffxGetCommandListVK(command);
		const auto& j    = f.j;
		const auto  tf   = hdr ? FFX_BACKBUFFER_TRANSFER_FUNCTION_PQ : FFX_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
		const float peak = hdr ? 1000.0f : 1.0f;
		const uint32_t gw = j["gw"], gh = j["gh"];
		FfxFrameInterpolationPrepareDescription p {};
		p.commandList             = list;
		p.renderSize              = {gw, gh};
		p.jitterOffset            = {j["jitter"][0], j["jitter"][1]};
		p.motionVectorScale       = {j["mv_scale"][0], j["mv_scale"][1]};
		p.frameTimeDelta          = j["frame_ms"];
		p.cameraNear              = j["near"];
		p.cameraFar               = j["far"];
		p.viewSpaceToMetersFactor = 1.0f;
		p.cameraFovAngleVertical  = j["fov"];
		p.depth                   = Res(f.depth, L"depth");
		p.motionVectors           = Res(f.motion, L"motion");
		p.frameID                 = id;
		p.dilatedDepth            = b.fpGetResource(&b, ddepth);
		p.dilatedMotionVectors    = b.fpGetResource(&b, dmotion);
		p.reconstructedPrevDepth  = b.fpGetResource(&b, pdepth);
		CHECK(ffxFrameInterpolationPrepare(&fi, &p));
		const FfxResource real = Res(f.real, L"real"), without_hud = f.hudless.image ? Res(f.hudless, L"hudless") : FfxResource {};
		FfxOpticalflowDispatchDescription o {};
		o.commandList                = list;
		o.color                      = f.hudless.image ? without_hud : real;
		o.opticalFlowVector          = b.fpGetResource(&b, flow);
		o.opticalFlowSCD             = b.fpGetResource(&b, scd);
		o.reset                      = reset;
		o.backbufferTransferFunction = tf;
		o.minMaxLuminance            = {0.0f, peak};
		CHECK(ffxOpticalflowContextDispatch(&of, &o));
		const auto fv = b.fpGetResource(&b, flow);
		FfxFrameInterpolationDispatchDescription d {};
		d.commandList                     = list;
		d.displaySize                     = {w, h};
		d.renderSize                      = {gw, gh};
		d.currentBackBuffer               = bare ? without_hud : real;
		d.currentBackBuffer_HUDLess       = bare ? FfxResource {} : without_hud;
		d.output                          = Res(output, L"output", true);
		d.interpolationRect               = {0, 0, (int)w, (int)h};
		d.opticalFlowVector               = fv;
		d.opticalFlowSceneChangeDetection = b.fpGetResource(&b, scd);
		d.opticalFlowBufferSize           = {fv.description.width, fv.description.height};
		d.opticalFlowScale                = {1.0f / fw, 1.0f / fh};
		d.opticalFlowBlockSize            = 8;
		d.cameraNear                      = j["near"];
		d.cameraFar                       = j["far"];
		d.cameraFovAngleVertical          = j["fov"];
		d.viewSpaceToMetersFactor         = 1.0f;
		d.frameTimeDelta                  = j["frame_ms"];
		d.reset                           = reset;
		d.backBufferTransferFunction      = tf;
		d.minMaxLuminance[1]              = peak;
		d.frameID                         = id;
		d.dilatedDepth                    = b.fpGetResource(&b, ddepth);
		d.dilatedMotionVectors            = b.fpGetResource(&b, dmotion);
		d.reconstructedPrevDepth          = b.fpGetResource(&b, pdepth);
		d.kytyLocal[0] = local, d.kytyLocal[1] = 0.10f, d.kytyLocal[2] = 0.30f;
		CHECK(ffxFrameInterpolationDispatch(&fi, &d));
		id++;
	}
};

} // namespace

int main(int argc, char** argv) {
	if (argc < 4) return std::fprintf(stderr, "fg_bench <dump dir> <first n> <count> [options]\n"), 2;
	const std::string dir   = argv[1];
	const int         first = std::atoi(argv[2]), count = std::atoi(argv[3]);
	int               loops = 40;
	bool              hdr = true, scene = false;
	std::string       of[2] = {"32-bit", "half"}; // what each side runs
	float             local[2] = {15.0f, 15.0f};
	bool              bare_b   = false, hud_skip = false;
	std::string       hud_b;
	uint32_t          depth = 3, divisor = 2;
	std::string       out;
	for (int i = 4; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "--scene") scene = true;
		else if (a == "--same") of[1] = of[0];
		else if (i + 1 < argc && (a == "--a" || a == "--b")) of[a == "--b"] = argv[++i];
		else if (i + 1 < argc && (a == "--local-a" || a == "--local-b")) local[a == "--local-b"] = std::strtof(argv[++i], nullptr);
		else if (a == "--bare-b") bare_b = true;
		else if (i + 1 < argc && a == "--hud-b") hud_b = argv[++i], bare_b = true;
		else if (a == "--hud-skip") hud_skip = true;
		else if (a == "--stats") stats = true;
		else if (i + 1 < argc && a == "--code") code_dir = argv[++i];
		else if (i + 1 < argc && a == "--loops") loops = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--hdr") hdr = std::atoi(argv[++i]) != 0;
		else if (i + 1 < argc && a == "--depth") depth = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--divisor") divisor = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--out") out = argv[++i];
		else return std::fprintf(stderr, "unknown option %s\n", argv[i]), 2;
	}

	if (!hud_b.empty() && hud_b != "still" && hud_b != "moves") return std::fprintf(stderr, "--hud-b still or moves\n"), 2;
	const auto half  = [&](int s) { return of[s].find("half") != std::string::npos; };
	const auto reads = [&](int s) { return of[s].find("reads") != std::string::npos; };
	const auto fill  = [&](int s) { return of[s].find("fill") != std::string::npos; };
	MakeDevice();
	if (stats) {
		std::map<std::string, std::map<std::string, uint64_t>> of_side[2];
		for (int s = 0; s < 2; s++) {
			static Side side[2];
			pipelines.clear();
			side[s].Make(half(s), reads(s), fill(s), 2560, 1440, 1280, 720, divisor, VK_FORMAT_A2B10G10R10_UNORM_PACK32, hdr, depth);
			of_side[s] = Stats(s == 0 ? "full" : "half");
		}
		const char* shown[] = {"Code Size", "Instructions", "Latency", "Inverse Throughput", "VGPRs", "VMEM Clause"};
		std::printf("%-40s", "pass (32-bit / half)");
		for (const char* k: shown) std::printf(" %19s", k);
		std::printf("\n");
		for (auto& [name, a]: of_side[0]) {
			auto& b = of_side[1][name];
			std::printf("%-40s", name.c_str());
			for (const char* k: shown) std::printf(" %9llu/%9llu", static_cast<unsigned long long>(a[k]), static_cast<unsigned long long>(b[k]));
			std::printf("\n");
		}
		return 0;
	}

	// The frames
	std::vector<Frame> frames;
	{
		std::map<int, nlohmann::json> lines;
		std::ifstream                 in(dir + "/fg-dump.jsonl");
		for (std::string l; std::getline(in, l);)
			if (auto j = nlohmann::json::parse(l, nullptr, false); !j.is_discarded()) lines[j["n"]] = j;
		Buffer up {};
		for (int k = first; k < first + count; k++) {
			if (!lines.count(k)) return std::fprintf(stderr, "no dump %d\n", k), 1;
			char name[32];
			std::snprintf(name, sizeof(name), "/fg-%03d.bin", k);
			std::ifstream     bin(dir + name, std::ios::binary);
			std::vector<char> bytes((std::istreambuf_iterator<char>(bin)), {});
			if (!up.data) up = MakeBuffer(bytes.size() + 4096);
			std::memcpy(up.data, bytes.data(), bytes.size());
			Frame f;
			f.j                 = lines[k];
			const uint32_t w = f.j["w"], h = f.j["h"], gw = f.j["gw"], gh = f.j["gh"];
			const auto     format = static_cast<VkFormat>(static_cast<int>(f.j["vk_format"]));
			const auto     usage  = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			f.real                = MakeImage(format, w, h, usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
			f.depth               = MakeImage(VK_FORMAT_R32_SFLOAT, gw, gh, usage);
			f.motion              = MakeImage(VK_FORMAT_R16G16_SFLOAT, gw, gh, usage);
			if (f.j["hudless"] == 1) f.hudless = MakeImage(format, w, h, usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
			Start();
			for (auto [img, part]: {std::pair {&f.real, 0}, {&f.depth, 2}, {&f.motion, 3}, {&f.hudless, 4}}) {
				if (!img->image) continue;
				Move(command, *img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
				const auto r = Whole(*img, f.j["off"][part]);
				vkCmdCopyBufferToImage(command, up.buffer, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
				Move(command, *img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			}
			Finish();
			if (!hud_b.empty()) {
				if (!f.hudless.image) return std::fprintf(stderr, "dump %d has no picture without HUD\n", k), 1;
				const auto vectors = MakeBuffer(static_cast<VkDeviceSize>(gw) * gh * 4);
				std::memcpy(vectors.data, bytes.data() + static_cast<size_t>(f.j["off"][3]), static_cast<size_t>(gw) * gh * 4);
				f.hud = {f.real.image, f.hudless.image, vectors.buffer, gw, gh, {f.j["mv_scale"][0], f.j["mv_scale"][1]}};
			}
			frames.push_back(f);
		}
	}
	const uint32_t w = frames[0].j["w"], h = frames[0].j["h"], gw = frames[0].j["gw"], gh = frames[0].j["gh"];
	const auto     format = static_cast<VkFormat>(static_cast<int>(frames[0].j["vk_format"]));
	std::printf("frames %ux%u, format %d, guides %ux%u, hudless %d, optical flow %ux%u, %s\n", w, h, format, gw, gh, frames[0].hudless.image ? 1 : 0, w / divisor,
	            h / divisor, hdr ? "PQ" : "SDR");
	Image output = MakeImage(format, w, h, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	Start();
	Move(command, output, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
	Finish();
	Buffer back = MakeBuffer(static_cast<VkDeviceSize>(w) * h * 4);

	static Side side[2];
	for (int s = 0; s < 2; s++) side[s].Make(half(s), reads(s), fill(s), w, h, gw, gh, divisor, format, hdr, depth), side[s].local = local[s], side[s].bare = s == 1 && bare_b;
	const char* label[2] = {of[0].c_str(), of[1].c_str()};
	std::unique_ptr<HudPut> hud;
	if (!hud_b.empty()) hud = std::make_unique<HudPut>(instance, phys, dev, w, h, format, hdr, hud_skip);

	// In turns: a run through the frames alone (whole time) and one pass by pass, of each side. The history goes on over the seam between the last
	// frame and the first; that frame is not counted. The first four runs warm up (FSR leaves optical flow out of its first ten frames).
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
				side[s].Run(frames[k], output, side[s].id == 0);
				if (s == 1 && hud) {
					FullBarrier(command);
					hud->Look(command, frames[k].hud, hud_b == "moves" && k > 0);
					hud->Put(command, frames[k].hud, output.image, 0.5f);
				}
				FullBarrier(command);
				const uint32_t end = used++;
				vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, end);
				const bool scd = scene && loop == loops + 3 && !isolate;
				if (scd) {
					const auto r = side[s].b.fpGetResource(&side[s].b, side[s].scd);
					Image      i;
					i.image       = reinterpret_cast<VkImage>(r.resource);
					i.info.extent = {3, 1, 1};
					const auto c  = Whole(i, 0);
					FullBarrier(command);
					vkCmdCopyImageToBuffer(command, i.image, VK_IMAGE_LAYOUT_GENERAL, back.buffer, 1, &c);
				}
				const bool write = !out.empty() && loop == loops + 3 && !isolate && k > 0;
				if (write) {
					const auto r = Whole(output, 0);
					vkCmdCopyImageToBuffer(command, output.image, VK_IMAGE_LAYOUT_GENERAL, back.buffer, 1, &r);
				}
				Finish();
				if (scd) {
					float    value;
					uint32_t history;
					std::memcpy(&value, back.data, 4), std::memcpy(&history, back.data + 4, 4);
					std::printf("%s frame %d: scene change %.5f (over 0.45: one), of the last four frames %x\n", label[s], first + k, value, history & 0xfu);
				}
				if (write) {
					char name[64];
					std::snprintf(name, sizeof(name), "/%s-%03d.raw", s == 0 ? "full" : "half", first + k);
					std::ofstream(out + name, std::ios::binary).write(reinterpret_cast<char*>(back.data), static_cast<std::streamsize>(w) * h * 4);
				}
				if (loop < 4 || k == 0) continue;
				std::vector<uint64_t> t(used);
				CHECK(vkGetQueryPoolResults(dev, queries, 0, used, used * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
				const auto ms = [&](uint32_t a, uint32_t b) { return static_cast<double>(t[b] - t[a]) * tick_ns * 1e-6; };
				if (!isolate) {
					whole[s].push_back(ms(begin, end));
				} else {
					std::map<std::string, double> sum; // (optical flow runs three of its passes on every level)
					for (size_t i = 0; i < names.size(); i++) {
						if (!pass[0].count(names[i]) && !pass[1].count(names[i]) && !sum.count(names[i])) order.push_back(names[i]);
						sum[names[i]] += ms(1 + 2 * static_cast<uint32_t>(i), 2 + 2 * static_cast<uint32_t>(i));
					}
					for (auto& [name, v]: sum) pass[s][name].push_back(v);
				}
			}
		}
		if (loop % 20 == 5) std::fprintf(stderr, "clock %s Hz\n", Clock().c_str());
	}
	if (hud) std::printf("the HUD step: %s\n", hud->Counted().c_str());
	std::printf("%-40s %10s %10s %8s   ms, median (p10-p90), n %zu\n", "pass, alone between barriers", label[0], label[1], "change", whole[0].size());
	double total[2] {};
	for (const auto& name: order) {
		const double a = Quantile(pass[0][name], 0.5), b = Quantile(pass[1][name], 0.5);
		total[0] += a, total[1] += b;
		std::printf("%-40s %10.3f %10.3f %+7.1f%%   (%.3f-%.3f, %.3f-%.3f)\n", name.c_str(), a, b, 100 * (b / a - 1), Quantile(pass[0][name], 0.1),
		            Quantile(pass[0][name], 0.9), Quantile(pass[1][name], 0.1), Quantile(pass[1][name], 0.9));
	}
	std::printf("%-40s %10.3f %10.3f %+7.1f%%\n", "sum", total[0], total[1], 100 * (total[1] / total[0] - 1));
	const double a = Quantile(whole[0], 0.5), b = Quantile(whole[1], 0.5);
	std::printf("%-40s %10.3f %10.3f %+7.1f%%   (%.3f-%.3f, %.3f-%.3f)\n", "a whole generated picture", a, b, 100 * (b / a - 1), Quantile(whole[0], 0.1),
	            Quantile(whole[0], 0.9), Quantile(whole[1], 0.1), Quantile(whole[1], 0.9));
	return 0;
}
