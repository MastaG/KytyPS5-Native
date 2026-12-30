#ifndef EMULATOR_SRC_KERNEL_TITLECLOCK_H_
#define EMULATOR_SRC_KERNEL_TITLECLOCK_H_

#include <cstdint>

// The TSC's rate, measured against a clock of the host. Pure: the readings come from the caller.
namespace Libs::LibKernel {

// The TSC and the host's clock at one moment.
struct ClockReading {
	uint64_t tsc    = 0; // the middle of the read
	uint64_t ns     = 0;
	uint64_t window = 0; // TSC ticks the read took: the moment is known to half of them
};

// The tightest of five (TSC, host's clock, TSC) reads: a thread that lost its CPU in the middle of one does not spoil it.
template <typename ReadTsc, typename ReadNs>
ClockReading ReadClocks(ReadTsc&& read_tsc, ReadNs&& read_ns) {
	ClockReading best;
	bool         got = false;
	for (int i = 0; i < 5; i++) {
		const uint64_t before = read_tsc();
		const uint64_t ns     = read_ns();
		const uint64_t after  = read_tsc();
		if (after >= before && (!got || after - before < best.window)) {
			best = {before + (after - before) / 2, ns, after - before};
			got  = true;
		}
	}
	return best;
}

struct TscRate {
	double hz    = 0; // not rounded; 0: the readings make no sense
	double error = 0; // the most it can be off, as a part of it
};

inline TscRate MeasureTsc(const ClockReading& a, const ClockReading& b) {
	if (b.tsc <= a.tsc || b.ns <= a.ns) {
		return {};
	}
	const auto ticks = static_cast<double>(b.tsc - a.tsc);
	return {ticks * 1e9 / static_cast<double>(b.ns - a.ns), static_cast<double>(a.window + b.window) / 2 / ticks};
}

} // namespace Libs::LibKernel

#endif /* EMULATOR_SRC_KERNEL_TITLECLOCK_H_ */
