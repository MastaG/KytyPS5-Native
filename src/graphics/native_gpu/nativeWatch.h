#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVEWATCH_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVEWATCH_H_

// The hang watchdog's decisions (Shadow::WatchLoop does the I/O): samples in, a trigger out. Pure, so the
// thresholds are unit-tested without a GPU (tests/NativeGpuWatchTests.cpp).
//
// On the PS5 the kernel owns the title's queues: a GPU timeout or a page fault resets the GPU or the queue and the
// title is terminated, while the system's compositor on the other gfx pipe stays up. On the BC-250 amdgpu owns the
// one gfx ring, and its own recovery is what kills the board: a per-queue reset whose ring test fails (shadowing
// left on by a job that never reached its end, waves that never finish) escalates to MODE1, which the BC-250 does
// not come back from. So Kyty plays the PS5 kernel's part before amdgpu's timer fires: it notices a stuck gfx job or
// a fault well inside amdgpu's gfx lockup_timeout, stops the title's GPU work as a title's end does
// (Shadow::StopGpu: exit guards, KFD queues destroyed, guest waits released) and ends the process.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>

namespace Libs::Graphics::NativeGpu {

// amdgpu's gfx job timeout in ms from the lockup_timeout module parameter ("[GFX[,Compute[,SDMA[,Video]]]]"), as
// amdgpu_device_get_job_timeout_settings reads it: a missing or empty parameter, or a 0 field, is the 2000 ms
// default; a negative one disables the timeout (returned as -1). A single value applies to every engine, so the first
// field is the gfx one either way. Bad syntax keeps the default (amdgpu refuses to load with it anyway).
inline int64_t ParseGfxLockupTimeoutMs(std::string_view text) {
	constexpr int64_t kDefault = 2000;
	const size_t      comma    = text.find(',');
	std::string       field(text.substr(0, comma));
	while (!field.empty() && (field.back() == '\n' || field.back() == ' ' || field.back() == '\t')) {
		field.pop_back();
	}
	if (field.empty()) {
		return kDefault;
	}
	char*           end = nullptr;
	const long long v   = std::strtoll(field.c_str(), &end, 0);
	if (end == field.c_str() || *end != '\0') {
		return kDefault;
	}
	return v == 0 ? kDefault : (v < 0 ? -1 : static_cast<int64_t>(v));
}

// GCVM_L2_PROTECTION_FAULT_STATUS as AMDGPU_INFO_GPUVM_FAULT returns it (gc_10_1_0_sh_mask.h): the faulting client
// (CID 17:9), read or write (RW 18) and the VMID (23:20; 1-7 a gfx or CS job's, 8-15 a KFD queue's).
struct GpuvmFault {
	uint64_t addr   = 0;
	uint32_t status = 0;
	uint32_t vmhub  = 0;
};
constexpr uint32_t FaultVmid(uint32_t status) { return (status >> 20u) & 0xfu; }
constexpr uint32_t FaultCid(uint32_t status) { return (status >> 9u) & 0x1ffu; }
constexpr bool     FaultWrite(uint32_t status) { return ((status >> 18u) & 1u) != 0; }

struct WatchConfig {
	int64_t t_gfx_ms  = 2000;   // amdgpu's gfx timeout (ParseGfxLockupTimeoutMs); < 0: none
	double  gfx_ms    = 600.0;  // T1: no gfx progress for this long
	double  stream_ms = 3000.0; // T1s: the CP parked on a streamed DCB's next chunk for this long
	double  margin_ms = 1000.0; // the stop must be done this long before amdgpu's timer fires
	double  poll_ms   = 20.0;   // from one look to the next
	// The CP parked that long, or its job this old while it is parked (0: no such limit): the watchdog ends the chain and the
	// title goes on. false (KYTY_NATIVE_GPU_WATCH_STREAM_END=0): T1s ends the title.
	bool   stream_end = false;
	double chain_ms   = 0.0;
	double grace_ms   = 250.0; // for the CP to leave a chain just ended
	// Time in which the watchdog itself did not run is not counted as a stall (it is with KYTY_NATIVE_GPU_WATCH_STANDSTILL=0): the title,
	// whose threads may owe the GPU what it waits for, did not run then either. Only that is asked, not the kernel's count of
	// waiting for memory: a GPU that hangs stops most of the title's threads, and then one that swaps is enough to raise it.
	bool   standstill = false;
	// What is not counted must not take a hang past amdgpu's timer where that resets the GPU (amdgpu.gpu_recovery other than 0, or
	// not known): the BC-250 does not come back from it. So from the last moment at which a stop still has its time, all of the
	// stall counts (LatestMs), as without the switch. With 0 the timer resets nothing, and what comes late is only late.
	bool   recovery = true;

