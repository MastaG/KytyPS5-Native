#include "graphics/native_gpu/nativePs5Regs.h"
#include "graphics/native_gpu/nativeStreamFlush.h"
#include "graphics/native_gpu/nativeWatch.h"
#include "graphics/native_gpu/ringWatch.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Libs::Graphics::NativeGpu::AppendStreamTail;
using Libs::Graphics::NativeGpu::AppendStreamWrite;
using Libs::Graphics::NativeGpu::DecideStreamContFlush;
using Libs::Graphics::NativeGpu::FaultCid;
using Libs::Graphics::NativeGpu::FaultVmid;
using Libs::Graphics::NativeGpu::FaultWrite;
using Libs::Graphics::NativeGpu::ParseGfxLockupTimeoutMs;
using Libs::Graphics::NativeGpu::ReservedGfxVmid;
using Libs::Graphics::NativeGpu::RingJudge;
using Libs::Graphics::NativeGpu::RingLook;
using Libs::Graphics::NativeGpu::RingVerdict;
using Libs::Graphics::NativeGpu::StandsAt;
using Libs::Graphics::NativeGpu::StandstillLine;
using Libs::Graphics::NativeGpu::StreamContAction;
using Libs::Graphics::NativeGpu::StreamContInputs;
using Libs::Graphics::NativeGpu::StreamGate;
using Libs::Graphics::NativeGpu::StreamParked;
using Libs::Graphics::NativeGpu::StreamWords;
using Libs::Graphics::NativeGpu::WatchConfig;
using Libs::Graphics::NativeGpu::WatchDecider;
using Libs::Graphics::NativeGpu::WatchedTime;
using Libs::Graphics::NativeGpu::WatchSample;
using Libs::Graphics::NativeGpu::WatchTrigger;
using Libs::Graphics::NativeGpu::WatchTriggerName;

namespace {

void Check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "NativeGpuWatchTests: failed: %s\n", message);
		std::abort();
	}
}

// amdgpu_device_get_job_timeout_settings' reading of lockup_timeout, gfx field.
void TestLockupTimeout() {
	Check(ParseGfxLockupTimeoutMs("5000,10000,10000,5000\n") == 5000, "the BC-250's cmdline: 5 s for gfx");
	Check(ParseGfxLockupTimeoutMs("") == 2000 && ParseGfxLockupTimeoutMs("\n") == 2000, "missing: amdgpu's 2 s default");
	Check(ParseGfxLockupTimeoutMs("0,10000") == 2000, "0: the default");
	Check(ParseGfxLockupTimeoutMs("-1") == -1, "negative: no timeout");
	Check(ParseGfxLockupTimeoutMs("10000") == 10000, "one value for every engine");
	Check(ParseGfxLockupTimeoutMs("0x1388,1") == 5000, "kstrtol base 0");
	Check(ParseGfxLockupTimeoutMs("abc") == 2000, "bad syntax: the default");
	Check(WatchConfig::DefaultGfxMs(5000) == 1500.0 && WatchConfig::DefaultGfxMs(2000) == 600.0 && WatchConfig::DefaultGfxMs(1000) == 500.0 &&
	          WatchConfig::DefaultGfxMs(-1) == 1500.0,
	      "T1 default: clamp(0.3 x T, 500, 1500)");
	Check(WatchConfig::DefaultStreamMaxMs(5000) == 3000.0 && WatchConfig::DefaultStreamMaxMs(2000) == 1000.0 &&
	          WatchConfig::DefaultStreamMaxMs(-1) == 0.0,
	      "stream bound: T - 2 s, half of a short T, none without");
}

// KYTY_NATIVE_GPU_PS5_REGS: one reader for the graphics VMID and the KFD process, the PS5's alignment mode in its default.
void TestPs5Regs() {
	using namespace Libs::Graphics::NativeGpu;
	constexpr uint32_t standard = kPs5Hqd | kPs5KfdGds | kPs5ShMem | kPs5Align;
	Check(ParsePs5Regs(nullptr, true) == standard && ParsePs5Regs("", true) == standard, "unset in primary mode: the default, with align");
	Check(ParsePs5Regs(nullptr, false) == 0 && ParsePs5Regs("", false) == 0, "unset outside primary mode: nothing");
	Check(ParsePs5Regs("hqd,kfd_gds,shmem", true) == (standard & ~kPs5Align), "a list without align turns it off");
	Check(ParsePs5Regs("0", true) == 0, "0: nothing");
	Check(ParsePs5Regs("1", true) == (kPs5GfxPipe | kPs5Accum | kPs5KfdGds) && ParsePs5Regs("all", true) == ParsePs5Regs("1", true),
	      "all and 1 as before");
	std::string unknown;
	Check(ParsePs5Regs("align,,hdq,golden,x", false, &unknown) == (kPs5Align | kPs5Golden) && unknown == "hdq,x", "unknown names are named");
	setenv("KYTY_NATIVE_GPU_PRIMARY", "1", 1);
	unsetenv("KYTY_NATIVE_GPU_PS5_REGS");
	Check(Ps5RegsWanted() == standard, "from the environment, unset");
	setenv("KYTY_NATIVE_GPU_PS5_REGS", "shmem", 1);
	Check(Ps5RegsWanted() == kPs5ShMem, "from the environment, a list");
	unsetenv("KYTY_NATIVE_GPU_PS5_REGS");
	unsetenv("KYTY_NATIVE_GPU_PRIMARY");
}

void TestFaultDecode() {
	// A gfx-ring CPG write fault in VMID 3, CID 0x40 (made-up client).
	const uint32_t status = (3u << 20u) | (1u << 18u) | (0x40u << 9u) | 1u;
	Check(FaultVmid(status) == 3 && FaultWrite(status) && FaultCid(status) == 0x40u, "status fields: VMID 23:20, RW 18, CID 17:9");
}

WatchSample Sample(double now, bool pending, double start, uint32_t p0 = 0) {
	WatchSample s;
	s.now_ms       = now;
	s.gfx_pending  = pending;
	s.gfx_start_ms = start;
	s.progress     = {p0, 0u, 0u};
	return s;
}

