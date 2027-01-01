#include "graphics/picture/upscale/imageLayout.h"

#include <algorithm>

namespace Picture::Upscale {
namespace {
constexpr uint32_t kLargest = 8192; // no side is longer
constexpr Size     k4K {3840, 2160};
// T# formats
constexpr uint32_t kR8 = 1, kR32F = 22, kRg16F = 29, kRgba16F = 71;

constexpr uint64_t RoundUp(uint64_t v, uint64_t step) {
	return (v + step - 1) / step * step;
}
constexpr Size Larger(Size a, Size b) {
	return {std::max(a.w, b.w), std::max(a.h, b.h)};
}
constexpr Size Bounded(Size s) {
	return {std::min(s.w, kLargest), std::min(s.h, kLargest)};
}
constexpr bool IsMask(Role r) {
	return r == Role::Reactive || r == Role::Composition;
}

class Planner {
public:
	Planner(const LayoutFacts& facts, const Fit& fit): facts_(facts), fit_(fit) {}

	ImageLayout Run() {
		for (size_t i = 0; i < kRoles; i++) {
			const Role r = static_cast<Role>(i);
			if (facts_.colour_in_place && (r == Role::Colour || IsMask(r))) continue;
			if (KytysMask(r)) Mask(r);
			else if (!Taken(r)) continue;
			else if (facts_.packet) Packet(r);
			else Game(r);
		}
		out_.bytes          = at_;
		out_.bytes_unfitted = at_unfitted_;
		return out_;
	}

private:
	// A game without masks gets Kyty's own, cleared each frame.
	[[nodiscard]] bool KytysMask(Role r) const {
		return facts_.upscales && (facts_.taa || facts_.packet) && IsMask(r) && (!Of(r).present || (r == Role::Reactive && facts_.own_reactive));
	}
	[[nodiscard]] bool Taken(Role r) const {
		if (facts_.upscales && (r == Role::DilatedMotion || r == Role::DilatedDepth)) return false;
		return facts_.packet ? Of(r).present : Of(r).usable;
	}
	[[nodiscard]] bool Fixed() const { return facts_.fixed_render.w != 0; }
	[[nodiscard]] const Source& Of(Role r) const { return facts_.source[static_cast<size_t>(r)]; }
	[[nodiscard]] const Gpu::LinearPlane& Done(Role r) const { return out_.At(r); }

	void Mask(Role r) {
		Size       size     = Larger(Larger(Of(Role::Colour).extent, Bounded(facts_.output)), k4K);
		const Size unfitted = facts_.packet ? facts_.packet_render : Fixed() ? facts_.fixed_render : size;
		size                = unfitted;
		if (fit_.on && !Fixed() && !facts_.packet) size = Larger(Of(Role::Colour).extent, fit_.inputs);
		Place(r, size, unfitted, kR8);
	}

	void Packet(Role r) {
		const Size size = r == Role::Output ? PacketOutput() : facts_.packet_render;
		Place(r, size, size, r == Role::Depth ? kR32F : r == Role::Motion ? kRg16F : kRgba16F);
	}
	// "Upscale to" below the output: the upscaler makes that size and a plain pass takes it to the game's image. Not below the render size: an
	// upscaler does not make a picture smaller.
	Size PacketOutput() {
		const uint32_t lines = facts_.output_lines;
		if (lines >= 2160 || lines >= facts_.output.h) return facts_.output;
		if (facts_.packet_keeps_output || Done(Role::Colour).h > lines) {
			out_.note = facts_.packet_keeps_output ? OutputNote::KeptForBridge : OutputNote::KeptForRender;
			return facts_.output;
		}
		out_.note = OutputNote::Scaled;
		return AtLines(facts_.output, lines);
	}