	// T1's default: 30% of amdgpu's timeout, between 0.5 and 1.5 s. The audit (PR-9) saw gfx waits up to 54 ms and
	// jobs up to 69 ms, so 1.5 s is a 20x margin; 1.5 s also leaves the stop 2.5 s of a 5 s timeout.
	static double DefaultGfxMs(int64_t t_gfx_ms) {
		return t_gfx_ms < 0 ? 1500.0 : std::clamp(0.3 * static_cast<double>(t_gfx_ms), 500.0, 1500.0);
	}
	// A streamed DCB's head job may not live longer than this (KYTY_NATIVE_GPU_STREAM_MAX_MS): amdgpu times the CS,
	// not the progress inside it. 2 s under the timeout, half of a short one; 0 (no bound) without a timeout.
	static double DefaultStreamMaxMs(int64_t t_gfx_ms) {
		if (t_gfx_ms < 0) {
			return 0.0;
		}
		return t_gfx_ms > 4000 ? static_cast<double>(t_gfx_ms - 2000) : 0.5 * static_cast<double>(t_gfx_ms);
	}
};

// One poll of the watchdog. Times in ms on one clock.
struct WatchSample {
	double                  now_ms        = 0.0;
	double                  planned_ms    = 0.0;   // when this poll was to be (0: not known, then none is late)
	bool                    gfx_pending   = false; // a gfx job of ours has not signalled
	double                  gfx_start_ms  = 0.0;   // the oldest one's start estimate (submit, or the one before it signalling)
	std::array<uint32_t, 3> progress {};           // the gfx rings' tracker words and the stream's chunk counter
	bool                    stream_parked = false; // the CP waits for a chunk of an open stream that is not published yet
	bool                    stream_last   = false; // it is in the last chunk published, or not told apart from that: it may hang there, or wait for the CPU
	bool                    fault_valid   = false; // AMDGPU_INFO_GPUVM_FAULT answered
	GpuvmFault              fault;
	bool                    reset = false; // our fence came back with an error, or the context is guilty / lost VRAM
};

enum class WatchTrigger {
	None,
	StreamParkLog, // the CP waits for a chunk the worker owes, or stands in the last one, for T1: logged once
	StandstillLog, // the limit is over by the clock, and not without the time in which nobody watched, which is more than one look's: logged once
	StreamEnd,     // ... for too long: the chain is to be ended, the worker starts a new one
	GfxStall,      // T1
	StreamStall,   // T1s
	VmFault,       // T2
	Reset,         // T4: amdgpu has reset our job already
};

inline const char* WatchTriggerName(WatchTrigger t) {
	switch (t) {
		case WatchTrigger::StreamParkLog: return "stream park";
		case WatchTrigger::StandstillLog: return "standstill";
		case WatchTrigger::StreamEnd: return "stream end";
		case WatchTrigger::GfxStall: return "gfx stall";
		case WatchTrigger::StreamStall: return "stream stall";
		case WatchTrigger::VmFault: return "GPU page fault";
		case WatchTrigger::Reset: return "amdgpu reset";
		default: return "none";
	}
}

// StandstillLog's line. It is neither the find of a hang nor a word on how the title fares: the GPU may hang all the same, and what
// tells how a run ended (tools/, run-ending) looks for the name of that trigger.
inline std::string StandstillLine(double missed_ms, uint64_t so_far, const char* detail) {
	char line[640];
	std::snprintf(line, sizeof(line), "native watch: Kyty itself did not run for %.0f ms while the GPU was waited for; they are not counted (%llu so far; %s)\n", missed_ms,
	              static_cast<unsigned long long>(so_far), detail);
	return line;
}

class WatchDecider {
public:
	explicit WatchDecider(const WatchConfig& c): m_c(c) {}

