#include "graphics/picture/upscale/imageLayout.h"
#include "loader/renderResolution.h"
#include "picture/check.h"

#include <algorithm>
#include <random>

using namespace Picture;
using namespace Picture::Upscale;

namespace {
// The rules as one loop, the way they stood before imageLayout.cpp: the reference the planner is compared with, case by case.
struct Expected {
	std::array<Gpu::LinearPlane, kRoles> plane {};
	uint64_t at = 0, at_full = 0;
	bool     out_extent = false;
};
Expected Reference(const LayoutFacts& f, const Fit& fit) {
	Expected       e;
	const auto     src = [&](Role r) -> const Source& { return f.source[static_cast<size_t>(r)]; };
	const uint32_t out_w = f.output.w, out_h = f.output.h;
	const bool     fixed = f.fixed_render.w != 0;
	for (size_t n = 0; n < kRoles; n++) {
		const Role i = static_cast<Role>(n);
		const bool mask = f.upscales && (f.taa || f.packet) && (i == Role::Reactive || i == Role::Composition) &&
		                  (!src(i).present || (i == Role::Reactive && f.own_reactive));
		if ((!mask && (!src(i).present || (!f.packet && !src(i).usable))) || (f.upscales && (i == Role::DilatedMotion || i == Role::DilatedDepth))) continue;
		auto&      r        = e.plane[n];
		const auto fit_size = [&](Size extent, Size need) {
			r.w = std::max(extent.w, need.w);
			r.h = std::max(extent.h, need.h);
		};
		const auto full = [&](uint32_t bpp) {
			const uint32_t pitch = ((r.w * bpp + 255u) & ~255u) / bpp;
			e.at_full            = (e.at_full + static_cast<uint64_t>(pitch) * r.h * bpp + 0xffffu) & ~0xffffull;
		};
		const auto place = [&] {
			r.pitch  = ((r.w * r.bpp + 255u) & ~255u) / r.bpp;
			r.offset = e.at;
			r.bytes  = static_cast<uint64_t>(r.pitch) * r.h * r.bpp;
			e.at     = (e.at + r.bytes + 0xffffu) & ~0xffffull;
		};
		if (mask) {
			const Size colour = src(Role::Colour).extent;
			r.w = std::max({colour.w, std::min(out_w, 8192u), 3840u});
			r.h = std::max({colour.h, std::min(out_h, 8192u), 2160u});
			if (fixed) r.w = f.fixed_render.w, r.h = f.fixed_render.h;
			if (f.packet) r.w = f.packet_render.w, r.h = f.packet_render.h;
			full(1);
			if (fit.on && !fixed && !f.packet) fit_size(colour, fit.inputs);
			r.format = 1, r.bpp = 1;
			place();
			continue;
		}
		r.w = std::max(src(i).extent.w, std::min(out_w, 8192u));
		r.h = std::max(src(i).extent.h, std::min(out_h, 8192u));
		if (f.taa) r.w = std::max(r.w, 3840u), r.h = std::max(r.h, 2160u);
		const uint32_t base_w = r.w, base_h = r.h;
		if (f.packet) {
			r.w = f.packet_render.w, r.h = f.packet_render.h;
			if (i == Role::Output) {
				r.w = out_w, r.h = out_h;
				const uint32_t in_h = e.plane[0].h, oh = f.output_lines;
				if (RenderResolution::ReducedOutput(static_cast<int>(oh)) != 0 && oh < out_h && out_h != 0 && !f.packet_keeps_output && in_h <= oh) {
					r.w = static_cast<uint32_t>(static_cast<uint64_t>(out_w) * oh / out_h), r.h = oh;
				}
			}
			r.format = i == Role::Depth ? 22u : i == Role::Motion ? 29u : 71u;
			r.bpp    = Gpu::BytesPerElement(r.format);
			full(r.bpp);
			place();
			continue;
		}
		if (fixed && i != Role::Output) r.w = f.fixed_render.w, r.h = f.fixed_render.h;
		if (fixed && i == Role::Output && f.upscales && !f.before_last_pass && f.target.w != 0 && f.target.w < out_w) r.w = f.target.w, r.h = f.target.h;
		if (fixed && i == Role::Output && f.upscales && f.before_last_pass) {
			const uint32_t h = f.output_lines;
			if (h < 2160 && h >= f.fixed_render.h) {
				r.w = h * 16u / 9u;
				r.h = h;
			}
		}
		r.format = src(i).format;
		if (f.motion_two && i == Role::Motion && r.format == 71u) r.format = 29u;
		if (f.motion_rebuilt && i == Role::Motion) r.format = 29u;
		r.bpp = Gpu::BytesPerElement(r.format);
		full(r.bpp);
		const bool composite_out = i == Role::Output && fixed && f.upscales && f.before_last_pass;
		if (fit.on && r.w == base_w && r.h == base_h && !(fixed && i != Role::Output) && !composite_out) {
			fit_size(src(i).extent, i == Role::Output ? fit.output : fit.inputs);
			if (i == Role::Output) e.out_extent = true;
		}
		place();
	}
	return e;
}

bool Same(const ImageLayout& a, const Expected& b) {
	for (size_t i = 0; i < kRoles; i++) {
		const auto &x = a.plane[i], &y = b.plane[i];
		if (x.offset != y.offset || x.bytes != y.bytes || x.w != y.w || x.h != y.h || x.bpp != y.bpp || x.pitch != y.pitch || x.format != y.format) return false;
	}
	return a.bytes == b.at && a.bytes_unfitted == b.at_full && a.output_as_target == b.out_extent;
}

Source Image(uint32_t w, uint32_t h, uint32_t format) {
	return {{w, h}, format, true, true};
}
LayoutFacts Fsr3Game() { // a game that calls FSR 3: 4K images it renders into in part
	LayoutFacts f;
	f.upscales = true;
	f.output   = {3840, 2160};
	f.source   = {Image(3840, 2160, 71), Image(3840, 2160, 22), Image(3840, 2160, 29), Image(3840, 2160, 1), Image(3840, 2160, 1), Image(3840, 2160, 71),
	              Image(3840, 2160, 29), Image(3840, 2160, 22)};
	return f;
}
LayoutFacts Packet() {
	LayoutFacts f;
	f.upscales = f.packet = true;
	f.output              = {3840, 2160};
	f.packet_render       = {1920, 1080};
	f.source[0]           = Image(2560, 1440, 36);
	f.source[1]           = Image(2560, 1440, 22);
	f.source[2]           = Image(2560, 1440, 71);
	f.source[5]           = Image(3840, 2160, 71);
	return f;
}
} // namespace

