// Which GPU, and which of its queue families, the server works on (tests/picture/fsr31RulesTests.cpp).
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace Picture::Upscale::Fsr31 {

struct GpuId { // PCI numbers
	uint32_t vendor = 0, device = 0;
};
// The BC-250, which the game's own work runs on; without one, the first of AMD's.
inline std::optional<size_t> PickGpu(std::span<const GpuId> all) {
	constexpr uint32_t    kAmd = 0x1002, kBc250 = 0x13fe;
	std::optional<size_t> pick;
	for (size_t i = 0; i < all.size(); i++) {
		if (all[i].vendor == kAmd && (!pick || all[i].device == kBc250)) pick = i;
	}
	return pick;
}

struct QueueKind {
	bool compute = false, graphics = false;
};
struct QueuePick {
	uint32_t family       = 0;
	bool     compute_only = false;
};
// The first family with compute alone: a compute ring, not the graphics ring the game's work is on, where the server's would wait behind it. The
// first one with both when that is asked for. Where there is none of the kind, the other kind does: the work is compute alone.
inline std::optional<QueuePick> PickQueue(std::span<const QueueKind> families, bool with_graphics) {
	const auto first = [&](bool graphics) -> std::optional<QueuePick> {
		for (size_t i = 0; i < families.size(); i++) {
			if (families[i].compute && families[i].graphics == graphics) return QueuePick {static_cast<uint32_t>(i), !graphics};
		}
		return std::nullopt;
	};
	const auto wanted = first(with_graphics);
	return wanted ? wanted : first(!with_graphics);
}

} // namespace Picture::Upscale::Fsr31