	WatchTrigger Feed(const WatchSample& s) {
		const bool moved = !m_have_progress || s.progress != m_progress;
		if (moved) {
			m_progress      = s.progress;
			m_t_progress    = s.now_ms;
			m_have_progress = true;
			m_logged        = false;
		}
		if (s.reset) {
			return WatchTrigger::Reset;
		}
		// amdgpu keeps the VM's last fault and never clears it: the first answer is the baseline, a change is a new one.
		if (s.fault_valid) {
			const bool fresh = m_have_fault && s.fault.status != 0 && (s.fault.addr != m_fault.addr || s.fault.status != m_fault.status);
			m_fault          = s.fault;
			m_have_fault     = true;
			if (fresh) {
				return WatchTrigger::VmFault;
			}
		}
		if (!s.gfx_pending) {
			m_logged   = false;
			m_counting = false;
			return WatchTrigger::None;
		}
		if (moved || !m_counting || s.gfx_start_ms != m_start) {
			m_start    = s.gfx_start_ms;
			m_counting = true;
			m_ended    = false;
			m_told     = false;
			m_missed   = 0.0;
			m_from     = std::max(m_t_progress, s.gfx_start_ms);
		}
		// Stuck: the oldest job has been the oldest that long, and no progress word moved that long, while this thread watched.
		const double whole = std::max(0.0, s.now_ms - m_from);
		if (m_c.standstill && s.planned_ms > 0.0) {
			m_missed = std::min(whole, m_missed + std::max(0.0, s.now_ms - s.planned_ms));
		}
		const double watched = whole - m_missed;
		const double stalled = m_c.recovery && s.now_ms >= LatestMs() ? whole : watched;
		if (s.stream_parked && m_c.stream_end) {
			// The worker is late, not the GPU. The chain ends before amdgpu's timer for its job does, whatever held the worker
			// up; asked again if the chain is still there.
			const bool due = stalled >= m_c.stream_ms || (m_c.chain_ms > 0.0 && s.now_ms - s.gfx_start_ms >= m_c.chain_ms);
			if (due && (!m_ended || watched - m_ended_at >= m_c.grace_ms)) {
				m_ended    = true;
				m_ended_at = watched;
				return WatchTrigger::StreamEnd;
			}
		}
		if (s.stream_parked) {
			if (stalled >= m_c.stream_ms && !m_c.stream_end) {
				return WatchTrigger::StreamStall;
			}
			if (TellStandstill(whole, m_c.stream_ms)) {
				return WatchTrigger::StandstillLog;
			}
			return LogOnce(stalled);
		}
		if (m_ended) {
			// The CP was given the end of its chain and takes it at once, unless it hangs in what lies before.
			return stalled >= m_c.gfx_ms && watched - m_ended_at >= m_c.grace_ms ? WatchTrigger::StreamStall : WatchTrigger::None;
		}
		// In the last chunk it may hang, or stand at a wait of the title's for what the CPU gives it. Which of the two is not
		// known, so it has as long as a parked one.
		const double limit = s.stream_last ? std::max(m_c.gfx_ms, m_c.stream_ms) : m_c.gfx_ms;
		if (stalled >= limit) {
			return WatchTrigger::GfxStall;
		}
		if (TellStandstill(whole, limit)) {
			return WatchTrigger::StandstillLog;
		}
		return s.stream_last ? LogOnce(stalled) : WatchTrigger::None;
	}