void TestStall() {
	WatchConfig c;
	c.t_gfx_ms  = 5000;
	c.gfx_ms    = 1500;
	c.stream_ms = 3000;
	c.margin_ms = 1000;
	WatchDecider d(c);
	Check(d.Feed(Sample(0, false, 0)) == WatchTrigger::None, "idle");
	Check(d.Feed(Sample(100, true, 100)) == WatchTrigger::None, "a job just submitted");
	Check(d.Feed(Sample(1500, true, 100)) == WatchTrigger::None, "1.4 s: under T1");
	Check(d.Feed(Sample(1600, true, 100)) == WatchTrigger::GfxStall, "1.5 s with no progress: T1");
	Check(d.DeadlineMs() == 100.0 + 5000.0 - 1000.0, "deadline: start + T - margin");
	// Progress resets it.
	WatchDecider e(c);
	e.Feed(Sample(0, true, 0, 1));
	Check(e.Feed(Sample(1400, true, 0, 2)) == WatchTrigger::None, "a tracker word moved");
	Check(e.Feed(Sample(2800, true, 0, 2)) == WatchTrigger::None, "1.4 s since it moved");
	Check(e.Feed(Sample(2900, true, 0, 2)) == WatchTrigger::GfxStall, "1.5 s since it moved");
	// A new oldest job (the previous one signalled) restarts the clock even without progress words.
	WatchDecider f(c);
	f.Feed(Sample(0, true, 0));
	Check(f.Feed(Sample(1400, true, 1300)) == WatchTrigger::None, "the oldest job changed at 1.3 s");
	Check(f.Feed(Sample(2799, true, 1300)) == WatchTrigger::None && f.Feed(Sample(2800, true, 1300)) == WatchTrigger::GfxStall,
	      "T1 counts from the later of the two");
	Check(std::isinf(WatchDecider(WatchConfig {-1, 1500, 3000, 1000}).DeadlineMs()), "no amdgpu timeout: no deadline");
}

void TestStreamPark() {
	WatchConfig c;
	c.t_gfx_ms  = 5000;
	c.gfx_ms    = 1500;
	c.stream_ms = 3000;
	WatchDecider d(c);
	WatchSample  s = Sample(0, true, 0);
	s.stream_parked = true;
	Check(d.Feed(s) == WatchTrigger::None, "parked, young");
	s.now_ms = 1600;
	Check(d.Feed(s) == WatchTrigger::StreamParkLog, "parked past T1: logged once, not stopped");
	s.now_ms = 2000;
	Check(d.Feed(s) == WatchTrigger::None, "logged once");
	s.now_ms = 3000;
	Check(d.Feed(s) == WatchTrigger::StreamStall, "parked 3 s: T1s");
}

void TestFaultAndReset() {
	WatchConfig  c;
	WatchDecider d(c);
	WatchSample  s = Sample(0, false, 0);
	s.fault_valid  = true;
	s.fault        = {0x1000, 0x00300001u, 0};
	Check(d.Feed(s) == WatchTrigger::None, "the first answer is the baseline (an old fault)");
	s.now_ms = 20;
	Check(d.Feed(s) == WatchTrigger::None, "the same fault again");
	s.fault = {0x2000, 0x00300001u, 0};
	Check(d.Feed(s) == WatchTrigger::VmFault && FaultVmid(d.Fault().status) == 3, "a new one: T2");
	Check(d.Feed(s) == WatchTrigger::None, "once");
	s.reset = true;
	Check(d.Feed(s) == WatchTrigger::Reset, "a fence error or a guilty context: T4");
	WatchDecider z(c);
	WatchSample  zs = Sample(0, false, 0);
	zs.fault_valid  = true;
	Check(z.Feed(zs) == WatchTrigger::None, "no fault yet");
	zs.fault = {0x3000, 0x00800001u, 0};
	Check(z.Feed(zs) == WatchTrigger::VmFault, "the first fault after an empty baseline (a KFD VMID)");
}

void TestReservedVmid() {
	Check(ReservedGfxVmid(0, 1u << 5) == 5, "nothing before: the primed VMID");
	Check(ReservedGfxVmid(1u << 3, (1u << 3) | (1u << 6)) == 6, "a stale entry and a new one: the new one");
	Check(ReservedGfxVmid(1u << 4, 1u << 4) == 4, "the reserved VMID served us already, alone");
	Check(ReservedGfxVmid((1u << 2) | (1u << 4), (1u << 2) | (1u << 4)) == 0, "two old entries, none new: unclear");
	Check(ReservedGfxVmid(0, (1u << 2) | (1u << 4)) == 0, "two new entries: unclear");
	Check(ReservedGfxVmid(0, 0) == 0, "no entry");
	Check(ReservedGfxVmid(0, 1u) == 0, "VMID 0 is the kernel's");
	Check(ReservedGfxVmid(0, 1u << 7) == 7 || ReservedGfxVmid(1u << 7, 1u << 7) == 7, "VMID 7");
}

