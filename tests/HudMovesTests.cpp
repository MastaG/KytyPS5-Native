// The shaders of the HUD that goes with the scene (graphics/picture/framegen/hud), run on made-up pictures: on the software driver of the build image, or on any
// other device there is. What must stay is held against makoHudPaste.comp to the bit; where an element goes is known, for it was drawn there.
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/framegen/hud/moves.h"
#include "graphics/picture/framegen/mako/shaders/makoHudPasteHdr.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoHudPasteSdr.spv.h"
#include "picture/check.h"
#include "softwareDevice.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace Hud = Picture::FrameGen::Hud;
namespace {

using namespace SoftwareDevice;

// Something drawn with a coverage of 0 to 1 at each of its pixels.
using Shape = std::function<float(int x, int y, float (&rgb)[3])>;
void Draw(Pixels& p, int left, int top, int w, int h, const Shape& shape) {
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			if (!p.Has(left + x, top + y)) continue;
			float       rgb[3] {};
			const float a    = shape(x, y, rgb);
			const auto  was  = p.At(left + x, top + y);
			const auto  over = [&](int below, float c) { return static_cast<int>(std::lround(static_cast<float>(below) * (1 - a) + c * a * static_cast<float>(p.Top()))); };
			p.Set(left + x, top + y, {over(was.r, rgb[0]), over(was.g, rgb[1]), over(was.b, rgb[2])});
		}
	}
}
// A sign as games have them: a white square with a dark mark in it and a soft edge. `kind`: another mark.
Shape Sign(int side, int kind, float opacity = 1) {
	return [=](int x, int y, float (&rgb)[3]) {
		const float dx = static_cast<float>(x) + 0.5f - static_cast<float>(side) / 2, dy = static_cast<float>(y) + 0.5f - static_cast<float>(side) / 2, half = static_cast<float>(side) / 2;
		const float edge = std::clamp(half - std::max(std::fabs(dx), std::fabs(dy)), 0.0f, 2.0f) / 2;
		const bool  mark = kind == 0 ? dx * dx + dy * dy < half * half / 4 : kind == 1 ? std::fabs(dx) + std::fabs(dy) < half / 2 : std::fabs(dx) < half / 5;
		for (float& c: rgb) c = mark ? 0.1f : 0.9f;
		return edge * opacity;
	};
}
Shape Panel(float r, float g, float b, float opacity) {
	return [=](int, int, float (&rgb)[3]) {
		rgb[0] = r, rgb[1] = g, rgb[2] = b;
		return opacity;
	};
}
// A map: a frame, and roads in it that turn.
Shape Map(int w, int h, float angle) {
	return [=](int x, int y, float (&rgb)[3]) {
		const float dx = static_cast<float>(x - w / 2), dy = static_cast<float>(y - h / 2);
		const bool  frame = x < 4 || y < 4 || x >= w - 4 || y >= h - 4;
		bool        road  = false;
		for (int i = 0; i < 4; i++) road = road || std::fabs(dx * std::sin(angle + static_cast<float>(i) * 0.8f) - dy * std::cos(angle + static_cast<float>(i) * 0.8f)) < 5;
		rgb[0] = frame || road ? 0.9f : 0.3f, rgb[1] = frame || road ? 0.9f : 0.5f, rgb[2] = frame || road ? 0.9f : 0.35f;
		return 0.7f;
	};
}

// ---- One pair of frames through the shaders

class Image: public SoftwareDevice::Image {
public:
	using SoftwareDevice::Image::Image;
	[[nodiscard]] Hud::Seen Seen() const { return {view, vk::ImageLayout::eGeneral}; }
};

void ToGeneral(vk::CommandBuffer c, const std::vector<const Image*>& images) {
	for (const auto* i: images) {
		vk::ImageMemoryBarrier b {};
		b.dstAccessMask    = vk::AccessFlagBits::eMemoryWrite;
		b.oldLayout        = vk::ImageLayout::eUndefined;
		b.newLayout        = vk::ImageLayout::eGeneral;
		b.image            = i->image;
		b.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		c.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands, {}, {}, {}, b);
	}
}

// makoHudPaste.comp as it is, by itself.
class OldPaste {
public:
	explicit OldPaste(bool ten) {
		auto& d = TheDevice().g.device;
		m_sampler = d.createSampler(vk::SamplerCreateInfo {}).value;
		using T   = vk::DescriptorType;
		const std::array<vk::DescriptorSetLayoutBinding, 3> bindings {{{0, T::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
		                                                               {1, T::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
		                                                               {2, T::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eCompute, nullptr}}};
		m_set = d.createDescriptorSetLayout(vk::DescriptorSetLayoutCreateInfo {.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR, .bindingCount = 3, .pBindings = bindings.data()}).value;
		const vk::PushConstantRange push {vk::ShaderStageFlagBits::eCompute, 0, 16};
		m_layout = d.createPipelineLayout(vk::PipelineLayoutCreateInfo {.setLayoutCount = 1, .pSetLayouts = &m_set, .pushConstantRangeCount = 1, .pPushConstantRanges = &push}).value;
		const auto module = d.createShaderModule(vk::ShaderModuleCreateInfo {.codeSize = ten ? sizeof(kMakoHudPasteHdrSpv) : sizeof(kMakoHudPasteSdrSpv), .pCode = ten ? kMakoHudPasteHdrSpv : kMakoHudPasteSdrSpv}).value;
		vk::ComputePipelineCreateInfo info {};
		info.stage  = vk::PipelineShaderStageCreateInfo {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"};
		info.layout = m_layout;
		m_pipeline  = d.createComputePipeline(nullptr, info).value;
		d.destroyShaderModule(module);
	}
	~OldPaste() {
		auto& d = TheDevice().g.device;
		d.destroyPipeline(m_pipeline);
		d.destroyPipelineLayout(m_layout);
		d.destroyDescriptorSetLayout(m_set);
		d.destroySampler(m_sampler);
	}
	void Put(vk::CommandBuffer c, Size size, const Hud::Limits& limits, const Image& real, const Image& bare, const Image& out) const {
		const struct {
			int32_t w, h;
			float   lo, hi;
		} constants {static_cast<int32_t>(size.w), static_cast<int32_t>(size.h), limits.lo, limits.hi};
		const std::array<vk::DescriptorImageInfo, 3> images {{{nullptr, out.view, vk::ImageLayout::eGeneral}, {m_sampler, real.view, vk::ImageLayout::eGeneral}, {m_sampler, bare.view, vk::ImageLayout::eGeneral}}};
		std::array<vk::WriteDescriptorSet, 3>        writes {};
		for (uint32_t i = 0; i < 3; i++) {
			writes[i].dstBinding      = i;
			writes[i].descriptorCount = 1;
			writes[i].descriptorType  = i == 0 ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eCombinedImageSampler;
			writes[i].pImageInfo      = &images[i];
		}
		c.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipeline);
		c.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_layout, 0, writes);
		c.pushConstants(m_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(constants), &constants);
		c.dispatch((size.w + 7) / 8, (size.h + 7) / 8, 1);
	}

private:
	vk::Sampler             m_sampler;
	vk::DescriptorSetLayout m_set;
	vk::PipelineLayout      m_layout;
	vk::Pipeline            m_pipeline;
};

Hud::Limits MakoLimits(bool ten) {
	const float step = 1.0f / (ten ? 1023.0f : 255.0f);
	return {.weigh = Hud::Limits::Weigh::Mako, .lo = 1.5f * step, .hi = 3 * step};
}

// While one lives, hudCells.comp is made with so few steps for its searches (its constant 0), that a shape of many cells comes to the bound.
class FewSteps {
public:
	explicit FewSteps(uint32_t steps) {
		TheDevice();
		s_steps = steps;
		s_make  = std::exchange(VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateComputePipelines, &Make);
	}
	~FewSteps() { VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateComputePipelines = s_make; }
	FewSteps(const FewSteps&)            = delete;
	FewSteps& operator=(const FewSteps&) = delete;

private:
	static VKAPI_ATTR VkResult VKAPI_CALL Make(VkDevice device, VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo* infos, const VkAllocationCallbacks* allocator,
	                                           VkPipeline* out) {
		const VkSpecializationMapEntry           entry {.constantID = 0, .offset = 0, .size = sizeof(s_steps)};
		const VkSpecializationInfo               steps {.mapEntryCount = 1, .pMapEntries = &entry, .dataSize = sizeof(s_steps), .pData = &s_steps};
		std::vector<VkComputePipelineCreateInfo> with(infos, infos + count);
		for (auto& info: with) info.stage.pSpecializationInfo = &steps; // (a shader without such a constant takes no notice)
		return s_make(device, cache, count, with.data(), allocator, out);
	}
	static inline uint32_t                     s_steps = 0;
	static inline PFN_vkCreateComputePipelines s_make  = nullptr;
};

struct Frame {
	Pixels real, bare;
};
struct Way {
	float x = 0, y = 0;
};
// How the passes run: over the whole picture, only where there is something for them (KYTY_FRAMEGEN_HUD_SKIP), and with that switch turned at every call.
enum class How : uint8_t { Everywhere, Skip, InTurns };

// What the frames of a sequence give: they go through the shaders one after the other, and the pictures between the last two come out. Every one goes through both ways
// (`in_turns`: all three), and what comes out of them is the same to the bit: the pictures, and what is counted.
class Run {
public:
	explicit Run(Size size, bool ten, std::optional<Hud::Limits> limits = {}, bool in_turns = false)
	    : m_size(size), m_ten(ten), m_limits(limits.value_or(MakoLimits(ten))), m_paste(ten), m_transfer(Bytes() * (in_turns ? 3 : 2)), m_guides(kGuideBytes), m_real(size, ten), m_bare(size, ten) {
		for (int i = 0; i < (in_turns ? 3 : 2); i++) {
			m_ways.push_back(std::make_unique<OneWay>(size, ten));
			CHECK(m_ways.back()->moves.Make({size}) == nullptr);
		}
		std::vector<const Image*> images {&m_real, &m_bare};
		for (const auto& w: m_ways) images.push_back(&w->out);
		TheDevice().Run([&](vk::CommandBuffer c) { ToGeneral(c, images); });
	}