	// When amdgpu's timer fires for the oldest job at the latest, less the margin: it may run from the job's start
	// (whether gamescope's later submissions re-arm it is not known), so that is assumed. Infinite without a timeout.
	[[nodiscard]] double DeadlineMs() const {
		if (m_c.t_gfx_ms < 0) {
			return std::numeric_limits<double>::infinity();
		}
		return m_start + static_cast<double>(m_c.t_gfx_ms) - m_c.margin_ms;
	}
	// When a stop that begins now has to be done: by then, or, where that leaves no time for the wave kill (what was found so
	// late: a chain or a standstill near the timer's end), 2 s from now, as after a reset. With amdgpu.gpu_recovery=0 the
	// timer resets nothing (amdgpu_job_timedout, Linux 7.3.9: no soft recovery, no reset of the ring or the block): it notes the
	// GPU's state, sets an error on the job's fence without signalling it, and stops the ring's timer. So waves that nobody kills
	// keep the ring for good, and no later job there is timed. A timeout of 4 s or less never had the time: there only a stop
	// that begins too late gets it.
	[[nodiscard]] double StopByMs(double now) const {
		const double by = DeadlineMs();
		return m_c.t_gfx_ms < 0 || by - now <= LeastMs() ? now + 2000.0 : by;
	}
	// The last moment at which a stop that begins is done by DeadlineMs. Infinite without a timeout.
	[[nodiscard]] double LatestMs() const { return DeadlineMs() - LeastMs(); }
	[[nodiscard]] double LastProgressMs() const { return m_t_progress; }
	[[nodiscard]] double StartMs() const { return m_start; }
	[[nodiscard]] double MissedMs() const { return m_counting ? m_missed : 0.0; } // of the present stall, not watched and not counted
	[[nodiscard]] const GpuvmFault& Fault() const { return m_fault; }
	[[nodiscard]] const WatchConfig& Config() const { return m_c; }

private:
	static constexpr double kKillMs = 1000.0; // L1's time (KYTY_NATIVE_GPU_WATCH_L1_MS), and what Shadow::StopAndExit wants left for L2

	[[nodiscard]] double LeastMs() const { return m_c.t_gfx_ms > 4000 ? kKillMs : 0.0; }
	// (Every look is a little late. That alone, summed up, is no standstill.)
	bool TellStandstill(double whole, double limit) {
		if (whole < limit || m_missed <= m_c.poll_ms || m_told) {
			return false;
		}
		m_told = true;
		return true;
	}
	WatchTrigger LogOnce(double stalled) {
		if (stalled < m_c.gfx_ms || m_logged) {
			return WatchTrigger::None;
		}
		m_logged = true;
		return WatchTrigger::StreamParkLog;
	}

	WatchConfig             m_c;
	double                  m_from     = 0.0;   // the stall began here
	double                  m_missed   = 0.0;   // of it, not watched
	bool                    m_counting = false;
	bool                    m_told     = false; // StandstillLog was given for this stall
	bool                    m_ended    = false; // StreamEnd was
	double                  m_ended_at = 0.0;   // so far into it, watched
	double                  m_start    = 0.0;
	std::array<uint32_t, 3> m_progress {};
	double                  m_t_progress    = 0.0;
	bool                    m_have_progress = false;
	bool                    m_logged        = false;
	GpuvmFault              m_fault;
	bool                    m_have_fault = false;
};

// The gfx VMID a reservation got, from the IH LUT masks (bit n: VMID n serves our PASID) read before and after the
// priming job: the one new bit, or with none new (the reserved VMID served us already) the only bit. 0 when that is
// not one gfx VMID (1-7): stale entries of VMIDs this VM held before leave it unclear.
inline uint32_t ReservedGfxVmid(uint32_t before, uint32_t after) {
	after &= 0xfeu;
	uint32_t pick = after & ~before;
	if (pick == 0) {
		pick = after;
	}
	if (pick == 0 || (pick & (pick - 1u)) != 0) {
		return 0;
	}
	uint32_t vmid = 1;
	while ((pick & (1u << vmid)) == 0) {
		vmid++;
	}
	return vmid;
}

} // namespace Libs::Graphics::NativeGpu

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVEWATCH_H_