void TestEmptyStreamClosePreservesWatchParkAndTrampolines() {
	using Libs::Graphics::NativeGpu::DecideStreamContFlush;
	using Libs::Graphics::NativeGpu::StreamContAction;
	using Libs::Graphics::NativeGpu::StreamContInputs;

	constexpr uint32_t kStreamTramps = 60;
	uint32_t           flag          = 0;
	uint32_t           done          = 0;

	// Empty continuation without closing or age must be skipped without touching flag/done.
	Check(DecideStreamContFlush(StreamContInputs {true, false, false, false, false, false}) == StreamContAction::Skip,
	      "empty non-closing flush is skipped");

	// Empty closing flush must emit a closing chunk even when in_fence/va_stale/handles_changed are set.
	const StreamContAction close_act = DecideStreamContFlush(StreamContInputs {true, true, false, true, true, true});
	Check(close_act == StreamContAction::EmitClosingChunk, "empty closing flush emits closing chunk");

	// Simulate 65 consecutive streams that each end with an empty closing flush (> kStreamTramps).
	for (uint32_t i = 0; i < 65; i++) {
		const uint32_t n = ++flag; // StreamState::Head wait
		// EmitClosingChunk executes AppendStreamDoneLocked(n) + PublishStreamLocked(n, va, len).
		if (DecideStreamContFlush(StreamContInputs {true, true, false, false, false, false}) == StreamContAction::EmitClosingChunk) {
			done = n;
		}
		if (n > kStreamTramps) {
			Check(static_cast<int32_t>(done - (n - kStreamTramps)) >= 0, "trampoline ring never stalls on empty closes");
		}
	}

	// Open the next stream and simulate a 601 ms CPU-side pause on steammachine (t_gfx_ms = 2000, gfx_ms = 600).
	const uint32_t next_n      = ++flag;
	const bool     stream_open = true;
	// CP has entered the head wait (done == flag - 1 if previous close skipped AppendStreamDone, or done == flag if CP caught up).
	// Specifically, at the head of the new stream, CP writes done = next_n on entering the first chunk; wait is for next_n:
	// With EmitClosingChunk on the previous stream, done == next_n - 1 before head, and after head's AppendStreamDone done == flag.
	done = next_n;
	WatchConfig c;
	c.t_gfx_ms  = 2000;
	c.gfx_ms    = 600.0;
	c.stream_ms = 3000.0;
	c.margin_ms = 1000.0;
	WatchDecider d(c);

	WatchSample s;
	s.now_ms        = 0.0;
	s.gfx_pending   = true;
	s.gfx_start_ms  = 0.0;
	s.progress      = {1u, 0u, done};
	s.stream_parked = stream_open && (done == flag);
	Check(d.Feed(s) == WatchTrigger::None, "new stream starts clean");

	s.now_ms = 601.0;
	Check(d.Feed(s) == WatchTrigger::StreamParkLog, "601 ms CPU pause with done == flag logs StreamParkLog, not GfxStall");
	s.now_ms = 1500.0;
	Check(d.Feed(s) == WatchTrigger::None, "stays parked under 3000 ms");
	s.now_ms = 3000.0;
	Check(d.Feed(s) == WatchTrigger::StreamStall, "fires StreamStall at 3000 ms");

	// Non-empty continuation priority order remains intact.
	Check(DecideStreamContFlush(StreamContInputs {false, false, false, true, true, true}) == StreamContAction::BreakInFence, "in_fence first");
	Check(DecideStreamContFlush(StreamContInputs {false, false, false, false, true, true}) == StreamContAction::BreakVa, "va_stale second");
	Check(DecideStreamContFlush(StreamContInputs {false, false, true, false, false, true}) == StreamContAction::BreakAge, "aged third");
	Check(DecideStreamContFlush(StreamContInputs {false, true, true, false, false, true}) == StreamContAction::BreakHandles,
	      "closing non-empty ignores age and checks handles");
	Check(DecideStreamContFlush(StreamContInputs {false, true, false, false, false, false}) == StreamContAction::NormalChunk,
	      "normal closing chunk");
}

WatchConfig EndingConfig(int64_t t_gfx_ms = 10000) {
	WatchConfig c;
	c.t_gfx_ms   = t_gfx_ms;
	c.gfx_ms     = WatchConfig::DefaultGfxMs(t_gfx_ms);
	c.stream_ms  = 3000.0;
	c.margin_ms  = 1000.0;
	c.stream_end = true;
	c.chain_ms   = WatchConfig::DefaultStreamMaxMs(t_gfx_ms);
	c.standstill = true;
	return c;
}

// Polls every 20 ms from `from` to `to`, with what `sample(now)` says, until something fires.
template <typename F>
WatchTrigger Poll(WatchDecider& d, double from, double to, const F& sample, double* at) {
	for (double now = from; now <= to; now += 20.0) {
		WatchSample s = sample(now);
		s.now_ms      = now;
		s.planned_ms  = now;
		if (const WatchTrigger t = d.Feed(s); t != WatchTrigger::None && t != WatchTrigger::StreamParkLog && t != WatchTrigger::StandstillLog) {
			*at = now;
			return t;
		}
	}
	return WatchTrigger::None;
}
WatchSample Parked(double start, uint32_t done, bool parked = true) {
	WatchSample s   = Sample(0, true, start);
	s.progress      = {1u, 0u, done};
	s.stream_parked = parked;
	return s;
}

// The worker is late, for any length of time: its chain ends, its job with it, and nothing stops the title.
void TestLateWorkerEndsItsChain() {
	WatchDecider d(EndingConfig());
	double       at = 0;
	Check(Poll(d, 20, 60000, [](double) { return Parked(20, 5); }, &at) == WatchTrigger::StreamEnd && at == 3020.0, "parked 3 s: the chain ends");
	WatchSample idle = Sample(0, false, 0);
	idle.progress    = {1u, 0u, 5u};
	Check(Poll(d, at + 20, 60000, [&](double) { return idle; }, &at) == WatchTrigger::None, "the job ended with it: quiet for as long as the worker takes");
	// The next chain, and the worker is late again.
	Check(Poll(d, 60020, 70000, [](double) { return Parked(60020, 6); }, &at) == WatchTrigger::StreamEnd && at == 63020.0, "the next chain ends the same way");
	// A feed that never stops for 3 s stays as it is until its job is old.
	WatchDecider e(EndingConfig());
	Check(Poll(e, 0, 7900, [](double now) { return Parked(0, static_cast<uint32_t>(now / 1000.0)); }, &at) == WatchTrigger::None, "a slow feed goes on");
}