	// The scene's way at a place of the picture (0 to 1), in pixels.
	std::function<Way(float x, float y)> scene = [](float, float) { return Way {}; };

	void Look(const Frame& f, bool follows = true) {
		Upload(f.real, m_real);
		Upload(f.bare, m_bare);
		auto* words = static_cast<uint32_t*>(m_guides.mapped);
		for (uint32_t y = 0; y < kGuides.h; y++) {
			for (uint32_t x = 0; x < kGuides.w; x++) {
				const Way w = scene((static_cast<float>(x) + 0.5f) / static_cast<float>(kGuides.w), (static_cast<float>(y) + 0.5f) / static_cast<float>(kGuides.h));
				// (previous = current + vector * scale, in pixels of the plane)
				words[kOffset / 4 + y * kGuides.w + x] = Half(-w.x * static_cast<float>(kGuides.w) / static_cast<float>(m_size.w) / kScale) |
				                                         static_cast<uint32_t>(Half(-w.y * static_cast<float>(kGuides.h) / static_cast<float>(m_size.h) / kScale)) << 16u;
			}
		}
		m_constants      = Hud::ConstantsFor(m_size, m_ten, m_limits, {kOffset, kGuides.w, kGuides, {kScale, kScale}});
		const auto pair  = m_pair.Looked(follows);
		m_constants.turn = pair.turn;
		m_before         = m_ways[0]->moves.Counted();
		TheDevice().Run([&](vk::CommandBuffer c) {
			for (size_t i = 0; i < m_ways.size(); i++) m_ways[i]->moves.Look(c, m_constants, pair.follows, Skips(i), m_real.Seen(), m_bare.Seen(), m_guides.buffer);
			Everything(c);
		});
		const auto all = m_ways[0]->moves.Counted();
		for (size_t i = 1; i < m_ways.size(); i++) {
			const auto skipped = m_ways[i]->moves.Counted();
			if (std::memcmp(&all, &skipped, sizeof(all)) != 0) std::fprintf(stderr, "everywhere: %s\nway %zu:    %s\n", Hud::Text(all, {}).c_str(), i, Hud::Text(skipped, {}).c_str());
			CHECK(std::memcmp(&all, &skipped, sizeof(all)) == 0);
		}
	}
	// The HUD of the frame looked at last on a picture made without it.
	Pixels Put(const Pixels& generated, float t) {
		auto constants = m_constants;
		constants.t    = t;
		std::memcpy(m_transfer.mapped, generated.px.data(), Bytes());
		TheDevice().Run([&](vk::CommandBuffer c) {
			Everything(c);
			for (const auto& w: m_ways) c.copyBufferToImage(m_transfer.buffer, w->out.image, vk::ImageLayout::eGeneral, w->out.Whole());
			Everything(c);
			for (size_t i = 0; i < m_ways.size(); i++) m_ways[i]->moves.Put(c, constants, m_ten, Skips(i), m_real.Seen(), m_bare.Seen(), m_ways[i]->out.view);
			Everything(c);
			for (size_t i = 0; i < m_ways.size(); i++) {
				auto where         = m_ways[i]->out.Whole();
				where.bufferOffset = i * Bytes();
				c.copyImageToBuffer(m_ways[i]->out.image, vk::ImageLayout::eGeneral, m_transfer.buffer, where);
			}
			Everything(c);
		});
		Pixels everywhere(m_size, m_ten);
		std::memcpy(everywhere.px.data(), m_transfer.mapped, Bytes());
		for (size_t i = 1; i < m_ways.size(); i++) {
			const auto* other = static_cast<const uint8_t*>(m_transfer.mapped) + i * Bytes();
			if (std::memcmp(everywhere.px.data(), other, Bytes()) == 0) continue;
			size_t n = 0, first = 0;
			for (size_t p = everywhere.px.size(); p-- > 0;) {
				uint32_t v;
				std::memcpy(&v, other + p * 4, 4);
				if (v != everywhere.px[p]) n++, first = p;
			}
			std::fprintf(stderr, "%ux%u, t %.2f: way %zu puts %zu pixels otherwise, the first at %zu,%zu (%s)\n", m_size.w, m_size.h, t, i, n, first % m_size.w, first / m_size.w, Hud::Text(Counted(), {}).c_str());
			CHECK(n == 0);
		}
		return everywhere;
	}
	Pixels PutAsBefore(const Pixels& generated) { // the generator's own way: MAKO FG's
		Upload(generated, Out());
		TheDevice().Run([&](vk::CommandBuffer c) { m_paste.Put(c, m_size, m_limits, m_real, m_bare, Out()); });
		return Download(Out());
	}
	Hud::Counts Counted() const { // of the last pair
		const auto now = m_ways[0]->moves.Counted();
		Hud::Counts c;
		std::array<uint32_t, 16> a {}, b {};
		std::memcpy(a.data(), &now, sizeof(now));
		std::memcpy(b.data(), &m_before, sizeof(now));
		for (size_t i = 0; i < a.size(); i++) a[i] -= b[i];
		std::memcpy(&c, a.data(), sizeof(c));
		return c;
	}

	Hud::Moves&    Moves(How how = How::Everywhere) { return m_ways[static_cast<size_t>(how)]->moves; }
	const Image&   Real() const { return m_real; }
	const Image&   Bare() const { return m_bare; }
	const Image&   Out() const { return m_ways[0]->out; }
	vk::Buffer     Guides() const { return m_guides.buffer; }
	Hud::Constants Constants() const { return m_constants; }
	const OldPaste& Paste() const { return m_paste; }
	const Hud::Limits& Limits() const { return m_limits; }
	void               Upload(const Pixels& p, const Image& to) {
		std::memcpy(m_transfer.mapped, p.px.data(), p.px.size() * 4);
		TheDevice().Run([&](vk::CommandBuffer c) {
			Everything(c);
			c.copyBufferToImage(m_transfer.buffer, to.image, vk::ImageLayout::eGeneral, to.Whole());
			Everything(c);
		});
	}

private:
	struct OneWay { // one of How
		Hud::Moves moves {TheDevice().g};
		Image      out;
		OneWay(Size size, bool ten): out(size, ten) {}
	};
	[[nodiscard]] uint64_t Bytes() const { return uint64_t {m_size.w} * m_size.h * 4; }
	[[nodiscard]] bool     Skips(size_t way) { return static_cast<How>(way) == How::InTurns ? m_calls++ % 4 >= 2 : static_cast<How>(way) == How::Skip; }

	static constexpr Size     kGuides {480, 270};
	static constexpr uint64_t kOffset = 4096, kGuideBytes = kOffset + uint64_t {480} * 270 * 4;
	static constexpr float    kScale  = 0.5f;

	static uint16_t Half(float v) {
		if (std::fabs(v) < 6.2e-5f) return 0;
		int         e = 0;
		const float m = std::frexp(std::fabs(v), &e); // 0.5 to 1
		const int   r = static_cast<int>(std::lround(m * 2048.0f)) + ((e + 13) << 10) ; // (a mantissa that rounds up carries on into the exponent)
		return static_cast<uint16_t>((v < 0 ? 0x8000 : 0) | (r));
	}
	Pixels Download(const Image& from) {
		TheDevice().Run([&](vk::CommandBuffer c) {
			Everything(c);
			c.copyImageToBuffer(from.image, vk::ImageLayout::eGeneral, m_transfer.buffer, from.Whole());
			Everything(c);
		});
		Pixels p(m_size, m_ten);
		std::memcpy(p.px.data(), m_transfer.mapped, p.px.size() * 4);
		return p;
	}

