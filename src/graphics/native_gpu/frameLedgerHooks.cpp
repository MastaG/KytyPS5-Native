#include "graphics/native_gpu/frameLedgerHooks.h"

#include "graphics/picture/base/base.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <string>
#include <utility>

namespace Picture {

namespace {
struct Clock { // the processor's counter against the monotonic clock
	uint64_t ticks = __builtin_ia32_rdtsc();
	double   sec   = MonoSec();
	uint64_t empty = ~0ull; // what timing nothing takes
	Clock() {
		for (int i = 0; i < 64; i++) {
			const uint64_t from = __builtin_ia32_rdtsc();
			empty               = std::min<uint64_t>(empty, __builtin_ia32_rdtsc() - from);
		}
	}
	[[nodiscard]] double NsPerTick() const {
		const uint64_t passed = __builtin_ia32_rdtsc() - ticks;
		return passed != 0 ? (MonoSec() - sec) * 1e9 / static_cast<double>(passed) : 0;
	}
};
const Clock& Ticks() {
	static const Clock c;
	return c;
}
struct Spent { // since the last line
	std::atomic<uint64_t> timed {0}, ticks {0}, longest {0};
};
std::array<Spent, 3>& Cost() {
	static std::array<Spent, 3> cost;
	return cost;
}
constexpr uint64_t kEvery = FrameLedgerShadow::kEvery;
constexpr std::array<const char*, static_cast<size_t>(LedgerCall::Count)> kCallNames {"look", "draw", "write", "dispatch", "scan", "other"};

void TellCost() {
	char         line[1024];
	int          n    = std::snprintf(line, sizeof(line), "{\"event\":\"frame_ledger_cost\",\"flips\":%" PRIu64, kEvery);
	const double ns   = Ticks().NsPerTick();
	const char*  name[] = {"record", "mark", "present"};
	for (size_t i = 0; i < 3; i++) {
		const uint64_t timed = Cost()[i].timed.exchange(0), ticks = Cost()[i].ticks.exchange(0), longest = Cost()[i].longest.exchange(0);
		const bool     record = i == static_cast<size_t>(LedgerThread::Record);
		uint64_t       calls  = record ? 0 : timed;
		std::string    kinds;
		for (size_t c = 0; record && c < kCallNames.size(); c++) {
			static std::array<uint64_t, kCallNames.size()> told {}; // (this thread's: the one that shows pictures)
			const uint64_t                                 all = LedgerCalls(static_cast<LedgerCall>(c)), now = all - std::exchange(told[c], all);
			calls += now;
			kinds += std::string(c != 0 ? ",\"" : ",\"by\":{\"") + kCallNames[c] + "\":" + std::to_string(now);
		}
		if (record) kinds += "}";
		const double   each  = timed != 0 ? static_cast<double>(ticks) * ns / static_cast<double>(timed) : 0;
		n += std::snprintf(line + n, sizeof(line) - static_cast<size_t>(n),
		                   ",\"%s\":{\"calls\":%" PRIu64 ",\"ns_per_call\":%.1f,\"us_per_flip\":%.3f,\"longest_us\":%.1f%s}", name[i], calls, each,
		                   each * static_cast<double>(calls) / static_cast<double>(kEvery) * 1e-3, static_cast<double>(longest) * ns * 1e-3, kinds.c_str());
	}
	LogJson("%s}", line);
}
} // namespace

void LedgerSpent(LedgerThread thread, uint64_t ticks) {
	ticks -= std::min(ticks, Ticks().empty);
	Spent& s = Cost()[static_cast<size_t>(thread)];
	s.timed.fetch_add(1, std::memory_order_relaxed);
	s.ticks.fetch_add(ticks, std::memory_order_relaxed);
	uint64_t longest = s.longest.load(std::memory_order_relaxed);
	while (ticks > longest && !s.longest.compare_exchange_weak(longest, ticks, std::memory_order_relaxed)) {}
}

FrameLedgerShadow& LedgerShadow() {
	static auto* const shadow = new FrameLedgerShadow; // (never freed: the detached threads that call it run until the process ends)
	return *shadow;
}
namespace {
MissingGuides g_missing;
}
NoGuides LedgerMissing(bool wanted) { return LedgerDecides() ? g_missing.Lasting(wanted) : NoGuides::None; }
void     LedgerCallBegan(uint64_t packet) {
	if (LedgerSees()) LedgerRecord(LedgerCall::Dispatch)->Call(LedgerRecords(), packet);
}
void LedgerOutputWritten(const uint32_t (&output)[8]) {
	if (!LedgerRecords()) return;
	const uint64_t base = ((static_cast<uint64_t>(output[1] & 0xffu) << 32u) | output[0]) << 8u; // (any other address is ignored)
	LedgerRecord(LedgerCall::Write)->Write(base, base + 1);
}
void LedgerTake(uint32_t ctx, uint64_t request) {
	const LedgerTime time(LedgerThread::Mark);
	LedgerShadow().Take(ctx, request, t_ledger_passed, t_ledger_from);
}
FlipFrame LedgerCompare(uint64_t request, uint64_t buffer, uint64_t today) {
	if (static FirstFew tell {1}; tell()) {
		LogJson("{\"event\":\"frame_ledger_mode\",\"decides\":%d,\"stamp\":%d}", LedgerDecides() ? 1 : 0, LedgerStampOn() ? 1 : 0);
	}
	char      line[2048];
	FlipFrame answer;
	bool      told = false;
	{
		const LedgerTime time(LedgerThread::Present);
		told = LedgerShadow().Compare(request, buffer, today, line, sizeof(line), &answer);
	}
	if (told) LogJson("%s", line);
	if (LedgerDecides()) g_missing.Flip(answer);
	static std::atomic<uint64_t> flips {0};
	if ((flips.fetch_add(1, std::memory_order_relaxed) + 1) % kEvery == 0) TellCost();
	return answer;
}

} // namespace Picture