// amdgpu times the job, not the stall: a chain that is parked late in its job's life ends before that timer, for every
// length of it, and a hang found after that still leaves the stop its time.
void TestChainEndsBeforeAmdgpusTimer() {
	for (const int64_t t: {2000, 5000, 10000}) {
		const WatchConfig c = EndingConfig(t);
		WatchDecider      d(c);
		const double      last = c.chain_ms - 100.0; // the CP's last progress
		double            at   = 0;
		Check(Poll(d, 0, 60000, [&](double now) { return Parked(0, now < last ? static_cast<uint32_t>(now) : 1u); }, &at) == WatchTrigger::StreamEnd &&
		          at <= c.chain_ms + 20.0 && at < static_cast<double>(t),
		      "the chain ends by its job's age");
	}
	const WatchConfig c = EndingConfig(5000);
	WatchDecider      d(c);
	double            at = 0;
	Check(Poll(d, 0, 60000, [](double) { return Parked(0, 1); }, &at) == WatchTrigger::StreamEnd, "ended");
	Check(Poll(d, at + 20, 60000, [](double) { return Parked(0, 1, false); }, &at) == WatchTrigger::StreamStall && at < d.DeadlineMs(),
	      "a CP that does not take the end hangs: found in time for the stop");
}

// What the CP does with the end of its chain: a hang in what lies before it, and a worker that was quicker than the watchdog.
void TestHangBehindAnEndedChain() {
	WatchDecider d(EndingConfig());
	double       at = 0;
	Check(Poll(d, 0, 9000, [](double) { return Parked(0, 5); }, &at) == WatchTrigger::StreamEnd, "ended");
	const double ended = at;
	WatchSample  s     = Parked(0, 5, false);
	s.now_ms           = ended + 5000.0;
	s.planned_ms       = ended + 20.0;
	Check(d.Feed(s) == WatchTrigger::None, "one look, however late, proves nothing");
	Check(Poll(d, ended + 5020, ended + 9000, [](double) { return Parked(0, 5, false); }, &at) == WatchTrigger::StreamStall && at == ended + 5240.0,
	      "grace_ms of watching does");
	WatchDecider e(EndingConfig());
	Check(Poll(e, 0, 9000, [](double) { return Parked(0, 5); }, &at) == WatchTrigger::StreamEnd &&
	          Poll(e, at + 20, 9000, [](double) { return Parked(0, 5); }, &at) == WatchTrigger::StreamEnd,
	      "still parked: asked again");
	// The switch off: as before.
	WatchConfig c = EndingConfig();
	c.stream_end  = false;
	WatchDecider f(c);
	Check(Poll(f, 0, 9000, [](double) { return Parked(0, 5); }, &at) == WatchTrigger::StreamStall && at == 3000.0, "KYTY_NATIVE_GPU_WATCH_STREAM_END=0");
}

void TestStandstill() {
	const auto job = [](double) { return Sample(0, true, 0, 1); };
	double     at  = 0;
	// This thread, and the title with it, did not run from 0.1 to 4 s.
	WatchDecider d(EndingConfig());
	Check(Poll(d, 0, 100, job, &at) == WatchTrigger::None, "running");
	WatchSample s = job(0);
	s.now_ms      = 4000;
	s.planned_ms  = 120;
	Check(d.Feed(s) == WatchTrigger::StandstillLog && d.MissedMs() == 3880.0, "a late look is no stall, and is told");
	s.now_ms = s.planned_ms = 4020;
	Check(d.Feed(s) == WatchTrigger::None, "once");
	Check(Poll(d, 4040, 5360, job, &at) == WatchTrigger::None, "the title gets what is left of its time");
	Check(Poll(d, 5380, 9000, job, &at) == WatchTrigger::GfxStall && at == 5380.0, "and a GPU that hangs is found: 1.5 s of watching in all");
	// Whatever the machine's load, a hang is found: each poll comes after three times its time, so the count takes three times as long and no more.
	WatchDecider m(EndingConfig());
	double       found = 0;
	for (double now = 0; found == 0; now += 60) {
		s            = job(0);
		s.now_ms     = now;
		s.planned_ms = std::max(0.0, now - 40);
		found        = m.Feed(s) == WatchTrigger::GfxStall ? now : 0;
		Check(now < 5000, "found");
	}
	Check(found >= 4400 && found <= 4600, "three times T1");
	// A machine that waits for memory while this thread runs excuses nothing: a hang can be what makes it wait (there is nothing to hand in here).
	// The first look at a job is the late one.
	WatchDecider p(EndingConfig());
	(void)p.Feed(Sample(0, false, 0, 1));
	s            = Sample(5000, true, 10, 1);
	s.planned_ms = 20;
	Check(p.Feed(s) == WatchTrigger::StandstillLog, "submitted just before the standstill");
	Check(Poll(p, 5020, 9000, [](double) { return Sample(0, true, 10, 1); }, &at) == WatchTrigger::GfxStall && at == 6500.0, "and has T1 from then on");
	// What stood still before the CP moved does not lengthen the next count.
	WatchDecider x(EndingConfig());
	(void)x.Feed(job(0));
	s            = Sample(0, true, 0, 2);
	s.now_ms     = 4000;
	s.planned_ms = 20;
	Check(x.Feed(s) == WatchTrigger::None && x.MissedMs() == 0.0, "it moved meanwhile");
	Check(Poll(x, 4020, 9000, [](double) { return Sample(0, true, 0, 2); }, &at) == WatchTrigger::GfxStall && at == 5500.0, "T1 from there");
	// A parked chain is ended by that first look: its job may be near its end.
	WatchDecider q(EndingConfig());
	(void)q.Feed(Parked(0, 5));
	s            = Parked(0, 5);
	s.now_ms     = 8000;
	s.planned_ms = 20;
	Check(q.Feed(s) == WatchTrigger::StreamEnd, "parked through a standstill");
	// Through a shorter one, which its limit would have taken for the worker's fault: told once, with and without the end of chains.
	for (const bool ends: {true, false}) {
		WatchConfig pc = EndingConfig();
		pc.stream_end  = ends;
		WatchDecider k(pc);
		(void)k.Feed(Parked(0, 5));
		s            = Parked(0, 5);
		s.now_ms     = 4000;
		s.planned_ms = 20;
		Check(k.Feed(s) == WatchTrigger::StandstillLog && k.MissedMs() == 3980.0, "parked for 4 s in which nobody watched");
		s.now_ms = s.planned_ms = 4020;
		Check(k.Feed(s) == WatchTrigger::None, "told once");
		Check(Poll(k, 4040, 9000, [](double) { return Parked(0, 5); }, &at) == (ends ? WatchTrigger::StreamEnd : WatchTrigger::StreamStall) && at == 6980.0,
		      "and the worker has its 3 s from then on");
	}
	// A thread that comes a little late, as every thread does.
	WatchDecider u(EndingConfig());
	for (double now = 20; now < 9990; now += 20) {
		s            = Sample(now, true, 0, static_cast<uint32_t>(now / 400));
		s.planned_ms = now - 0.1;
		Check(u.Feed(s) == WatchTrigger::None, "a job that moves every 400 ms");
	}
	// A hang while every look comes a little late: the stall is found a little later, and nothing is said of a standstill that was none.
	for (const double late: {0.1, 0.25}) { // (7.5 and 19 ms in 75 looks: up to one look's time)
		WatchDecider h(EndingConfig());
		WatchTrigger t   = WatchTrigger::None;
		double       now = 0;
		for (; t == WatchTrigger::None && now < 3000; now += t == WatchTrigger::None ? 20 : 0) {
			s            = job(0);
			s.now_ms     = now;
			s.planned_ms = now - late;
			t            = h.Feed(s);
		}
		Check(t == WatchTrigger::GfxStall && now >= 1500 && now <= 1540, "found, and the first thing told");
	}
	// The line is read by what tells how a run ended.
	const std::string line = StandstillLine(3880.4, 2, "oldest gfx job 4000 ms old");
	Check(line == "native watch: Kyty itself did not run for 3880 ms while the GPU was waited for; they are not counted (2 so far; oldest gfx job 4000 ms old)\n", "its text");
	Check(line.find(WatchTriggerName(WatchTrigger::GfxStall)) == std::string::npos && line.find("goes on") == std::string::npos, "it finds no hang, and promises nothing");
	// The switch off: as before.
	WatchConfig c = EndingConfig();
	c.standstill  = false;
	WatchDecider r(c);
	(void)r.Feed(job(0));
	s            = job(0);
	s.now_ms     = 6000;
	s.planned_ms = 20;
	Check(r.Feed(s) == WatchTrigger::GfxStall, "KYTY_NATIVE_GPU_WATCH_STANDSTILL=0");
}