	const Size        m_size;
	const bool        m_ten;
	const Hud::Limits m_limits;
	OldPaste          m_paste;
	HostBuffer        m_transfer, m_guides;
	Image             m_real, m_bare;
	std::vector<std::unique_ptr<OneWay>> m_ways;
	unsigned          m_calls = 0; // of the way in turns: two so, two so. A frame has three calls: each of them comes both ways, and after each
	Hud::Constants    m_constants;
	Hud::Pair         m_pair;
	Hud::Counts       m_before;
};

struct Drawn {
	int   x = 0, y = 0, w = 0, h = 0;
	Shape shape;
};
Frame FrameOf(const Pixels& scene, const std::vector<Drawn>& hud) {
	Frame f {scene, scene};
	for (const auto& d: hud) Draw(f.real, d.x, d.y, d.w, d.h, d.shape);
	return f;
}
size_t Differing(const Pixels& a, const Pixels& b) {
	size_t n = 0;
	for (size_t i = 0; i < a.px.size(); i++) n += a.px[i] != b.px[i];
	return n;
}
constexpr std::array kPhases {1.0f / 3, 0.5f, 2.0f / 3};

// Everything as without the switch, to the bit, at every phase.
void AllAsBefore(Run& run, const Pixels& generated, const char* what) {
	const Pixels before = run.PutAsBefore(generated);
	for (const float t: kPhases) {
		const size_t n = Differing(run.Put(generated, t), before);
		if (n != 0) std::fprintf(stderr, "%s: %zu pixels are not as before (%s)\n", what, n, Hud::Text(run.Counted(), {}).c_str());
		CHECK(n == 0);
	}
}
// The element stands where it is at each phase, whole and at one place only: what is there is the real frame's, moved by whole pixels; everywhere else the picture
// is as generated. `at` is its place in the newer frame.
void StandsBetween(Run& run, const Frame& newer, const Pixels& generated, const std::vector<std::pair<Drawn, Way>>& moved, std::span<const float> phases = kPhases) {
	for (const float t: phases) {
		const Pixels out = run.Put(generated, t);
		Pixels       want = generated;
		std::vector<uint8_t> loose(want.px.size()); // a soft edge, and one pixel round the element: not compared
		for (const auto& [d, way]: moved) {
			const int sx = static_cast<int>(std::lround((1 - t) * way.x)), sy = static_cast<int>(std::lround((1 - t) * way.y));
			// (the way is measured: by a pixel at most it may be off)
			int best = -1, bx = 0, by = 0;
			for (int oy = -1; oy <= 1; oy++) {
				for (int ox = -1; ox <= 1; ox++) {
					int right = 0;
					for (int y = 3; y < d.h - 3; y++) {
						for (int x = 3; x < d.w - 3; x++) {
							const int px = d.x + x - sx + ox, py = d.y + y - sy + oy;
							right += out.Has(px, py) && out.px[static_cast<size_t>(py) * out.size.w + static_cast<size_t>(px)] == newer.real.px[static_cast<size_t>(d.y + y) * out.size.w + static_cast<size_t>(d.x + x)];
						}
					}
					if (right > best) best = right, bx = ox, by = oy;
				}
			}
			if (best != (d.h - 6) * (d.w - 6)) std::fprintf(stderr, "t %.2f: %d of %d pixels of the element at %d,%d are at its place (%s)\n", t, best, (d.h - 6) * (d.w - 6), d.x, d.y, Hud::Text(run.Counted(), {}).c_str());
			CHECK(best == (d.h - 6) * (d.w - 6));
			for (int y = -3; y < d.h + 3; y++) {
				for (int x = -3; x < d.w + 3; x++) {
					const int px = d.x + x - sx + bx, py = d.y + y - sy + by;
					if (out.Has(px, py)) loose[static_cast<size_t>(py) * out.size.w + static_cast<size_t>(px)] = 1;
				}
			}
		}
		size_t elsewhere = 0;
		for (size_t i = 0; i < out.px.size(); i++) elsewhere += loose[i] == 0 && out.px[i] != generated.px[i];
		if (elsewhere != 0) std::fprintf(stderr, "t %.2f: %zu pixels besides are not the generated picture's\n", t, elsewhere);
		CHECK(elsewhere == 0);
	}
}

constexpr std::array<Size, 4> kSizes {Size {1280, 720}, Size {1920, 1080}, Size {2560, 1440}, Size {3840, 2160}};
using KindTest = std::function<void(Size size, bool ten, int unit)>; // unit: pixels a 1080th of the height
void EachSize(bool ten, const KindTest& test) {
	for (const Size size: kSizes) test(size, ten, static_cast<int>(size.h) * 100 / 1080);
}
void EachKind(const KindTest& test) {
	for (const bool ten: {false, true}) EachSize(ten, test);
}
int Of(int px1080, int unit) { return px1080 * unit / 100; }

} // namespace

// ---- What stands still

PICTURE_TEST(StillHudIsAsBefore) {
	EachKind([](Size size, bool ten, int u) {
		const int             way = Of(60, u);
		const Pixels         a = Scene(size, ten, 0), b = Scene(size, ten, way), half = Scene(size, ten, way / 2);
		const std::vector hud {Drawn {Of(40, u), Of(30, u), Of(160, u), Of(12, u), Panel(0.9f, 0.5f, 0.5f, 1)}, Drawn {Of(1700, u), Of(40, u), Of(30, u), Of(30, u), Sign(Of(30, u), 1)},
		                           Drawn {Of(900, u), Of(500, u), Of(26, u), Of(26, u), Sign(Of(26, u), 0, 0.5f)}, Drawn {Of(300, u), Of(700, u), Of(200, u), Of(60, u), Panel(1, 1, 1, 0.1f)}};
		Run run(size, ten);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		run.Look(FrameOf(a, hud));
		run.Look(FrameOf(b, hud));
		CHECK(run.Counted().still == hud.size() && run.Counted().moved == 0 && run.Counted().pairs == 1 && run.Counted().left == 0);
		AllAsBefore(run, half, "a still HUD");
	});
}

// A map whose inside turns with the camera, in a frame that stands.
PICTURE_TEST(TurningMapIsAsBefore) {
	EachKind([](Size size, bool ten, int u) {
		const int    way = Of(80, u), w = Of(320, u), h = Of(180, u);
		const Pixels a = Scene(size, ten, 0), b = Scene(size, ten, way), half = Scene(size, ten, way / 2);
		Run          run(size, ten);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		for (const auto side: {std::pair {w, h}, std::pair {w * 2 / 3, h * 2 / 3}}) { // (the smaller one is not too large for an element)
			run.Look(FrameOf(a, {{Of(40, u), Of(850, u), side.first, side.second, Map(side.first, side.second, 0.2f)}}), false);
			run.Look(FrameOf(b, {{Of(40, u), Of(850, u), side.first, side.second, Map(side.first, side.second, 0.45f)}}));
			CHECK(run.Counted().moved == 0);
			AllAsBefore(run, half, "a turning map");
		}
	});
}

// A dark panel that lets the scene through shows only where that is bright: spots, which go with the scene. They stay.
PICTURE_TEST(DarkPanelIsAsBefore) {
	EachKind([](Size size, bool ten, int u) {
		const int  way   = Of(50, u);
		const auto night = [&](int gone) {
			Pixels p = Scene(size, ten, gone, 0, 1);
			for (int i = 0; i < 60; i++) {
				const int x = Of(static_cast<int>(Hash(static_cast<uint32_t>(i), 7) % 1800), u) + gone, y = Of(static_cast<int>(Hash(static_cast<uint32_t>(i), 9) % 1000), u), r = Of(12, u);
				Draw(p, x, y, r, r, [r](int px, int py, float (&rgb)[3]) {
					const float dx = static_cast<float>(px - r / 2), dy = static_cast<float>(py - r / 2);
					for (float& c: rgb) c = 0.7f;
					return std::clamp(1.2f - 2 * std::sqrt(dx * dx + dy * dy) / static_cast<float>(r), 0.0f, 1.0f);
				});
			}
			return p;
		};
		const std::vector hud {Drawn {Of(500, u), Of(400, u), Of(700, u), Of(500, u), Panel(0, 0, 0, 0.5f)}};
		Run               run(size, ten);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		run.Look(FrameOf(night(0), hud));
		run.Look(FrameOf(night(way), hud));
		CHECK(run.Counted().moved == 0 && run.Counted().veil > 0);
		AllAsBefore(run, night(way / 2), "a dark panel");
	});
}

