#include "graphics/picture/adapters/guideCopy.h"

#include "graphics/picture/adapters/calibration/luminance.h"
#include "graphics/picture/gpu/guestRead.h"

#if defined(__linux__)
#include <algorithm>
#include <bit>
#include <iterator>

namespace Picture::Adapters {
namespace {
using Gpu::kR32f;
using Gpu::kRg16f;
using Gpu::kRgba16f;
using Gpu::ProgramId;
using Gpu::SetId;

constexpr uint32_t kOutputLines = 720; // the output's luminance is reduced to at most this many, at any render size

uint32_t FromUpscalerFlags(uint32_t flags) {
	return ((flags & Upscale::kInverted) != 0 ? kDepthInverted : 0) | ((flags & Upscale::kInfinite) != 0 ? kDepthInfinite : 0);
}
uint32_t FormatOf(const Resource& r) {
	return Gpu::FormatOf(r.t);
}
Size SizeOf(const CapturedFrame& frame, Res which) {
	return {frame.dims[which][0], frame.dims[which][1]};
}

// The programs load any plain image, but only the formats seen in the verified titles are known to hold what they are taken for. A calibration
// measures that itself.
bool Readable(const CapturedFrame& frame, const TitleProfile& title) {
	const Resource &depth = frame.res[kDepth], &motion = frame.res[kMotion];
	if (!depth.present || !motion.present || !Gpu::Plain2D(depth.t) || !Gpu::Plain2D(motion.t)) return false;
	if (title.calibration) return true;
	const bool four = title.TaaIsDraw() || frame.stage == kPssrStage; // (a packet of four channels has passed AssessTemporal, whose rule that is)
	return FormatOf(depth) == kR32f && (FormatOf(motion) == kRg16f || (four && FormatOf(motion) == kRgba16f));
}

// Whether depth and motion are mirrored for frame generation, which works on what the display shows: the title's last pass mirrors the picture,
// and the frame comes from before it. The images and the numbers go by the same answer.
bool Mirrored(const CapturedFrame& frame, const TitleProfile& title) {
	return frame.display_mirrored.value_or(title.framegen.mirrored) && frame.stage != kLastPassStage;
}

// A plane of the guide buffer as the programs write it.
std::array<uint32_t, 4> PlaneWords(const FrameGen::RoleImages& images, uint64_t offset, uint32_t format) {
	const auto& layout = images.Layout();
	return Gpu::BufferWords(images.Buffer().Va() + offset, {.w = layout.plane.w, .h = layout.plane.h, .bpp = 4, .pitch = layout.pitch, .format = format});
}
void Write(volatile uint32_t* to, const std::array<uint32_t, 4>& words) {
	for (const uint32_t word: words) *to++ = word;
}
} // namespace

uint32_t DepthFlags(const TitleProfile& title, std::optional<uint32_t> calibrated, std::optional<uint32_t> packet) {
	if (packet) return FromUpscalerFlags(*packet);
	if (title.ViewDepth()) return kDepthInverted | kDepthInfinite; // what fg_guides.s turns it into
	const uint32_t flags = calibrated.value_or(title.taa ? title.taa->creation_flags : 0);
	if (!calibrated && flags == 0) {
		const auto depth = title.framegen.depth.value_or(Facts::DepthConvention {});
		return (depth.inverted ? kDepthInverted : 0) | (depth.infinite_far ? kDepthInfinite : 0);
	}
	return FromUpscalerFlags(flags);
}

FrameGen::GuideFrame NumbersOf(const CapturedFrame& frame, const TitleProfile& title, const FrameGen::GuideLayout& layout, int set, uint32_t factor) {
	const Size  full = SizeOf(frame, kDepth), reduced = FrameGen::Reduced(full, factor);
	const float x = static_cast<float>(full.w), y = static_cast<float>(full.h), to_x = static_cast<float>(reduced.w), to_y = static_cast<float>(reduced.h);

	FrameGen::GuideFrame f;
	f.seq        = frame.id;
	f.set        = set;
	f.depth      = {layout.PlaneAt(set, 0), reduced.w, reduced.h, layout.pitch};
	f.motion     = {layout.PlaneAt(set, 1), reduced.w, reduced.h, layout.pitch};
	f.capacity_w = layout.plane.w;
	f.capacity_h = layout.plane.h;
	f.render_w   = full.w;
	f.render_h   = full.h;
	f.factor     = factor;
	f.output_w   = frame.n.output.w;
	f.output_h   = frame.n.output.h;

	f.jitter[0]   = frame.n.jitter[0] * to_x / x;
	f.jitter[1]   = frame.n.jitter[1] * to_y / y;
	f.mv_scale[0] = frame.n.motion_scale[0] * to_x / x;
	f.mv_scale[1] = frame.n.motion_scale[1] * to_y / y;
	if (Mirrored(frame, title)) {
		f.mv_scale[0] = -f.mv_scale[0];
		f.jitter[0]   = -f.jitter[0];
	}
	f.frame_ms   = frame.n.frame_ms;
	f.reset      = frame.n.reset != 0;
	f.near_plane = frame.n.near_plane;
	f.far_plane  = frame.n.far_plane;
	f.fov_y      = frame.n.fov_y;
	if (frame.stage == kPssrStage) { // the packet's own range, and the field of view of the scene's projection when it was found
		if (frame.pssr_range[0] > 0.0f && frame.pssr_range[1] > frame.pssr_range[0]) {
			f.near_plane = frame.pssr_range[0];
			f.far_plane  = frame.pssr_range[1];
		}
		if (frame.pssr_fov > 0.0f) f.fov_y = frame.pssr_fov;
	}
	return f;
}

GuideCopy::Took GuideCopy::Emit(CapturedFrame& frame, const Needs& needs, uint32_t slot, unsigned& next_table, bool compute_ring, Gpu::Words& out) {
	if (!Readable(frame, needs.title)) {
		LogUnreadable(frame);
		const Resource &depth = frame.res[kDepth], &motion = frame.res[kMotion];
		return depth.present && motion.present && Gpu::Plain2DShape(depth.t) && Gpu::Plain2DShape(motion.t) ? Took::NotTaken : Took::NotThisOne;
	}
	const auto&    layout  = images_.Layout();
	const Size     full    = SizeOf(frame, kDepth);
	const uint32_t factor  = FrameGen::GuideFactor(full, needs.lines, layout.plane);
	const Size     reduced = FrameGen::Reduced(full, factor);
	if (reduced.w > layout.plane.w || reduced.h > layout.plane.h || SizeOf(frame, kMotion) != full || next_table + 2 > Gpu::kTablesPerSlot) {
		LogSizes(frame);
		return Took::NotThisOne;
	}
	const int set = images_.sets.Reserve(frame.id);
	if (set < 0) return Took::NotThisOne;

	const uint32_t entry = slot * Gpu::kTablesPerSlot + next_table;
	next_table += 2;
	volatile uint32_t* const table = page_.Table(SetId::Slot, entry);
	Gpu::WriteImages(table, {&frame.res[kDepth].t, &frame.res[kMotion].t});
	Write(table + 16, PlaneWords(images_, layout.PlaneAt(set, 0), kR32f));
	Write(table + 20, PlaneWords(images_, layout.PlaneAt(set, 1), kRg16f));
	table[24] = full.w - 1u;
	table[25] = Mirrored(frame, needs.title) ? 1u : 0u;
	table[26] = needs.depth_inverted ? 1u : 0u;
	table[27] = needs.title.ViewDepth() && frame.stage != kPssrStage ? 1u : 0u; // (the depth of the title's TAA; a packet's is device depth)
	table[28] = std::bit_cast<uint32_t>(frame.n.motion_bias[0]);
	table[29] = std::bit_cast<uint32_t>(frame.n.motion_bias[1]);
	Gpu::Dispatch(out, page_, {.program = ProgramId::FgGuides, .table_va = page_.TableVa(SetId::Slot, entry), .w = reduced.w, .h = reduced.h,
	                           .s4 = layout.pitch, .s5 = factor, .compute_ring = compute_ring});

	const FrameGen::LuminancePlanes luminance = needs.luminance ? EmitLuminance(frame, set, factor, compute_ring, out) : FrameGen::LuminancePlanes {};
	images_.sets.Record(NumbersOf(frame, needs.title, layout, set, factor), luminance);
	frame.fg_set = set;
	return Took::Copied;
}

// The colour input's luminance at the size of the guides, the output's at its own reduction: a TAA that upscales has a larger output.
FrameGen::LuminancePlanes GuideCopy::EmitLuminance(const CapturedFrame& frame, int set, uint32_t factor, bool compute_ring, Gpu::Words& out) {
	const auto&     layout = images_.Layout();
	const Resource &input = frame.res[kColor], &output = frame.res[kOutput];
	if (layout.planes < 4 || !input.present || !output.present || !Gpu::Plain2D(input.t) || !Gpu::Plain2D(output.t)) return {};
	const Size     full          = SizeOf(frame, kDepth), output_full = SizeOf(frame, kOutput);
	const uint32_t output_factor = std::max(1u, (output_full.h + kOutputLines - 1u) / kOutputLines);
	const Size     in = FrameGen::Reduced(full, factor), result = FrameGen::Reduced(output_full, output_factor);
	if (SizeOf(frame, kColor) != full || result.w > layout.plane.w || result.h > layout.plane.h) return {};

	const auto emit = [&](uint32_t which, const Gpu::Texture& from, uint64_t to, Size size, uint32_t by) {
		const Gpu::LinearPlane plane {.w = layout.plane.w, .h = layout.plane.h, .bpp = 4, .pitch = layout.pitch, .format = kR32f};
		Calibration::EmitLuminance(out, page_, static_cast<uint32_t>(set) * 2u + which, from, plane, images_.Buffer().Va() + to, size, by, compute_ring);
	};
	const FrameGen::LuminancePlanes planes {.in_off  = layout.PlaneAt(set, 2),
	                                        .out_off = layout.PlaneAt(set, 3),
	                                        .in_w    = in.w,
	                                        .in_h    = in.h,
	                                        .out_w   = result.w,
	                                        .out_h   = result.h,
	                                        .valid   = true};
	emit(0, input.t, planes.in_off, in, factor);
	emit(1, output.t, planes.out_off, result, output_factor);
	return planes;
}

std::optional<Calibration::PictureSample> GuideCopy::Sample(int set) {
	const auto  copied = images_.sets.At(set);
	const auto& frame  = copied.frame;
	const auto& planes = copied.luminance;
	if (!planes.valid || !images_.Ready()) return std::nullopt;
	const auto&          buffer = images_.Buffer();
	const uint8_t* const begin  = buffer.Cpu();
	const auto           at     = [begin](uint64_t offset) { return reinterpret_cast<const float*>(begin + offset); };
	buffer.Sync(true, true);
	auto sample = Calibration::SampleOf({.frame       = frame.seq,
	                                     .input       = at(planes.in_off),
	                                     .output      = at(planes.out_off),
	                                     .depth       = at(frame.depth.offset),
	                                     .motion      = reinterpret_cast<const uint32_t*>(begin + frame.motion.offset),
	                                     .input_size  = {planes.in_w, planes.in_h},
	                                     .output_size = {planes.out_w, planes.out_h},
	                                     .depth_size  = {frame.depth.width, frame.depth.height},
	                                     .motion_size = {frame.motion.width, frame.motion.height},
	                                     .pitch       = images_.Layout().pitch,
	                                     .factor      = frame.factor,
	                                     .render      = {frame.render_w, frame.render_h}});
	buffer.Sync(false, true);
	return sample;
}

void GuideCopy::LogUnreadable(const CapturedFrame& frame) {
	const Resource &d = frame.res[kDepth], &m = frame.res[kMotion];
	if (unreadable_()) {
		LogJson("{\"event\":\"framegen_guides\",\"skipped\":\"inputs\",\"depth_present\":%d,\"motion_present\":%d,\"depth_plain\":%d,"
		        "\"motion_plain\":%d,\"depth_format\":%u,\"motion_format\":%u,\"depth_type\":%u,\"motion_type\":%u}",
		        d.present ? 1 : 0, m.present ? 1 : 0, Gpu::Plain2D(d.t) ? 1 : 0, Gpu::Plain2D(m.t) ? 1 : 0, FormatOf(d), FormatOf(m),
		        static_cast<unsigned>(d.t.Type()), static_cast<unsigned>(m.t.Type()));
	}
	if (!m.present || !motion_()) return;
	// What the game has bound as its motion image instead, and whether the start of it holds anything. That can be any address: only what can be
	// read is looked at.
	constexpr uint32_t kDwords = 65536;
	const uint64_t     base    = m.t.Base40();
	uint32_t           words[1024], read = 0, nonzero = 0, first = 0;
	while (read < kDwords && Gpu::TryRead(base + read * 4ull, words, sizeof(words)) == sizeof(words)) {
		for (const uint32_t v: words) {
			if (v != 0 && nonzero++ == 0) first = v;
		}
		read += std::size(words);
	}
	const auto& t = m.t.fields;
	LogJson("{\"event\":\"motion_input\",\"invocation\":%llu,\"base\":\"0x%llx\",\"size\":[%u,%u],\"depth_size\":[%u,%u],"
	        "\"format\":%u,\"tile\":%u,\"dims\":[%u,%u],\"read\":%u,\"nonzero\":%u,\"first_nonzero\":\"0x%08x\","
	        "\"fields\":[\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\"]}",
	        static_cast<unsigned long long>(frame.id), static_cast<unsigned long long>(base), m.t.Width5() + 1u, m.t.Height5() + 1u, d.t.Width5() + 1u,
	        d.t.Height5() + 1u, FormatOf(m), (t[3] >> 20u) & 31u, frame.dims[kMotion][0], frame.dims[kMotion][1], read, nonzero, first, t[0], t[1], t[2], t[3],
	        t[4], t[5], t[6], t[7]);
}

void GuideCopy::LogSizes(const CapturedFrame& frame) {
	if (!sizes_()) return;
	const Size depth = SizeOf(frame, kDepth), motion = SizeOf(frame, kMotion), color = SizeOf(frame, kColor), plane = images_.Layout().plane;
	LogJson("{\"event\":\"framegen_guides\",\"skipped\":\"sizes\",\"depth\":[%u,%u],\"motion\":[%u,%u],\"color\":[%u,%u],"
	        "\"capacity\":[%u,%u],\"depth_format\":%u,\"motion_format\":%u}",
	        depth.w, depth.h, motion.w, motion.h, color.w, color.h, plane.w, plane.h, FormatOf(frame.res[kDepth]), FormatOf(frame.res[kMotion]));
}

} // namespace Picture::Adapters
#endif