// Where amdgpu's timer resets the GPU, no standstill may take a hang past it: the stop begins while it still has its time, wherever in the job's life nobody
// watched and for however long, unless the standstill itself outlasted that. Where it resets nothing a hang gets all of T1 watched.
void TestStandstillAndRecovery() {
	for (const int64_t t: {2000, 5000, 10000}) {
		for (const bool recovery: {true, false}) {
			for (double from = 20; from < static_cast<double>(t); from += 180) {
				for (const double lasts: {100.0, 1000.0, 4000.0, 9000.0}) {
					WatchConfig c = EndingConfig(t);
					c.recovery    = recovery;
					WatchDecider d(c), before([&] { WatchConfig off = c; off.standstill = false; return off; }());
					double       at = -1, at_before = -1;
					for (double now = 0, planned = 0; at < 0 || at_before < 0; planned = now + 20, now = now < from && planned >= from ? planned + lasts : planned) {
						WatchSample s = Sample(now, true, 0, 1);
						s.planned_ms  = planned;
						at            = at < 0 && d.Feed(s) == WatchTrigger::GfxStall ? now : at;
						at_before     = at_before < 0 && before.Feed(s) == WatchTrigger::GfxStall ? now : at_before;
						Check(now < 60000, "found");
					}
					Check(at >= at_before, "never sooner than without the switch");
					if (!recovery) {
						Check(at >= c.gfx_ms && at <= c.gfx_ms + lasts + 20.0, "all of T1 watched");
						continue;
					}
					const double last = static_cast<double>(t) - c.margin_ms - (t > 4000 ? 1000.0 : 0.0);
					Check(d.LatestMs() == last && at <= std::max(at_before, last + 20.0), "in time for the stop, or as soon as without the switch");
				}
			}
		}
	}
	// A chain that ended just before that moment still has its grace: what was not watched is not taken for the CP's.
	WatchDecider d(EndingConfig());
	WatchSample  s = Parked(0, 5);
	(void)d.Feed(s);
	double at = 0;
	s.now_ms  = 4900; // (4880 ms of it not watched)
	s.planned_ms = 20;
	Check(d.Feed(s) == WatchTrigger::StandstillLog, "parked meanwhile");
	Check(Poll(d, 4920, 9000, [](double) { return Parked(0, 5); }, &at) == WatchTrigger::StreamEnd && at == 7880.0, "the chain ends");
	Check(Poll(d, 7900, 9000, [](double) { return Parked(0, 5, false); }, &at) == WatchTrigger::StreamStall && at == 8140.0, "and the CP has 250 ms to take it");
	WatchConfig none = EndingConfig(-1);
	Check(std::isinf(WatchDecider(none).LatestMs()), "no timer: no such moment");
}

// The stop has time for the wave kill, however late in its job's life a hang is found: with amdgpu.gpu_recovery=0 nothing else frees the ring.
void TestStopHasTime() {
	const auto found = [](int64_t t, double since) {
		WatchDecider d(EndingConfig(t));
		double       at = 0;
		Check(Poll(d, 0, 60000, [&](double now) { return Sample(0, true, 0, now < since ? static_cast<uint32_t>(now) + 1u : 0u); }, &at) == WatchTrigger::GfxStall,
		      "found");
		return std::array<double, 3> {at, d.DeadlineMs(), d.StopByMs(at)};
	};
	for (double since = 0; since <= 60000 - 1520; since += 250) {
		const auto [at, deadline, by] = found(10000, since);
		Check(by - at > 1000.0 && (by == deadline || by == at + 2000.0), "a timeout of 10 s");
		Check(by == deadline || deadline - at <= 1000.0, "amdgpu's timer first, where that leaves the time");
	}
	const auto [at, deadline, by] = found(2000, 0); // the driver's default: as before
	Check(by == deadline && deadline == 1000.0 && at == 600.0, "a timeout of 2 s");
	const auto late = found(2000, 5000);
	Check(late[2] == late[0] + 2000.0, "but none begins when it is over");
	Check(found(-1, 0)[2] == found(-1, 0)[0] + 2000.0, "no timeout");
}

