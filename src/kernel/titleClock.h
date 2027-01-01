#ifndef EMULATOR_SRC_KERNEL_TITLECLOCK_H_
#define EMULATOR_SRC_KERNEL_TITLECLOCK_H_

#include <cmath>
#include <cstdint>

// How fast the clock a title lives by runs against the host's. A title counts time by the TSC and by the rate it is told for it. Where that rate is not
// the TSC's true one (KYTY_TSC_GPU_LOCK tells the GPU's, 0.19 % above the true one on a BC-250), a second of the title is not a second of the host, and
// what goes from the title to a device on the host's clock has to be converted. Pure: the readings come from the caller.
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

// Seconds of the title in one second of the host, for a TSC that makes true_hz ticks a second and is counted as told_hz.
inline double TitleClockRate(double true_hz, uint64_t told_hz) {
	return true_hz > 0 && told_hz != 0 ? true_hz / static_cast<double>(told_hz) : 1.0;
}

// The two clocks are never this far apart: the rate that is told is within a percent of a measured one. A reading beyond it is wrong and nothing is
// converted by it.
constexpr double kMostOff = 0.02;

inline bool MakesSense(const TscRate& measured, uint64_t told_hz) {
	return measured.hz > 0 && std::fabs(TitleClockRate(measured.hz, told_hz) - 1.0) <= kMostOff;
}

// The same for a measured rate: a difference that the measurement cannot tell from none is none.
inline double TitleClockRate(const TscRate& measured, uint64_t told_hz) {
	const double rate = TitleClockRate(measured.hz, told_hz);
	return MakesSense(measured, told_hz) && std::fabs(rate - 1.0) > measured.error ? rate : 1.0;
}

} // namespace Libs::LibKernel

#endif /* EMULATOR_SRC_KERNEL_TITLECLOCK_H_ */