// A row of alike marks, a compass say, that slides at a way of its own or stands while the camera turns: the scene's way tells nothing of it.
// (A case for each format: it is the longest one here, and parts of this program run side by side.)
static void RowOfAlike(bool ten_bit, int apart) {
	EachSize(ten_bit, [apart](Size size, bool ten, int u) {
		const int    way = Of(60, u), w = Of(8, u), h = Of(20, u);
		const Pixels a = Scene(size, ten, 0), b = Scene(size, ten, way), half = Scene(size, ten, way / 2);
		Run          run(size, ten);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		const int spacing = Of(apart, u);
		for (const int slides: {0, way / 5, way / 3, way / 2, way - spacing, way - spacing + 1, way}) { // (with way - spacing the neighbour stands just where the scene's way leads)
			const auto row = [&](int gone) {
				std::vector<Drawn> marks;
				for (int i = -10; i < 60; i++) {
					const int x = Of(500, u) + i * spacing + gone;
					if (x >= Of(500, u) && x < Of(1400, u)) marks.push_back({x, Of(60, u), w, h, Panel(0.95f, 0.95f, 0.95f, 0.9f)});
				}
				return marks;
			};
			run.Look(FrameOf(a, row(0)), false);
			run.Look(FrameOf(b, row(slides)));
			CHECK(run.Counted().moved == 0);
			AllAsBefore(run, half, "a row of alike marks");
		}
	});
}
PICTURE_TEST(RowOfAlike24ApartIsAsBefore) { RowOfAlike(false, 24); }
PICTURE_TEST(RowOfAlike33ApartIsAsBefore) { RowOfAlike(false, 33); }
PICTURE_TEST(RowOfAlike39ApartIsAsBefore) { RowOfAlike(false, 39); }
PICTURE_TEST(RowOfAlike24ApartIsAsBeforeIn10Bits) { RowOfAlike(true, 24); }
PICTURE_TEST(RowOfAlike33ApartIsAsBeforeIn10Bits) { RowOfAlike(true, 33); }
PICTURE_TEST(RowOfAlike39ApartIsAsBeforeIn10Bits) { RowOfAlike(true, 39); }

// ---- What goes with the scene

static void SignGoes(bool ten_bit, bool far) {
	EachSize(ten_bit, [far](Size size, bool ten, int u) {
		const int    side = Of(26, u);
		const Pixels a    = Scene(size, ten, 0);
		Run          run(size, ten);
		for (const auto& [wx, wy]: far ? std::array {std::pair {Of(105, u), 0}, std::pair {Of(400, u), -Of(20, u)}} : std::array {std::pair {-Of(31, u), Of(7, u)}, std::pair {5, 2}}) {
			const Pixels b = Scene(size, ten, wx), half = Scene(size, ten, wx / 2);
			for (const float opacity: {1.0f, 0.7f}) {
				run.scene = [&](float, float) { return Way {static_cast<float>(wx) + 2.5f, static_cast<float>(wy) - 1}; }; // (what stands behind it goes a little otherwise)
				const Drawn   was {Of(700, u), Of(500, u), side, side, Sign(side, 0, opacity)}, now {was.x + wx, was.y + wy, side, side, was.shape};
				const Drawn   still {Of(40, u), Of(30, u), Of(160, u), Of(12, u), Panel(0.9f, 0.5f, 0.5f, 1)};
				run.Look(FrameOf(a, {was}), false);
				const Frame newer = FrameOf(b, {now});
				run.Look(newer);
				StandsBetween(run, newer, half, {{now, {static_cast<float>(wx), static_cast<float>(wy)}}});
				CHECK(run.Counted().moved == 1);
				// With a bar that stands: that one is as before to the bit.
				run.Look(FrameOf(a, {was, still}), false);
				run.Look(FrameOf(b, {now, still}));
				CHECK(run.Counted().moved == 1 && run.Counted().still == 1);
				const Pixels out = run.Put(half, 0.5f), before = run.PutAsBefore(half);
				for (int y = still.y - 4; y < still.y + still.h + 4; y++) {
					for (int x = still.x - 4; x < still.x + still.w + 4; x++) {
						const size_t i = static_cast<size_t>(y) * size.w + static_cast<size_t>(x);
						CHECK(out.px[i] == before.px[i]);
					}
				}
			}
		}
	});
}
PICTURE_TEST(SignGoesWithTheScene) { SignGoes(false, false); }
PICTURE_TEST(SignGoesFarWithTheScene) { SignGoes(false, true); }
PICTURE_TEST(SignGoesWithTheSceneIn10Bits) { SignGoes(true, false); }
PICTURE_TEST(SignGoesFarWithTheSceneIn10Bits) { SignGoes(true, true); }

// An upscaler whose picture is smaller than the display, behind a title's last pass that scales it with a Catmull-Rom filter and puts the HUD on top. The picture
// without HUD comes the way that title has (adapters/hud/ways.h): it must be scaled alike, or each edge of the scene is an element, and the sign is lost among them.
struct Blocks { // a scene of hard edges, `way` pixels gone to the right
	Size size;
	int  way;
	[[nodiscard]] int At(int x, int y, int channel) const {
		x = std::clamp(x, 0, static_cast<int>(size.w) - 1) - way + 9000, y = std::clamp(y, 0, static_cast<int>(size.h) - 1);
		return 40 + static_cast<int>(Hash(static_cast<uint32_t>(x / 9), static_cast<uint32_t>(y / 9) * 3 + static_cast<uint32_t>(channel)) % 130);
	}
};
Pixels ScaledBy3To2(const Blocks& from, bool catmull_rom) {
	Pixels p({from.size.w * 3 / 2, from.size.h * 3 / 2}, false);
	std::array<std::array<float, 4>, 3> weight {}; // by the pixel's place in the pattern, of the 4 in a row round it
	std::array<int, 3>                  first {};
	for (int i = 0; i < 3; i++) {
		const float at = (static_cast<float>(i) + 0.5f) / 1.5f - 0.5f, low = std::floor(at), f = at - low;
		first[static_cast<size_t>(i)]  = static_cast<int>(low) - 1;
		weight[static_cast<size_t>(i)] = catmull_rom ? std::array {f * (-0.5f + f * (1 - 0.5f * f)), 1 + f * f * (-2.5f + 1.5f * f), f * (0.5f + f * (2 - 1.5f * f)), f * f * (-0.5f + 0.5f * f)}
		                                             : std::array {0.0f, 1 - f, f, 0.0f};
	}
	constexpr int                     kRound = 4; // pixels round the picture that the filter may ask for
	const int                         row = static_cast<int>(from.size.w) + 2 * kRound;
	std::vector<std::array<float, 3>> small(static_cast<size_t>(row) * (from.size.h + 2 * kRound));
	const auto                        at = [&](int x, int y) -> auto& { return small[static_cast<size_t>(y + kRound) * static_cast<size_t>(row) + static_cast<size_t>(x + kRound)]; };
	for (int y = -kRound; y < static_cast<int>(from.size.h) + kRound; y++) {
		for (int x = -kRound; x < static_cast<int>(from.size.w) + kRound; x++) at(x, y) = {static_cast<float>(from.At(x, y, 0)), static_cast<float>(from.At(x, y, 1)), static_cast<float>(from.At(x, y, 2))};
	}
	for (int y = 0; y < static_cast<int>(p.size.h); y++) {
		for (int x = 0; x < static_cast<int>(p.size.w); x++) {
			const size_t         px = static_cast<size_t>(x % 3), py = static_cast<size_t>(y % 3);
			std::array<float, 3> sum {};
			for (int k = 0; k < 16; k++) {
				const float w = weight[px][static_cast<size_t>(k % 4)] * weight[py][static_cast<size_t>(k / 4)];
				const auto& v = at(x / 3 * 2 + first[px] + k % 4, y / 3 * 2 + first[py] + k / 4);
				for (size_t i = 0; i < 3; i++) sum[i] += w * v[i];
			}
			int c[3];
			for (size_t i = 0; i < 3; i++) c[i] = std::clamp(static_cast<int>(std::lround(sum[i])), 0, 255);
			p.Set(x, y, {c[0], c[1], c[2]});
		}
	}
	return p;
}
PICTURE_TEST(SignBeforeAPictureThatIsScaledForTheDisplay) {
	namespace Ways = Picture::Adapters::Hud;
	Picture::Facts::TitleProfile title;
	title.framegen.without_hud.emplace().way = Picture::Facts::WithoutHud::Way::Display;
	const bool after_the_pass                = Ways::WaysFor(title, {.upscaler_draws = true}).display;
	for (const Size small: {Size {1280, 720}, Size {2560, 1440}}) {
		const Size size {small.w * 3 / 2, small.h * 3 / 2};
		const int  u = static_cast<int>(size.h) * 100 / 1080, side = Of(26, u), way = Of(48, u) / 6 * 6;
		const auto frame = [&](int gone, const Drawn& sign) {
			const Blocks scene {small, gone * 2 / 3};
			Frame        f {ScaledBy3To2(scene, true), ScaledBy3To2(scene, after_the_pass)};
			Draw(f.real, sign.x, sign.y, sign.w, sign.h, sign.shape);
			return f;
		};
		const Drawn was {Of(700, u), Of(500, u), side, side, Sign(side, 0)}, now {was.x + way, was.y, side, side, was.shape};
		Run         run(size, false);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		run.Look(frame(0, was));
		const Frame newer = frame(way, now);
		run.Look(newer);
		const auto c = run.Counted();
		if (c.moved != 1 || c.stray != 0) std::fprintf(stderr, "%ux%u: %s\n", size.w, size.h, Hud::Text(c, {}).c_str());
		CHECK(c.moved == 1 && c.still == 0 && c.unlike == 0 && c.stray == 0);
		StandsBetween(run, newer, ScaledBy3To2({small, way / 3}, true), {{now, {static_cast<float>(way), 0}}});
	}
}