constexpr std::array<uint32_t, 3> kJobEnd = {0xc0012800u, 0x80000000u, 0x80000000u}; // what kCpShadowOff begins with

// The stream's words and trampolines, and a CP that runs the packets nativeStreamFlush.h makes of them.
struct StreamModel {
	static constexpr uint32_t kTramps = 60; // Shadow::kStreamTramps
	static constexpr uint64_t kWords = 0x1000, kTramp = 0x2000, kIbs = 0x100000, kIbSize = 0x100;

	volatile uint32_t                  words[3] {}; // flag, done, dry
	volatile uint32_t                  tramps[kTramps * 8] {};
	std::vector<std::vector<uint32_t>> ibs;
	std::vector<uint32_t>              ran; // the contents, in the order the CP ran them
	std::vector<uint32_t>              at;  // what the CP is in
	size_t                             dw = 0;

	explicit StreamModel(size_t n): ibs(n) {}
	volatile uint32_t* Tramp(uint32_t n) { return tramps + static_cast<size_t>(n % kTramps) * 8; }
	static StreamWords Words(uint32_t n) { return {kWords, kWords + 4, kWords + 8, kTramp + 32ull * (n % kTramps)}; }
	static std::vector<uint32_t> Content(uint32_t id) { return {0xc0001000u, id}; } // a NOP that says which

	void Start(std::vector<uint32_t> job) {
		at = std::move(job);
		dw = 0;
	}
	// Runs until the job ends (true) or it waits (false).
	bool Run() {
		while (dw < at.size()) {
			const uint32_t h = at[dw];
			if (h == 0xffff1000u) {
				dw++;
				continue;
			}
			const uint32_t  op   = (h >> 8u) & 0xffu;
			const uint32_t* b    = &at[dw + 1];
			const size_t    next = dw + 2 + ((h >> 16u) & 0x3fffu);
			if (op == 0x37u) {
				words[(b[1] - kWords) / 4] = b[3];
			} else if (op == 0x3cu) {
				if (static_cast<int32_t>(words[(b[1] - kWords) / 4] - b[3]) < 0) {
					return false;
				}
				std::atomic_thread_fence(std::memory_order_seq_cst);
			} else if (op == 0x3fu) {
				if (b[0] >= kIbs) {
					at = std::vector<uint32_t>(ibs[(b[0] - kIbs) / kIbSize]);
				} else {
					std::vector<uint32_t> t(8);
					for (size_t k = 0; k < 8; k++) {
						t[k] = tramps[(b[0] - kTramp) / 4 + k];
					}
					at = std::move(t);
				}
				dw = 0;
				continue;
			} else if (op == 0x10u) {
				ran.push_back(b[0]);
			}
			dw = next;
		}
		return true;
	}
};

// The four ways a chain ends with an empty trampoline before the next chunk goes as a new one. The CP then waits at the
// new head for a worker that is late: that has to look like it, not like a hang, and no trampoline may stay in use.
void TestDoneWordAfterEveryEnd() {
	const struct {
		StreamContInputs in;
		StreamContAction action;
	} ways[] = {{{false, false, false, true, false, false}, StreamContAction::BreakInFence},
	            {{false, false, false, false, true, false}, StreamContAction::BreakVa},
	            {{false, false, true, false, false, false}, StreamContAction::BreakAge},
	            {{false, false, false, false, false, true}, StreamContAction::BreakHandles}};
	for (const auto& way: ways) {
		StreamModel    cp(1);
		uint32_t       n = 0;
		const auto&    kOff = kJobEnd;
		for (uint32_t i = 0; i < 150; i++) {
			if (n != 0) {
				Check(DecideStreamContFlush(way.in) == way.action, "the chain ends this way");
				Check(static_cast<int32_t>(cp.words[1] - (n - StreamModel::kTramps)) >= 0, "the trampoline is free again");
				StreamGate::Write(cp.Tramp(n), &cp.words[0], n, kOff);
				Check(cp.Run(), "the job ends with its chain");
			}
			std::vector<uint32_t> head = StreamModel::Content(i);
			AppendStreamTail(head, StreamModel::Words(n + 1), n + 1, true);
			n++;
			cp.Start(head);
			Check(!cp.Run() && cp.words[2] == n, "the CP waits at the new head");
			Check(cp.words[1] == cp.words[0] && StreamParked(&cp.words[0], &cp.words[2]), "and has told that it is past the chunk before");
		}
		// The worker is late now: a CPU-side stall, and with it no gfx stall.
		WatchDecider d(EndingConfig());
		double       at = 0;
		Check(Poll(d, 0, 9000, [&](double) { return Parked(0, cp.words[1], StreamParked(&cp.words[0], &cp.words[2])); }, &at) == WatchTrigger::StreamEnd && at == 3000.0,
		      "late after such an end: the chain ends, no gfx stall");
	}
}

