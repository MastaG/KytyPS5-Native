// A made-up frame and the images of an upscaler for the tests of the adapters.
#pragma once
#include "graphics/picture/adapters/frameCommands.h"
#include "picture/fakeKfd.h"
#include "picture/images.h"

#include <bit>
#include <utility>
#include <vector>

namespace PictureTests {
using namespace Picture;

inline Gpu::LinearPlane Plane(uint32_t w, uint32_t h, uint32_t format) {
	Gpu::LinearPlane p;
	p.w      = w;
	p.h      = h;
	p.format = format;
	p.bpp    = Gpu::BytesPerElement(format);
	p.pitch  = w + 64; // (a value of its own, to be found in the commands)
	p.bytes  = static_cast<uint64_t>(p.pitch) * h * p.bpp;
	return p;
}

// An upscaler that writes `output` from images of `render`.
struct Upscaler {
	Adapters::Planes                                plane {};
	std::array<Gpu::Texture, Adapters::kResCount>   image {};
	Upscaler(Size render, Size output) {
		Set(Adapters::kColor, render, kRgba16f);
		Set(Adapters::kDepth, render, kR32f);
		Set(Adapters::kMotion, render, kRg16f);
		Set(Adapters::kReactive, render, kR8);
		Set(Adapters::kComposition, render, kR8);
		Set(Adapters::kOutput, output, kRgba16f);
	}
	void Set(unsigned role, Size size, uint32_t format) {
		plane[role] = Plane(size.w, size.h, format);
		image[role] = Image(size.w, size.h, format, 0x640000000000ull + role * 0x10000000ull);
	}
	operator Adapters::UpscalerImages() const { return {plane, image}; }
};

// The game's images, all present: 2560 x 1440 rendered in 4K images, a 4K output.
inline Adapters::CapturedFrame Frame(uint32_t stage = 4) {
	Adapters::CapturedFrame s;
	const auto put = [&s](unsigned role, uint32_t format) {
		s.res[role] = {0, Image(3840, 2160, format, 0x200000000ull + role * 0x20000000ull), true};
	};
	put(Adapters::kColor, kRgba16f);
	put(Adapters::kDepth, kR32f);
	put(Adapters::kMotion, kRg16f);
	put(Adapters::kReactive, kR8);
	put(Adapters::kComposition, kR8);
	put(Adapters::kOutput, kRgba16f);
	s.stage          = stage;
	s.id             = 5;
	s.n.render       = {2560, 1440};
	s.n.output       = {3840, 2160};
	s.n.output_scale = 2.0f;
	Adapters::SetExtents(s);
	return s;
}

// What a list of command words does, dispatch by dispatch.
struct Did {
	Gpu::ProgramId program = Gpu::ProgramId::Count;
	uint64_t       table   = 0; // offset in the control page
	Size           size;
	uint32_t       s4 = 0;
	uint64_t       only_if = 0; // the offset of the flag that a condition around it asks; 0: none
};
inline std::vector<Did> Read(const Gpu::Words& words) {
	std::vector<Did> out;
	Did              now;
	size_t           ends = 0; // of the conditional block
	for (size_t i = 0; i < words.size();) {
		const uint32_t op = (words[i] >> 8u) & 0xffu, body = ((words[i] >> 16u) & 0x3fffu) + 1u;
		const uint32_t* p = &words[i + 1];
		if (i >= ends) now.only_if = 0;
		if (op == 0x22) {
			now.only_if = (p[0] | static_cast<uint64_t>(p[1]) << 32u) - FakeKfd::kVa;
			ends        = i + 1 + body + p[3];
		} else if (op == 0x76 && p[0] == 0x20C) {
			const uint64_t code = ((p[1] | static_cast<uint64_t>(p[2]) << 32u) << 8u) - FakeKfd::kVa;
			for (const auto& program: Gpu::kPrograms) now.program = program.at == code ? program.id : now.program;
		} else if (op == 0x76 && p[0] == 0x240) {
			now.table = (p[1] | static_cast<uint64_t>(p[2]) << 32u) - FakeKfd::kVa;
			now.size  = {p[3], p[4]};
			now.s4    = p[5];
		} else if (op == 0x15) {
			out.push_back(now);
		}
		i += 1 + body;
	}
	return out;
}

struct Page {
	Gpu::ControlPage page;
	Page() {
		FakeKfd::Install();
		page.Open({});
	}
	uint32_t Word(uint64_t offset) const { return *reinterpret_cast<const volatile uint32_t*>(page.Cpu() + offset); }
	float    Float(uint64_t offset) const { return std::bit_cast<float>(Word(offset)); }
	uint64_t Address(uint64_t offset) const { // of the image whose descriptor is there
		return (static_cast<uint64_t>(Word(offset)) << 8u) | (static_cast<uint64_t>(Word(offset + 4) & 0xffu) << 40u);
	}
	static uint64_t At(Gpu::TableRef t) { return Gpu::Get(t.set).at + t.i * Gpu::Get(t.set).stride + t.offset; }
};
} // namespace PictureTests