// The next pair of the same turn, and one after a frame that was not looked at, where there is nothing to hold it against.
PICTURE_TEST(PairAfterPair) {
	constexpr Size kSize {1920, 1080};
	Run            run(kSize, true);
	run.scene       = [](float, float) { return Way {40, 0}; };
	const auto sign = [](int x) { return Drawn {x, 500, 26, 26, Sign(26, 0)}; };
	for (int i = 0; i < 5; i++) {
		const Frame f = FrameOf(Scene(kSize, true, i * 40), {sign(300 + i * 40)});
		run.Look(f);
		if (i != 0) StandsBetween(run, f, Scene(kSize, true, i * 40 - 20), {{sign(300 + i * 40), {40, 0}}});
	}
	run.Look(FrameOf(Scene(kSize, true, 200), {sign(500)}), false);
	CHECK(run.Counted().pairs == 0);
	AllAsBefore(run, Scene(kSize, true, 180), "a frame that does not follow");
}

// Several at once, each at the way of what stands behind it, beside a bar that stands and comes first in the picture; three of them look alike.
PICTURE_TEST(SeveralGoTheirOwnWays) {
	EachKind([](Size size, bool ten, int u) {
		const int side = Of(26, u);
		struct Mover {
			int x, y, way_x, way_y, kind;
		};
		constexpr std::array<Mover, 5> kMovers {{{300, 300, 60, 0, 0}, {700, 420, 110, -12, 1}, {1100, 280, 35, 6, 0}, {1500, 640, -45, 10, 2}, {820, 760, 150, 0, 0}}};
		const Drawn                        bar {Of(40, u), Of(30, u), Of(160, u), Of(30, u), Panel(0.9f, 0.5f, 0.5f, 1)};
		std::vector<Drawn>                 was {bar}, now {bar};
		std::vector<std::pair<Drawn, Way>> moved;
		for (const Mover& m: kMovers) {
			const int wx = Of(m.way_x, u), wy = Of(m.way_y, u);
			was.push_back({Of(m.x, u), Of(m.y, u), side, side, Sign(side, m.kind)});
			now.push_back({was.back().x + wx, was.back().y + wy, side, side, was.back().shape});
			moved.push_back({now.back(), {static_cast<float>(wx), static_cast<float>(wy)}});
		}
		Run run(size, ten);
		run.scene = [&](float x, float y) { // that of the nearest one
			const auto far = [&](const std::pair<Drawn, Way>& m) {
				return std::hypot(x * static_cast<float>(size.w) - static_cast<float>(m.first.x + side / 2), y * static_cast<float>(size.h) - static_cast<float>(m.first.y + side / 2));
			};
			return std::min_element(moved.begin(), moved.end(), [&](const auto& a, const auto& b) { return far(a) < far(b); })->second;
		};
		const Frame newer = FrameOf(Scene(size, ten, Of(60, u)), now);
		run.Look(FrameOf(Scene(size, ten, 0), was));
		run.Look(newer);
		CHECK(run.Counted().moved == kMovers.size() && run.Counted().still == 1);
		auto all = moved;
		all.push_back({bar, {}});
		StandsBetween(run, newer, Scene(size, ten, Of(30, u)), all);
	});
}

// Two that pass each other, at the ways of what stands behind them: beside each other a third of the way on, one on the other half way, changed about after that.
PICTURE_TEST(TwoThatCross) {
	EachKind([](Size size, bool ten, int u) {
		const int side = Of(26, u), near = Of(280, u), far = Of(40, u);
		Run       run(size, ten);
		// near goes from 600 to 880, far from 720 to 760, in the same row. (What is behind each at its place now goes its way.)
		run.scene = [&](float x, float) { return Way {static_cast<float>(x > 0.434f ? near : far), 0}; };
		const Drawn a0 {Of(600, u), Of(500, u), side, side, Sign(side, 0)}, b0 {Of(720, u), Of(500, u), side, side, Sign(side, 1)};
		const Drawn a1 {a0.x + near, a0.y, side, side, a0.shape}, b1 {b0.x + far, b0.y, side, side, b0.shape};
		const int   apart = side + 4 * static_cast<int>(Hud::GridFor(size).cell); // nearer, and they are one element
		CHECK(b0.x - a0.x >= apart && a1.x - b1.x >= apart);
		const Frame  newer = FrameOf(Scene(size, ten, far), {a1, b1});
		const Pixels half  = Scene(size, ten, far / 2);
		run.Look(FrameOf(Scene(size, ten, 0), {a0, b0}));
		run.Look(newer);
		CHECK(run.Counted().moved == 2);
		const Way a_way {static_cast<float>(near), 0}, b_way {static_cast<float>(far), 0};
		StandsBetween(run, newer, half, {{a1, a_way}, {b1, b_way}}, std::array {1.0f / 3, 2.0f / 3});
		StandsBetween(run, newer, half, {{b1, b_way}}, std::array {0.5f}); // the first of the picture lies above, and nothing of the other shows
	});
}

// One of the frame before may be two of the newest: it is the one that is much nearer to the scene's way, and the other one stays; or none, if neither is.
PICTURE_TEST(TwoThatClaimOne) {
	EachKind([](Size size, bool ten, int u) {
		const int side = Of(26, u), way = Of(160, u), off = Of(56, u), y = Of(500, u);
		Run       run(size, ten);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		const auto   at   = [&](int left, int top) { return Drawn {left, top, side, side, Sign(side, 0)}; };
		const Drawn  was  = at(Of(700, u), y);
		const Pixels a = Scene(size, ten, 0), b = Scene(size, ten, way), half = Scene(size, ten, way / 2);
		const Drawn  one = at(was.x + way, y), other = at(one.x + off, y);
		const Frame  newer = FrameOf(b, {one, other});
		run.Look(FrameOf(a, {was}), false);
		run.Look(newer);
		CHECK(run.Counted().moved == 1 && run.Counted().alike == 1);
		StandsBetween(run, newer, half, {{one, {static_cast<float>(way), 0}}, {other, {}}});
		run.Look(FrameOf(a, {was}), false);
		run.Look(FrameOf(b, {at(was.x + way, y - off / 2), at(was.x + way, y + off / 2)}));
		CHECK(run.Counted().moved == 0 && run.Counted().alike == 2);
		AllAsBefore(run, half, "two that claim one alike");
	});
}

// ---- What cannot be matched

PICTURE_TEST(NewAndGoneAreAsBefore) {
	EachKind([](Size size, bool ten, int u) {
		const int     side = Of(26, u), way = Of(70, u);
		const Pixels a = Scene(size, ten, 0), b = Scene(size, ten, way), half = Scene(size, ten, way / 2);
		Run           run(size, ten);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		const Drawn one {Of(700, u), Of(500, u), side, side, Sign(side, 0)}, other {Of(1500, u), Of(300, u), side, side, Sign(side, 0)}, wide {Of(770, u), Of(500, u), side * 2, side, Panel(1, 1, 1, 1)};
		const std::array<std::pair<std::vector<Drawn>, std::vector<Drawn>>, 4> cases {{
		    {{}, {one}},              // new
		    {{one}, {}},              // gone
		    {{one}, {other}},         // one gone, another come far off
		    {{one}, {wide}},          // of another size where it should be
		}};
		for (const auto& [was, now]: cases) {
			run.Look(FrameOf(a, was), false);
			run.Look(FrameOf(b, now));
			CHECK(run.Counted().moved == 0);
			AllAsBefore(run, half, "new, gone or changed");
		}
	});
}

// One that fades is found or not; it is where it belongs then, or as before, and nowhere else.
PICTURE_TEST(FadingOneGoesToItsPlaceOrStays) {
	EachKind([](Size size, bool ten, int u) {
		const int     side = Of(26, u), way = Of(70, u);
		const Pixels  a = Scene(size, ten, 0), b = Scene(size, ten, way), half = Scene(size, ten, way / 2);
		Run           run(size, ten);
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		for (const float opacity: {0.8f, 0.4f, 0.12f}) {
			const Drawn was {Of(700, u), Of(500, u), side, side, Sign(side, 0)}, now {was.x + way, was.y, side, side, Sign(side, 0, opacity)};
			const Frame newer = FrameOf(b, {now});
			run.Look(FrameOf(a, {was}), false);
			run.Look(newer);
			if (run.Counted().moved != 0) {
				StandsBetween(run, newer, half, {{now, {static_cast<float>(way), 0}}});
			} else {
				AllAsBefore(run, half, "one that fades");
			}
			CHECK(run.Counted().moved == 1 || opacity < 0.5f);
		}
	});
}

PICTURE_TEST(AtTheEdgeIsAsBefore) {
	constexpr Size kSize {1920, 1080};
	Run            run(kSize, false);
	run.scene = [](float, float) { return Way {60, 0}; };
	run.Look(FrameOf(Scene(kSize, false, 0), {{-20, 500, 40, 40, Sign(40, 0)}}));
	run.Look(FrameOf(Scene(kSize, false, 60), {{40, 500, 40, 40, Sign(40, 0)}}));
	CHECK(run.Counted().moved == 0);
	AllAsBefore(run, Scene(kSize, false, 30), "come in from the edge");
}