// The CP stands in the newest chunk: `done` has its number, as while the CP waits for the next one. The watchdog ends no chain there. It may hang, or wait for
// a label that the CPU sets, so it has as long as a parked one; then it is a gfx stall.
void TestHangInTheNewestChunk() {
	StreamModel           cp(2);
	std::vector<uint32_t> head = StreamModel::Content(0);
	AppendStreamTail(head, StreamModel::Words(1), 1, true);
	cp.Start(head);
	Check(!cp.Run() && StreamParked(&cp.words[0], &cp.words[2]), "parked at the head");
	AppendStreamWrite(cp.ibs[1], StreamModel::Words(1).done, 1);
	const uint32_t never[] = {0xc0053c00u, 5u, static_cast<uint32_t>(StreamModel::kWords), 0u, 1000u, 0xffffffffu, 4u}; // (stands for any packet that does not end)
	cp.ibs[1].insert(cp.ibs[1].end(), std::begin(never), std::end(never));
	AppendStreamTail(cp.ibs[1], StreamModel::Words(2), 2, false);
	const uint32_t chain[] = {0xc0023f00u, static_cast<uint32_t>(StreamModel::kIbs + StreamModel::kIbSize), 0u, 0u};
	StreamGate::Write(cp.Tramp(1), &cp.words[0], 1, chain);
	Check(!cp.Run() && cp.words[1] == cp.words[0] && !StreamParked(&cp.words[0], &cp.words[2]), "in the chunk");
	StreamGate gate;
	Check(gate.EndParked(&cp.words[0], &cp.words[2], [&](uint32_t n) { return cp.Tramp(n); }, kJobEnd) == 0 && cp.words[0] == 1u, "no chain to end");
	const auto in_it = [&](double) {
		WatchSample s = Parked(0, cp.words[1], StreamParked(&cp.words[0], &cp.words[2]));
		s.stream_last = cp.words[1] == cp.words[0] && !s.stream_parked;
		return s;
	};
	WatchDecider d(EndingConfig());
	double       at = 0;
	Check(Poll(d, 0, 9000, in_it, &at) == WatchTrigger::GfxStall && at == 3000.0, "a hang in the newest chunk");
	WatchDecider told(EndingConfig());
	WatchSample  s = in_it(0);
	Check(told.Feed(s) == WatchTrigger::None, "it has just begun");
	s.now_ms = s.planned_ms = 1500;
	Check(told.Feed(s) == WatchTrigger::StreamParkLog && told.Feed(s) == WatchTrigger::None, "told once at T1: the log is to show how often it goes on after that");
}