PICTURE_TEST(LayoutAsTheReference) {
	std::mt19937   rng(20261223);
	const auto     any = [&](auto... v) { const uint32_t a[] = {static_cast<uint32_t>(v)...}; return a[rng() % std::size(a)]; };
	const auto     yes = [&](int in) { return rng() % static_cast<unsigned>(in) == 0; };
	for (int n = 0; n < 200000; n++) {
		LayoutFacts f;
		for (auto& s: f.source) {
			s.extent  = {any(1, 960, 1920, 2560, 3328, 3840, 4096), any(1, 540, 1080, 1440, 1872, 2160, 2304)};
			s.format  = any(1, 13, 22, 29, 36, 50, 71);
			s.present = !yes(4);
			s.usable  = s.present && !yes(6);
		}
		f.output       = {any(0, 1920, 2560, 3840, 9000), any(0, 1080, 1440, 2160, 9000)};
		f.fixed_render = yes(2) ? Size {} : Size {any(1280, 1920, 2560, 3840), any(720, 1080, 1440, 2160)};
		f.target       = {any(0, 2560, 3200, 3840), any(1440, 1800, 2160)};
		f.output_lines = any(1080, 1440, 1800, 2160);
		f.upscales     = !yes(4);
		f.packet       = yes(3);
		f.packet_render = {any(1280, 1920, 2560, 3840), any(720, 1080, 1440, 1620, 2160)};
		f.packet_keeps_output = yes(4);
		f.taa = yes(2), f.own_reactive = yes(3), f.motion_two = yes(3), f.motion_rebuilt = yes(4), f.before_last_pass = yes(3);
		const Fit fit {yes(2), {any(0, 1920, 2688), any(0, 1080, 1512)}, {any(0, 3840, 4224), any(0, 2160, 2376)}};
		if (!Same(Plan(f, fit), Reference(f, fit))) {
			std::fprintf(stderr, "case %d\n", n);
			CHECK(false);
		}
	}
}

PICTURE_TEST(LayoutOfAGameThatCallsFsr3) {
	const auto l = Plan(Fsr3Game(), {});
	CHECK(l.At(Role::Colour).w == 3840 && l.At(Role::Colour).pitch == 3840 && l.At(Role::Colour).bytes == 3840ull * 2160 * 8);
	CHECK(l.At(Role::Reactive).pitch == 3840 && l.At(Role::DilatedMotion).bytes == 0); // an upscaler takes six
	CHECK(l.At(Role::Depth).offset % 0x10000 == 0 && l.bytes == l.bytes_unfitted);
	auto f         = Fsr3Game();
	f.fixed_render = {1920, 1080};
	f.target       = {2560, 1440};
	const auto s   = Plan(f, {});
	CHECK(s.At(Role::Colour).h == 1080 && s.At(Role::Output).w == 2560 && s.At(Role::Output).h == 1440);
	CHECK(s.bytes == 67239936); // as the log of a run at these sizes says
}