	void Game(Role r) {
		// The game's own image, or its output where that is larger: a game that changes its render size moves inside it.
		Size largest = Larger(Of(r).extent, Bounded(facts_.output));
		if (facts_.taa) largest = Larger(largest, k4K);
		Size size = largest;
		if (Fixed() && r != Role::Output) size = facts_.fixed_render;
		if (Fixed() && r == Role::Output && facts_.upscales) size = FixedOutput(largest);
		uint32_t format = Of(r).format;
		if (r == Role::Output && facts_.colour_in_place) format = facts_.output_format;
		if (r == Role::Motion && ((facts_.motion_two && format == kRgba16F) || facts_.motion_rebuilt)) format = kRg16F;
		const Size unfitted  = size;
		const bool own_size  = size == largest && !(Fixed() && r != Role::Output);
		const bool last_pass = r == Role::Output && Fixed() && facts_.upscales && facts_.before_last_pass;
		if (fit_.on && own_size && !last_pass) {
			size = Larger(Of(r).extent, r == Role::Output ? fit_.output : fit_.inputs);
			if (r == Role::Output) out_.output_as_target = true;
		}
		Place(r, size, unfitted, format);
	}
	Size FixedOutput(Size largest) {
		if (!facts_.before_last_pass) return facts_.target.w != 0 && facts_.target.w < facts_.output.w ? facts_.target : largest;
		if (facts_.output_lines >= 2160) return largest;
		// The display's shape, not that of the TAA's output: 1715x964 is 16:9 but for the fraction that the title drops, and would come to 3202x1800, which an
		// upscaler with a list of outputs refuses.
		if (facts_.output_lines >= facts_.fixed_render.h) return AtLines(k4K, facts_.output_lines);
		out_.note = OutputNote::KeptForRender; // (not the target: that is the size asked for)
		return largest;
	}

	void Place(Role r, Size size, Size unfitted, uint32_t format) {
		auto& p  = out_.plane[static_cast<size_t>(r)];
		p.w      = size.w;
		p.h      = size.h;
		p.format = format;
		p.bpp    = Gpu::BytesPerElement(format);
		p.pitch  = static_cast<uint32_t>(RoundUp(static_cast<uint64_t>(p.w) * p.bpp, 256) / p.bpp);
		p.offset = at_;
		p.bytes  = static_cast<uint64_t>(p.pitch) * p.h * p.bpp;
		at_      = RoundUp(at_ + p.bytes, 0x10000);
		at_unfitted_ = RoundUp(at_unfitted_ + RoundUp(static_cast<uint64_t>(unfitted.w) * p.bpp, 256) * unfitted.h, 0x10000);
	}

	const LayoutFacts& facts_;
	const Fit&         fit_;
	ImageLayout        out_;
	uint64_t           at_ = 0, at_unfitted_ = 0;
};

constexpr Size Unpack(uint32_t packed) {
	return {packed >> 16u, packed & 0xffffu};
}
// To at least `need`, in the steps of the render size grid.
void Raise(std::atomic<uint32_t>& packed, Size need) {
	const Size step {static_cast<uint32_t>(std::min<uint64_t>(kLargest, RoundUp(need.w, 128))), static_cast<uint32_t>(std::min<uint64_t>(kLargest, RoundUp(need.h, 72)))};
	uint32_t   old = packed.load();
	for (;;) {
		const Size     s   = Larger(Unpack(old), step);
		const uint32_t now = (s.w << 16u) | s.h;
		if (now == old || packed.compare_exchange_weak(old, now)) return;
	}
}
} // namespace

ImageLayout Plan(const LayoutFacts& facts, const Fit& fit) {
	return Planner(facts, fit).Run();
}

Fit FitPolicy::Need() const {
	return {on_ && !largest_.load(), Unpack(inputs_.load()), Unpack(output_.load())};
}

void FitPolicy::Fitted() {
	if (on_) misses_.store(0, std::memory_order_relaxed);
}

bool FitPolicy::Missed(bool output, Size need, Size have) {
	if (!on_ || largest_.load()) return false;
	Raise(output ? output_ : inputs_, need);
	if (misses_.fetch_add(1) + 1 < kMissesToGrow) return false;
	misses_.store(0);
	const int grows = grows_.fetch_add(1) + 1;
	if (grows > kGrows) largest_.store(true);
	LogJson("{\"event\":\"upscaler_fit_grow\",\"region\":\"%s\",\"need\":[%u,%u],\"had\":[%u,%u],\"grow\":%d,\"full_layout\":%d}",
	        output ? "output" : "inputs", need.w, need.h, have.w, have.h, grows, largest_.load() ? 1 : 0); // (what memory there is says the start that follows: upscaler_room)
	return true;
}

} // namespace Picture::Upscale