// ---- Rounding, and shapes that are hard

// In SDR three quarters of a real picture differ from the one without HUD by one step. That makes no element.
PICTURE_TEST(OneStepIsNoElement) {
	for (const bool ten: {false, true}) {
		constexpr Size kSize {1920, 1080};
		Run            run(kSize, ten);
		run.scene        = [](float, float) { return Way {40, 0}; };
		const auto noisy = [&](Frame f) {
			for (size_t i = 0; i < f.real.px.size(); i++) f.real.px[i] += Hash(static_cast<uint32_t>(i), 3) % 4 != 0 ? 1u : 0u; // (red; no scene comes near the top)
			return f;
		};
		run.Look(noisy(FrameOf(Scene(kSize, ten, 0), {{600, 500, 26, 26, Sign(26, 0)}})));
		run.Look(noisy(FrameOf(Scene(kSize, ten, 40), {{640, 500, 26, 26, Sign(26, 0)}})));
		CHECK(run.Counted().moved == 1 && run.Counted().still + run.Counted().unlike == 0 && run.Counted().stray == 0);
	}
}

// The picture's cells that `in` names, filled with a HUD's white.
Frame CellsOf(const Pixels& scene, const std::function<bool(int x, int y)>& in) {
	const Hud::Grid grid = Hud::GridFor(scene.size);
	const int       cell = static_cast<int>(grid.cell);
	Frame           f {scene, scene};
	for (int y = 0; y < static_cast<int>(scene.size.h) / cell * cell; y++) {
		for (int x = 0; x < static_cast<int>(scene.size.w) / cell * cell; x++) {
			if (in(x / cell, y / cell)) f.real.Set(x, y, {scene.Top() * 9 / 10, scene.Top() * 9 / 10, scene.Top() * 9 / 10});
		}
	}
	return f;
}
// A line that winds inwards, 1 cell wide with 3 between its turns (the cells are widened by one on each side).
std::vector<uint8_t> Spiral(int w, int h) {
	std::vector<uint8_t> cells(static_cast<size_t>(w) * static_cast<size_t>(h));
	int                  x = 0, y = 0, dx = 1, dy = 0, left = 0, top = 0, right = w - 1, bottom = h - 1;
	while (left <= right && top <= bottom) {
		cells[static_cast<size_t>(y * w + x)] = 1;
		if (x + dx > right || x + dx < left || y + dy > bottom || y + dy < top) {
			if (dx == 1) top += 4;
			if (dy == 1) right -= 4;
			if (dx == -1) bottom -= 4;
			if (dy == -1) left += 4;
			const int n = dx;
			dx          = -dy;
			dy          = n;
		}
		if (x + dx > right || x + dx < left || y + dy > bottom || y + dy < top) break;
		x += dx;
		y += dy;
	}
	return cells;
}

// Shapes whose cells are joined over the longest ways: each is one element, found within the bounds.
PICTURE_TEST(LongShapesAreOneElement) {
	for (const Size size: {Size {1920, 1080}, Size {3840, 2160}}) {
		const int    cell = static_cast<int>(Hud::GridFor(size).cell), w = static_cast<int>(size.w) / cell, h = static_cast<int>(size.h) / cell;
		Run          run(size, true);
		const Pixels scene  = Scene(size, true, 0);
		const auto   spiral = Spiral(w, h);
		const std::pair<const char*, std::function<bool(int, int)>> shapes[] {
		    {"spiral", [&](int x, int y) { return spiral[static_cast<size_t>(y * w + x)] != 0; }},
		    {"comb, its back below", [&](int x, int y) { return x % 4 == 0 || y == h - 1; }},
		    {"comb, its back on the right", [&](int x, int y) { return y % 4 == 0 || x == w - 1; }},
		    {"winding to and fro", [&](int x, int y) { return y % 4 == 0 || (y % 8 < 4 ? x == w - 1 : x == 0); }},
		    {"everything", [](int, int) { return true; }},
		};
		for (const auto& [name, in]: shapes) {
			run.Look(CellsOf(scene, in), false);
			run.Look(CellsOf(scene, in));
			const auto c = run.Counted();
			if (c.still != 1 || c.left != 0) std::fprintf(stderr, "%s at %ux%u: %s\n", name, size.w, size.h, Hud::Text(c, {}).c_str());
			CHECK(c.still == 1 && c.left == 0 && c.moved == 0);
			AllAsBefore(run, scene, name);
		}
	}
}

// A search that comes to its bound (made small here): the pair is left as before, to the bit, and so is the next one, which has nothing to be held against.
PICTURE_TEST(BoundOfASearchIsAsBefore) {
	EachKind([](Size size, bool ten, int u) {
		const int    cell = static_cast<int>(Hud::GridFor(size).cell), w = static_cast<int>(size.w) / cell, h = static_cast<int>(size.h) / cell, side = Of(26, u), way = Of(60, u);
		const auto   spiral = Spiral(w, h);
		const Pixels a = Scene(size, ten, 0), b = Scene(size, ten, way), half = Scene(size, ten, way / 2);
		const Frame  winding = CellsOf(b, [&](int x, int y) { return spiral[static_cast<size_t>(y * w + x)] != 0; });
		for (const uint32_t steps: {1u, 2u}) {
			const FewSteps few(steps);
			Run            run(size, ten);
			run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
			run.Look(FrameOf(a, {{Of(700, u), Of(500, u), side, side, Sign(side, 0)}}));
			run.Look(winding);
			CHECK(run.Counted().left == 1 && run.Counted().moved == 0);
			AllAsBefore(run, half, "a search that came to its bound");
			run.Look(FrameOf(a, {{Of(700, u), Of(500, u), side, side, Sign(side, 0)}}));
			CHECK(run.Counted().moved == 0);
			AllAsBefore(run, half, "the frame after it");
		}
	});
}

// Many blobs at random: as many elements as a plain search finds.
PICTURE_TEST(ElementsAreCountedRight) {
	constexpr Size kSize {1920, 1080};
	constexpr int  kW = 480, kH = 270;
	Run            run(kSize, true);
	const Pixels  scene = Scene(kSize, true, 0);
	for (const uint32_t one_of: {300u, 60u, 25u}) {
		std::vector<int> cells(kW * kH, 0);
		Frame            f {scene, scene};
		for (int y = 0; y < kH; y++) {
			for (int x = 0; x < kW; x++) {
				if (Hash(static_cast<uint32_t>(x), static_cast<uint32_t>(y) + 1000 * one_of) % one_of != 0) continue;
				for (int i = 0; i < 16; i++) f.real.Set(x * 4 + i % 4, y * 4 + i / 4, {900, 900, 900});
				for (int d = 0; d < 9; d++) {
					const int nx = x + d % 3 - 1, ny = y + d / 3 - 1;
					if (nx >= 0 && ny >= 0 && nx < kW && ny < kH) cells[static_cast<size_t>(ny * kW + nx)] = 1;
				}
			}
		}
		uint32_t         n = 0;
		std::vector<int> open;
		for (int i = 0; i < kW * kH; i++) {
			if (cells[static_cast<size_t>(i)] != 1) continue;
			n++;
			open = {i};
			cells[static_cast<size_t>(i)] = 2;
			while (!open.empty()) {
				const int at = open.back();
				open.pop_back();
				for (int d = 0; d < 9; d++) {
					const int x = at % kW + d % 3 - 1, y = at / kW + d / 3 - 1;
					if (x < 0 || y < 0 || x >= kW || y >= kH || cells[static_cast<size_t>(y * kW + x)] != 1) continue;
					cells[static_cast<size_t>(y * kW + x)] = 2;
					open.push_back(y * kW + x);
				}
			}
		}
		run.Look(f, false);
		run.Look(f);
		const auto c = run.Counted();
		if (n > Hud::kElements ? c.left != 1 : c.still != n) std::fprintf(stderr, "one of %u: %u elements by hand; %s\n", one_of, n, Hud::Text(c, {}).c_str());
		CHECK(n > Hud::kElements ? c.left == 1 && c.still == 0 : c.still == n && c.left == 0);
		AllAsBefore(run, scene, "blobs");
	}
}

// ---- FSR 3's way to weigh the HUD