// A worker that publishes and a watchdog that ends whatever chain it finds the CP parked on: every chunk runs once, in
// order, and no end is written where a chunk went.
void TestStreamGate() {
	constexpr uint32_t                kChunks = 20000;
	const auto&                       kOff    = kJobEnd;
	StreamModel                       cp(kChunks + 1);
	StreamGate                        gate;
	std::mutex                        mutex;
	std::deque<std::vector<uint32_t>> jobs;
	std::atomic<bool>                 open {false}, stop {false};
	std::atomic<uint32_t>             ended {0};
	std::thread                       ring([&] {
        for (;;) {
            std::vector<uint32_t> job;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (jobs.empty()) {
                    if (stop) {
                        return;
                    }
                } else {
                    job = std::move(jobs.front());
                    jobs.pop_front();
                }
            }
            cp.Start(std::move(job));
            while (!cp.Run()) {
                std::this_thread::yield();
            }
        }
	});
	std::thread                       watch([&] {
        while (!stop) {
            {
                std::lock_guard<StreamGate> hold(gate);
                if (open && gate.EndParked(&cp.words[0], &cp.words[2], [&](uint32_t n) { return cp.Tramp(n); }, kOff) != 0) {
                    open = false;
                    ended++;
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
	});
	// Shadow::StreamFlushLocked and PublishStreamLocked, as far as the chain goes.
	bool     cont    = false;
	uint32_t pending = 0;
	uint32_t refused = 0;
	for (uint32_t i = 1; i <= kChunks; i++) {
		if (i % 512u == 0) {
			std::this_thread::sleep_for(std::chrono::microseconds(300));
		}
		std::vector<uint32_t> batch;
		if (cont && DecideStreamContFlush({false, false, false, false, false, false, gate.Ended(pending)}) == StreamContAction::NormalChunk) {
			AppendStreamWrite(batch, StreamModel::Words(pending).done, pending);
			const auto content = StreamModel::Content(i);
			batch.insert(batch.end(), content.begin(), content.end());
			AppendStreamTail(batch, StreamModel::Words(pending + 1), pending + 1, false);
			cp.ibs[i] = batch;
			while (static_cast<int32_t>(cp.words[1] - (pending - StreamModel::kTramps)) < 0) {
				std::this_thread::yield();
			}
			std::lock_guard<StreamGate> hold(gate);
			if (!gate.Ended(pending)) {
				const uint32_t chain[] = {0xc0023f00u, static_cast<uint32_t>(StreamModel::kIbs + i * StreamModel::kIbSize), 0u, 0u};
				StreamGate::Write(cp.Tramp(pending), &cp.words[0], pending, chain);
				pending++;
				continue;
			}
			refused++;
		}
		batch = StreamModel::Content(i); // the head of a new chain
		pending++;
		AppendStreamTail(batch, StreamModel::Words(pending), pending, true);
		{
			std::lock_guard<std::mutex> lock(mutex);
			jobs.push_back(batch);
		}
		cont = true;
		open = true;
	}
	{
		std::lock_guard<StreamGate> hold(gate);
		open = false;
		if (!gate.Ended(pending)) {
			while (static_cast<int32_t>(cp.words[1] - (pending - StreamModel::kTramps)) < 0) {
				std::this_thread::yield();
			}
			StreamGate::Write(cp.Tramp(pending), &cp.words[0], pending, kOff);
		}
	}
	stop = true;
	watch.join();
	ring.join();
	Check(cp.ran.size() == kChunks, "every chunk ran once");
	for (uint32_t i = 0; i < kChunks; i++) {
		Check(cp.ran[i] == i + 1, "in order");
	}
	Check(ended > 0, "and the watchdog ended chains meanwhile");
	std::fprintf(stderr, "NativeGpuWatchTests: %u chains ended under the worker, %u chunks refused\n", ended.load(), refused);
}

void TestWatchedTime() {
	WatchedTime t;
	double      now = 5000000, at = t.Look(now);
	const double began = at;
	for (int i = 0; i < 1000; i++) {
		at = t.Look(now += 10);
	}
	Check(at - began == 10000.0, "a thread that looks every 10 ms");
	at = t.Look(now += 240000); // four minutes in which nothing ran
	Check(at - began == 10100.0, "a standstill is one look");
	Check(t.Look(now += 60) - began == 10160.0, "and it goes on");
	RingJudge j; // a queue that had just been given work before it, and has not said that it is done
	Check(!j.Due(at, 7, 8) && !j.Due(at + 100, 7, 8), "not judged by its first look after it");
}

// One ring over `seconds`, a look a second; the last verdict that is not None, and when.
struct RingRun {
	RingVerdict verdict = RingVerdict::None;
	double      at_s    = 0.0; // the last one's
	int         lines   = 0;
};
template <typename F>
RingRun RunRing(RingJudge& j, double seconds, const F& look) {
	RingRun r;
	for (double s = 0; s <= seconds; s += 1.0) {
		if (!j.Due(s * 1e3, 7, 8)) {
			continue;
		}
		const RingVerdict v = j.Judge(s * 1e3, look(s), 12000, 24000);
		if (v != RingVerdict::None) {
			r.verdict = v;
			r.at_s    = s;
			r.lines++;
			if (v != RingVerdict::LogWait && v != RingVerdict::LogNotGiven) {
				return r;
			}
		}
	}
	return r;
}
void TestRingJudge() {
	{
		RingJudge j;
		const RingRun r = RunRing(j, 36000, [](double) { return RingLook {true, 1, true}; });
		Check(r.verdict == RingVerdict::LogWait && r.at_s == 12.0 && r.lines == 1, "a queue that waits for the title: ten hours, one line");
	}
	{
		RingJudge j;
		const RingRun r = RunRing(j, 100, [](double) { return RingLook {true, 1, false}; });
		Check(r.verdict == RingVerdict::Stuck && r.at_s == 24.0, "one that neither moves nor waits");
	}
	{
		RingJudge j;
		const RingRun r = RunRing(j, 1000, [](double s) { return RingLook {true, 1, s < 500}; });
		Check(r.verdict == RingVerdict::Stuck && r.at_s >= 523.0 && r.at_s <= 525.0, "released after 500 s and still there: stuck from then on");
	}
	{
		RingJudge j;
		const RingRun r = RunRing(j, 1000, [](double) { return RingLook {false, 0, false}; });
		Check(r.verdict == RingVerdict::LogNotGiven && r.lines == 17 && r.at_s == 972.0, "work Kyty still holds is not the ring's fault, nor lost: told every minute");
	}
	{
		RingJudge j;
		const RingRun r = RunRing(j, 1000, [](double) { return RingLook {true, 0, false}; });
		Check(r.verdict == RingVerdict::Lost && r.at_s == 12.0, "all jobs ended and no point");
	}
	{
		RingJudge j;
		const RingRun r = RunRing(j, 1000, [](double s) { return RingLook {true, s < 5 ? 1 : -62, true}; });
		Check(r.verdict == RingVerdict::Reset && r.at_s == 5.0, "a job amdgpu reset");
	}
	// Each ring alone: one waits, one moves, one hangs.
	RingJudge waits, moves, hangs;
	for (uint32_t s = 0; s < 24; s++) {
		const double ms = s * 1e3;
		Check(!waits.Due(ms, 7, 8) || waits.Judge(ms, {true, 1, true}, 12000, 24000) != RingVerdict::Stuck, "the waiting one");
		Check(!moves.Due(ms, s, s + 1), "a ring that moves is never looked at");
		Check(!hangs.Due(ms, 7, 8) || hangs.Judge(ms, {true, 1, false}, 12000, 24000) == RingVerdict::None, "the hung one, before its time");
	}
	Check(hangs.Due(24000, 7, 8) && hangs.Judge(24000, {true, 1, false}, 12000, 24000) == RingVerdict::Stuck, "found beside the others");
}

struct TestWait {
	uint64_t from = 0, to = 0, addr = 0;
	[[nodiscard]] bool Met(uint64_t value) const { return value == 1; }
};
void TestStandsAt() {
	std::array<uint64_t, 4> label {};
	uint64_t                tracker = 10;
	const auto              passed  = [&](uint64_t point) { return tracker >= point; };
	const auto              read    = [&](const TestWait& w, uint64_t* v) {
        *v = w.addr < label.size() ? label[w.addr] : 0;
        return w.addr < label.size();
	};
	const std::vector<TestWait> waits {{10, 11, 0}, {11, 12, 1}, {11, 12, 2}};
	Check(StandsAt(waits, passed, read) == &waits[0], "at the first");
	label[0] = 1;
	Check(StandsAt(waits, passed, read) == nullptr, "released and not past it: work, or a store it missed");
	tracker = 11;
	Check(StandsAt(waits, passed, read) == &waits[1], "at the second");
	label[0] = 0; // the title has set it back
	Check(StandsAt(waits, passed, read) == &waits[1], "a wait it is past does not count again");
	label[1] = 1;
	Check(StandsAt(waits, passed, read) == &waits[2], "the next in the same stretch");
	tracker = 12;
	Check(StandsAt(waits, passed, read) == nullptr, "past them all: what is left is work");
	tracker = 9;
	Check(StandsAt(waits, passed, read) == nullptr, "not there yet: it hangs in what lies before");
	tracker = 10;
	Check(StandsAt(std::vector<TestWait> {{10, 11, 99}}, passed, read) == nullptr, "a label nobody can read");
	Check(StandsAt(std::vector<TestWait> {}, passed, read) == nullptr, "no wait");
}

} // namespace

int main() {
	TestLockupTimeout();
	TestPs5Regs();
	TestFaultDecode();
	TestStall();
	TestStreamPark();
	TestFaultAndReset();
	TestReservedVmid();
	TestEmptyStreamClosePreservesWatchParkAndTrampolines();
	TestLateWorkerEndsItsChain();
	TestChainEndsBeforeAmdgpusTimer();
	TestHangBehindAnEndedChain();
	TestStandstill();
	TestStandstillAndRecovery();
	TestStopHasTime();
	TestDoneWordAfterEveryEnd();
	TestHangInTheNewestChunk();
	TestStreamGate();
	TestWatchedTime();
	TestRingJudge();
	TestStandsAt();
	std::fprintf(stderr, "NativeGpuWatchTests: all passed\n");
	return 0;
}