PICTURE_TEST(LayoutKeeps4KWhereMoreIsRendered) { // before the last pass, whatever the start took for the game's output
	auto f             = Fsr3Game();
	f.before_last_pass = true;
	f.fixed_render     = {2560, 1440};
	f.output_lines     = 1080;
	for (const Size target: {Size {}, Size {1920, 1080}, Size {2560, 1440}, Size {3840, 2160}}) {
		f.target = target;
		CHECK(Plan(f, {}).At(Role::Output).h == 2160 && Plan(f, {}).note == OutputNote::KeptForRender);
	}
	f.fixed_render = {1920, 1080};
	CHECK(Plan(f, {}).At(Role::Output).h == 1080 && Plan(f, {}).note == OutputNote::None);
	// A render size whose fraction was dropped: the output is the one that was asked for, to the pixel.
	for (const Size render: {Size {1715, 964}, Size {1720, 968}}) {
		f.fixed_render = f.output = render;
		for (const Size asked: {Size {1920, 1080}, Size {2560, 1440}, Size {3200, 1800}, Size {3840, 2160}}) {
			f.output_lines   = asked.h;
			const auto made = Plan(f, {}).At(Role::Output);
			CHECK(made.w == asked.w && made.h == asked.h);
		}
	}
}

// An upscaler that reads the scene where the game has it: depth, motion and the picture, which is made in the format that the game's draw reads there.
PICTURE_TEST(LayoutWithTheColourInPlace) {
	const auto source = [](uint32_t format) { return Source {.extent = {2560, 1440}, .format = format, .present = true, .usable = true}; };
	LayoutFacts f;
	f.source[static_cast<size_t>(Role::Colour)] = f.source[static_cast<size_t>(Role::Output)] = source(71);
	f.source[static_cast<size_t>(Role::Depth)]                                              = source(22);
	f.source[static_cast<size_t>(Role::Motion)]                                             = source(29);
	f.output       = {2560, 1440};
	f.fixed_render = {2560, 1440};
	f.output_lines = 2160;
	f.taa = f.own_reactive = f.upscales = f.before_last_pass = true;
	const auto with = Plan(f, {});
	f.colour_in_place = true;
	f.output_format   = 36;
	const auto in_place = Plan(f, {});
	for (const auto role: {Role::Depth, Role::Motion}) CHECK(in_place.At(role).w == 2560 && in_place.At(role).h == 1440 && in_place.At(role).format == with.At(role).format);
	for (const auto role: {Role::Colour, Role::Reactive, Role::Composition}) CHECK(in_place.At(role).bytes == 0 && with.At(role).bytes != 0);
	CHECK(in_place.At(Role::Output).w == 3840 && in_place.At(Role::Output).h == 2160 && in_place.At(Role::Output).format == 36 && with.At(Role::Output).format == 71);
	f.output_lines = 1440;
	CHECK(Plan(f, {}).At(Role::Output).w == 2560 && Plan(f, {}).At(Role::Output).h == 1440);
}

PICTURE_TEST(LayoutOfAPacket) {
	auto f = Packet();
	auto l = Plan(f, {});
	CHECK(l.At(Role::Colour).w == 1920 && l.At(Role::Colour).format == 71 && l.At(Role::Motion).format == 29 && l.At(Role::Output).h == 2160);
	CHECK(l.At(Role::Reactive).bytes != 0 && l.At(Role::Reactive).bpp == 1 && l.note == OutputNote::None); // Kyty's own masks
	f.output_lines = 1440;
	CHECK(Plan(f, {}).At(Role::Output).w == 2560 && Plan(f, {}).note == OutputNote::Scaled);
	f.packet_render = {2880, 1620};
	CHECK(Plan(f, {}).At(Role::Output).h == 2160 && Plan(f, {}).note == OutputNote::KeptForRender);
	f.packet_render       = {1920, 1080};
	f.packet_keeps_output = true;
	CHECK(Plan(f, {}).note == OutputNote::KeptForBridge);
}

PICTURE_TEST(LayoutGrowsTwiceThenIsTheLargest) {
	FitPolicy p(true);
	CHECK(p.Need().on && p.Need().inputs == Size {});
	const auto miss = [&](Size need) {
		for (int i = 0; i < 7; i++) CHECK(!p.Missed(false, need, {1280, 720}));
		return p.Missed(false, need, {1280, 720});
	};
	CHECK(miss({1900, 1000}) && p.Need().inputs == (Size {1920, 1008}) && p.Need().on);
	for (int i = 0; i < 7; i++) CHECK(!p.Missed(false, {2000, 1010}, {1920, 1008}));
	p.Fitted(); // seven in a row are not eight
	for (int i = 0; i < 7; i++) CHECK(!p.Missed(false, {2000, 1010}, {1920, 1008}));
	CHECK(p.Missed(false, {2000, 1010}, {1920, 1008}) && p.Need().inputs == (Size {2048, 1080}) && p.Need().on);
	CHECK(miss({2600, 1500}) && !p.Need().on && p.Grows() == 3); // now without fitting
	CHECK(!miss({3840, 2160}));                                   // and no further
	FitPolicy off(false);
	for (int i = 0; i < 20; i++) CHECK(!off.Missed(true, {3840, 2160}, {1, 1}));
}