PICTURE_TEST(Fsr3sWeights) {
	constexpr Size kSize {1280, 720};
	using W = Hud::Limits::Weigh;
	for (const W weigh: {W::Fsr3Srgb, W::Fsr3Pq, W::Fsr3Linear}) {
		const bool  ten  = weigh == W::Fsr3Pq;
		const float peak = weigh == W::Fsr3Pq ? 1000.0f : weigh == W::Fsr3Linear ? 80.0f : 1.0f;
		Run         run(kSize, ten, Hud::Limits {.weigh = weigh, .lo = 0.0015f, .peak = peak});
		const Pixels scene = Scene(kSize, ten, 0, 0, 170), gen = Scene(kSize, ten, 10, 0, 170);
		const Frame   f     = FrameOf(scene, {{100, 100, 60, 60, Sign(60, 0)}, {300, 100, 200, 60, Panel(1, 1, 1, 0.03f)}, {600, 100, 200, 60, Panel(0, 0, 0, 0.1f)}});
		run.Look(f, false);
		run.Look(f);
		CHECK(run.Counted().moved == 0);
		const Pixels out  = run.Put(gen, 0.5f);
		const auto    line = [&](int v) { // FidelityFX's RawRGBToLinear, by hand
            const double c = static_cast<double>(v) / scene.Top();
            if (weigh == W::Fsr3Srgb) return c < 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
            if (weigh == W::Fsr3Linear) return c;
            const double p = std::pow(c, 0.0126833);
            return std::pow(std::max(p - 0.835938, 0.0) / (18.8516 - 18.6875 * p), 6.27739) * 10000.0 / peak;
		};
		int most = 0, off = 0;
		for (int y = 0; y < 200; y++) {
			for (int x = 0; x < static_cast<int>(kSize.w); x++) {
				const Colour s = f.bare.At(x, y), r = f.real.At(x, y), g = gen.At(x, y), o = out.At(x, y);
				const std::array<std::array<int, 4>, 3> channels {{{s.r, r.r, g.r, o.r}, {s.g, r.g, g.g, o.g}, {s.b, r.b, g.b, o.b}}};
				double w = 0;
				bool   differs = false;
				for (const auto& c: channels) differs = differs || std::abs(c[0] - c[1]) > 0.0015 * scene.Top();
				for (const auto& c: channels) {
					const double a = line(c[0]), b = line(c[1]), m = std::max(a, b);
					w = std::max(w, std::clamp((1 - (m != 0 ? std::min(a, b) / m : 0)) / 0.1, 0.0, 1.0));
				}
				if (!differs) w = 0;
				for (const auto& c: channels) {
					const int d = std::abs(static_cast<int>(std::lround(c[2] * (1 - w) + c[1] * w)) - c[3]);
					most        = std::max(most, d);
					off += d != 0;
				}
			}
		}
		std::printf("  weigh %u: %d of %u channel values one step off\n", static_cast<unsigned>(weigh), off, 200 * kSize.w * 3);
		CHECK(most <= 1 && off < 2000);
	}
}

// FSR 3 takes the real frame's pixel already where that differs from the one without HUD by a step, as most of an SDR picture does. An element that moves is whole all the
// same: no such pixel of the scene lies on it, and it carries none along.
PICTURE_TEST(MovedOneIsWholeInRounding) {
	using W = Hud::Limits::Weigh;
	EachKind([](Size size, bool ten, int u) {
		const int  side = Of(26, u), way = Of(70, u), margin = 3 * static_cast<int>(Hud::GridFor(size).cell);
		const auto noisy = [](Frame f) {
			for (size_t i = 0; i < f.real.px.size(); i++) f.real.px[i] += Hash(static_cast<uint32_t>(i), 3) % 4 != 0 ? 0x00000001u << (f.real.ten ? 10u : 8u) : 0u; // (green; no scene comes near the top)
			return f;
		};
		// (In HDR a step is below FSR 3's limit: a smaller one here, for the other shader.)
		Run run(size, ten, Hud::Limits {.weigh = ten ? W::Fsr3Pq : W::Fsr3Srgb, .lo = ten ? 0.0005f : 0.0015f, .peak = ten ? 1000.0f : 1.0f});
		run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
		const Drawn  was {Of(700, u), Of(500, u), side, side, Sign(side, 0)}, now {was.x + way, was.y, side, side, was.shape};
		const Frame  newer = noisy(FrameOf(Scene(size, ten, way, 5, 60), {now}));
		const Pixels half  = Scene(size, ten, way / 2, 5, 60);
		run.Look(noisy(FrameOf(Scene(size, ten, 0, 5, 60), {was})), false);
		run.Look(newer);
		CHECK(run.Counted().moved == 1);
		for (const float t: kPhases) {
			const Pixels out = run.Put(half, t);
			const int    x0  = now.x - static_cast<int>(std::lround((1 - t) * static_cast<float>(way)));
			int          right = 0, carried = 0;
			for (int ox = -1; ox <= 1; ox++) { // (the way is measured: by a pixel at most it may be off)
				int n = 0;
				for (int y = 3; y < side - 3; y++) {
					for (int x = 3; x < side - 3; x++) n += out.At(x0 + x + ox, now.y + y).b == newer.real.At(now.x + x, now.y + y).b && out.At(x0 + x + ox, now.y + y).g == newer.real.At(now.x + x, now.y + y).g;
				}
				right = std::max(right, n);
			}
			// Where it stands in the newer frame there is the generated scene, none of the pixels of its cells.
			for (int y = 0; y < side; y++) {
				for (int x = std::max(0, x0 + side + margin - now.x); x < side; x++) carried += out.px[static_cast<size_t>(now.y + y) * size.w + static_cast<size_t>(now.x + x)] != half.px[static_cast<size_t>(now.y + y) * size.w + static_cast<size_t>(now.x + x)];
			}
			if (right != (side - 6) * (side - 6) || carried != 0) std::fprintf(stderr, "%ux%u, t %.2f: %d of %d pixels of the sign are the real frame's; %d others where it was\n", size.w, size.h, t, right, (side - 6) * (side - 6), carried);
			CHECK(right == (side - 6) * (side - 6) && carried == 0);
		}
	});
}

// ---- KYTY_FRAMEGEN_HUD_SKIP: the passes run only where there is something for them (every case above and below holds the two ways against each other, too)

// HUD comes and goes, from frame to frame and in both halves of the buffer, so that whatever an older frame left would show: in pictures whose sides are no multiple of a
// cell, with cells of each size.
static void HudComesAndGoes(Size size, uint32_t cell, bool ten) {
	CHECK(Hud::GridFor(size).cell == cell && size.w % cell != 0 && size.h % cell != 0);
	const int  w = static_cast<int>(size.w), h = static_cast<int>(size.h), u = h * 100 / 1080, side = Of(40, u), way = Of(60, u);
	enum class Kind { None, Pasted, Still, Moving, Many, Everywhere };
	using K = Kind;
	Run run(size, ten, {}, true);
	run.scene = [&](float, float) { return Way {static_cast<float>(way), 0}; };
	const Pixels scene = Scene(size, ten, 0);
	const auto   frame = [&](Kind kind, int n) {
		std::vector<Drawn> hud;
		if (kind == K::Still || kind == K::Moving) { // (the corner: cells that lie half outside)
			hud.push_back({w - Of(200, u), h - Of(30, u), Of(200, u), Of(30, u), Panel(0.9f, 0.9f, 0.9f, 1)});
			hud.push_back({Of(40, u), Of(30, u), Of(160, u), Of(30, u), Panel(0.9f, 0.5f, 0.5f, 1)});
		}
		if (kind == K::Moving) hud.push_back({Of(400, u) + n * way, Of(500, u), side, side, Sign(side, 0)});
		if (kind == K::Everywhere) hud.push_back({0, 0, w, h, Panel(1, 1, 1, 0.8f)});
		Frame f = FrameOf(scene, hud);
		const auto step = [&](int x, int y, int by) { // (red, by some steps of the format)
			Colour c = f.real.At(x, y);
			c.r += by;
			f.real.Set(x, y, c);
		};
		if (kind == K::Pasted) { // over the generator's limit, below that of an element: in two places and in the last pixel
			for (int y = 0; y < Of(50, u); y++) {
				for (int x = 0; x < Of(70, u); x++) step(Of(600, u) + x, Of(200, u) + y, 2), step(Of(1300, u) + x, Of(800, u) + y, 2);
			}
			step(w - 1, h - 1, 2);
		}
		if (kind == K::Many) {
			const int each = 5 * static_cast<int>(cell);
			for (int i = 0; i < 700; i++) {
				for (int k = 0; k < static_cast<int>(cell * cell); k++) step(each * (1 + i % 40) + k % static_cast<int>(cell), each * (1 + i / 40) + k / static_cast<int>(cell), 60);
			}
		}
		return f;
	};
	struct Next {
		Kind kind;
		bool follows = true;
	};
	constexpr Next kFrames[] {{K::Moving}, {K::Moving}, {K::Moving}, {K::None}, {K::None}, {K::None}, {K::Pasted}, {K::Pasted}, {K::Still}, {K::Still}, {K::Pasted}, {K::None}, {K::Moving, false},
	                          {K::Moving}, {K::Many}, {K::Many}, {K::None}, {K::Many}, {K::Still}, {K::None, false}, {K::Everywhere}, {K::Everywhere}, {K::Pasted}, {K::None}};
	const Pixels generated = Scene(size, ten, way / 2);
	uint32_t     moved = 0, still = 0, left = 0;
	int          n = 0;
	for (const auto& [kind, follows]: std::span(kFrames).first(cell == 16 ? 15 : std::size(kFrames))) { // (the largest picture: up to the first with too many elements)
		const Frame f = frame(kind, n++);
		run.Look(f, follows);
		const auto c = run.Counted();
		CHECK(c.pairs == (follows && n != 1 ? 1u : 0u));
		moved += c.moved, still += c.still, left += c.left;
		for (const float t: {0.5f, 0.25f}) { // (two pictures between the same two frames)
			const size_t put = Differing(run.Put(generated, t), generated);
			CHECK(kind == K::None ? put == 0 : put != 0);
		}
	}
	const uint32_t too_many = cell == 16 ? 1 : 3;
	if (moved != 3 || still < 4 || left != too_many) std::fprintf(stderr, "%ux%u: %u moved, %u still, %u left\n", size.w, size.h, moved, still, left);
	CHECK(moved == 3 && still >= 4 && left == too_many);
}
PICTURE_TEST(SkippedOrNotIsTheSameInCellsOf4) {
	for (const bool ten: {false, true}) HudComesAndGoes({1277, 717}, 4, ten);
}
PICTURE_TEST(SkippedOrNotIsTheSameInCellsOf8) { HudComesAndGoes({2557, 1435}, 8, false); }
PICTURE_TEST(SkippedOrNotIsTheSameInCellsOf8In10Bits) { HudComesAndGoes({2557, 1435}, 8, true); }
PICTURE_TEST(SkippedOrNotIsTheSameInCellsOf16) { HudComesAndGoes({3933, 2149}, 16, false); }
PICTURE_TEST(SkippedOrNotIsTheSameInCellsOf16In10Bits) { HudComesAndGoes({3933, 2149}, 16, true); }

// What runs: without HUD the first pass and one group that counts the pair, and nothing is put on; with some, what it needs.
PICTURE_TEST(NothingRunsWhereThereIsNoHud) {
	auto& d = TheDevice();
	if (!d.invocations) return (void)std::printf("  (this queue does not count invocations: not looked at)\n");
	constexpr Size kSize {1920, 1080};
	const uint64_t pixels = uint64_t {1920} * 1080, cells = uint64_t {480} * 272; // (whole groups of them)
	Run            run(kSize, true);
	const auto     counted = [&](const std::function<void(vk::CommandBuffer)>& record) {
		d.Run([&](vk::CommandBuffer c) {
			c.resetQueryPool(d.invocations, 0, 1);
			c.beginQuery(d.invocations, 0, {});
			record(c);
			Everything(c);
			c.endQuery(d.invocations, 0);
		});
		uint64_t n = 0;
		CHECK(d.g.device.getQueryPoolResults(d.invocations, 0, 1, sizeof(n), &n, 8, vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait) == vk::Result::eSuccess);
		return n;
	};
	for (const bool hud: {false, true, false}) { // (the last one: what the frames with HUD asked for is gone)
		const Pixels scene = Scene(kSize, true, 0);
		const Frame  f     = FrameOf(scene, hud ? std::vector {Drawn {640, 480, 32, 32, Panel(1, 1, 1, 1)}} : std::vector<Drawn> {});
		run.Look(f);
		run.Look(f);
		auto constants = run.Constants();
		constants.t    = 0.5f;
		constants.turn ^= 1u; // (the next frame, the same once more)
		std::array<uint64_t, 2> look {}, put {};
		for (const How how: {How::Everywhere, How::Skip}) {
			const auto k = static_cast<size_t>(how);
			look[k]      = counted([&](vk::CommandBuffer c) { run.Moves(how).Look(c, constants, true, how == How::Skip, run.Real().Seen(), run.Bare().Seen(), run.Guides()); });
			put[k]       = counted([&](vk::CommandBuffer c) { run.Moves(how).Put(c, constants, true, how == How::Skip, run.Real().Seen(), run.Bare().Seen(), run.Out().view); });
		}
		std::printf("  %s HUD: Look %llu and %llu, Put %llu and %llu invocations\n", hud ? "with" : "without", static_cast<unsigned long long>(look[0]), static_cast<unsigned long long>(look[1]),
		            static_cast<unsigned long long>(put[0]), static_cast<unsigned long long>(put[1]));
		CHECK(look[0] == pixels + 5 * cells + 64 + 2 * 64 * Hud::kElements + 3 * Hud::kElements && put[0] == pixels + cells);
		CHECK(look[1] == (hud ? pixels + 5 * cells + 64 + 5 * 64 : pixels + 64)); // (one element)
		CHECK(hud ? put[1] == cells + 64 * 64 : put[1] == 0);                     // (the panel's 16 groups of pixels, and those round them: one row of 64)
	}
}

// ---- How long it takes, on a machine whose GPU counts

// (On the software driver once, to see that it runs; the numbers are for a GPU: hud_moves_tests Time, and with KYTY_TESTS_QUEUE=compute on a queue of that kind)
PICTURE_TEST(TimeOfEachPart) {
	constexpr Size kSize {3840, 2160};
	auto&          d    = TheDevice();
	const int      times = d.g.physical_device.getProperties().deviceType == vk::PhysicalDeviceType::eCpu ? 1 : 200;
	const auto     sign = [](int x, int y) { return Drawn {x, y, 52, 52, Sign(52, 0)}; };
	const struct {
		const char* name;
		int         signs;
		bool        others;
	} kHuds[] {{"no HUD", 0, false}, {"a usual HUD", 3, true}, {"a full HUD", 200, true}};
	for (const auto& hud: kHuds) {
		Run run(kSize, true);
		run.scene = [](float, float) { return Way {200, 0}; };
		std::vector<Drawn> was, now;
		for (int i = 0; i < hud.signs; i++) {
			was.push_back(sign(300 + i % 20 * 150, 400 + i / 20 * 120 + i * i % 11 * 7));
			now.push_back(sign(500 + i % 20 * 150, 400 + i / 20 * 120 + i * i % 11 * 7));
		}
		for (auto* one: {&was, &now}) { // a map, bars and money
			if (!hud.others) continue;
			one->push_back({64, 1760, 640, 360, Map(640, 360, one == &was ? 0.1f : 0.2f)});
			one->push_back({64, 44, 344, 176, Panel(0.8f, 0.5f, 0.5f, 0.8f)});
			one->push_back({3472, 52, 300, 150, Panel(0.9f, 0.9f, 0.9f, 1)});
		}
		const Frame older = FrameOf(Scene(kSize, true, 0), was);
		run.Look(older);
		run.Look(FrameOf(Scene(kSize, true, 200), now));
		std::printf("%s, %zu elements drawn: %s\n", hud.name, now.size(), Hud::Text(run.Counted(), {}).c_str());
		CHECK(run.Counted().moved == std::min<uint32_t>(static_cast<uint32_t>(hud.signs), Hud::kMoving));
		::Image was_real(kSize, true), was_bare(kSize, true);
		d.Run([&](vk::CommandBuffer c) { ToGeneral(c, {&was_real, &was_bare}); });
		run.Upload(older.real, was_real);
		run.Upload(older.bare, was_bare);
		const char* names[] {"Look, without a frame before", "Look", "Put", "makoHudPaste.comp"};
		std::array<std::array<std::vector<double>, 4>, 2> ms;
		for (int i = 0; i < 2 * times; i++) { // (the two ways by turns: the GPU's clock is the same for both)
			const bool skip = i % 2 != 0;
			auto&      moves = run.Moves(skip ? How::Skip : How::Everywhere);
			auto       constants = run.Constants();
			d.Run([&](vk::CommandBuffer c) {
				c.resetQueryPool(d.queries, 0, 16);
				uint32_t   q    = 0;
				const auto mark = [&] {
					Everything(c);
					c.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, d.queries, q++);
				};
				mark();
				constants.turn ^= 1u;
				moves.Look(c, constants, false, skip, was_real.Seen(), was_bare.Seen(), run.Guides());
				mark();
				constants.turn ^= 1u;
				moves.Look(c, constants, true, skip, run.Real().Seen(), run.Bare().Seen(), run.Guides());
				mark();
				constants.t = 0.5f;
				moves.Put(c, constants, true, skip, run.Real().Seen(), run.Bare().Seen(), run.Out().view);
				mark();
				run.Paste().Put(c, kSize, run.Limits(), run.Real(), run.Bare(), run.Out());
				mark();
			});
			std::array<uint64_t, 5> ticks {};
			CHECK(d.g.device.getQueryPoolResults(d.queries, 0, 5, sizeof(ticks), ticks.data(), 8, vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait) == vk::Result::eSuccess);
			for (size_t k = 0; k < 4; k++) ms[skip][k].push_back(static_cast<double>(ticks[k + 1] - ticks[k]) * d.tick_ns / 1e6);
		}
		for (size_t k = 0; k < 4; k++) {
			for (auto& way: ms) std::sort(way[k].begin(), way[k].end());
			const auto& a = ms[0][k];
			const auto& b = ms[1][k];
			std::printf("  %-28s everywhere %.3f ms (9 of 10 below %.3f), only where there is HUD %.3f (%.3f); median of %zu each\n", names[k], a[a.size() / 2], a[a.size() * 9 / 10], b[b.size() / 2],
			            b[b.size() * 9 / 10], a.size());
		}
	}
}
