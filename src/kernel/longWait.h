#ifndef KERNEL_LONGWAIT_H_
#define KERNEL_LONGWAIT_H_

#include <pthread.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>

#include <sys/syscall.h>
#include <unistd.h>

namespace Libs::LibKernel {

// The W watch's switch, shared with nativeWwatch.cpp: KYTY_NATIVE_GPU_WWATCH exactly "1", and neither KYTY_CMD_TRAP nor
// KYTY_CMD_PROBE (they use the same debug registers).
inline bool WwatchEnvOn() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_NATIVE_GPU_WWATCH");
		return v != nullptr && v[0] == '1' && v[1] == '\0' && std::getenv("KYTY_CMD_TRAP") == nullptr &&
		       std::getenv("KYTY_CMD_PROBE") == nullptr;
	}();
	return on;
}

// With the W watch on (its stall flush reads it): each thread's current guest wait (kind, object, guest caller, since
// when), in a bounded table another thread can read while the waiter is blocked; a deadlocked wait never reaches
// LongWait's end-of-wait log. 1024 slots of 64 bytes, taken by a thread at its first wait and given back when it exits;
// a thread that finds the table full is counted and not recorded. Waits nest (a condition wait's re-lock is its own
// mutex_lock wait; the end restores the outer one). Off: nothing (LongWait looks at one flag for both).
struct WaitStateValue {
	const char* kind   = nullptr;
	const void* object = nullptr;
	const void* caller = nullptr;
	uint64_t    detail = 0;
	double      t0     = 0.0; // CLOCK_MONOTONIC seconds (coarse unless KYTY_LONG_WAITS is set)
};

struct WaitStateEntry {
	uint32_t       tid = 0;
	WaitStateValue v;
};

class WaitState {
public:
	static bool On() { return WwatchEnvOn(); }
	// Sets this thread's current wait and returns the previous one. Only the owning thread writes its slot, so plain
	// stores around a release fence make the sequence (odd while written).
	static WaitStateValue Set(const WaitStateValue& v) {
		Slot* s = Mine();
		if (s == nullptr) {
			return {};
		}
		WaitStateValue prev = s->v;
		const uint32_t q    = s->seq.load(std::memory_order_relaxed);
		s->seq.store(q + 1, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		s->v = v;
		s->seq.store(q + 2, std::memory_order_release);
		return prev;
	}
	// The threads in a wait now (copied with a sequence check; a slot written, released or taken over meanwhile is
	// skipped). Returns the number written to `out`; `full` gets the number of threads that found the table full.
	static size_t Snapshot(WaitStateEntry* out, size_t max, uint64_t* full) {
		size_t n = 0;
		for (Slot& s: Table()) {
			if (n >= max) {
				break;
			}
			const uint32_t a = s.seq.load(std::memory_order_acquire);
			if ((a & 1u) != 0) {
				continue;
			}
			const uint32_t tid = s.tid.load(std::memory_order_acquire);
			if (tid == 0) {
				continue;
			}
			WaitStateValue v = s.v;
			std::atomic_thread_fence(std::memory_order_acquire);
			if (s.seq.load(std::memory_order_relaxed) != a || s.tid.load(std::memory_order_relaxed) != tid || v.kind == nullptr) {
				continue;
			}
			out[n].tid = tid;
			out[n].v   = v;
			n++;
		}
		if (full != nullptr) {
			*full = Full().load(std::memory_order_relaxed);
		}
		return n;
	}
	static double Now() {
		struct timespec ts {};
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
	}
	// For the table's t0: a few ms of resolution is enough for a stall dump, and it costs less on every wait.
	static double NowCoarse() {
		struct timespec ts {};
		clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
		return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
	}

private:
	struct alignas(64) Slot {
		std::atomic<uint32_t> tid {0};
		std::atomic<uint32_t> seq {0};
		WaitStateValue        v;
	};
	struct Holder {
		Slot* slot  = nullptr;
		bool  tried = false;
		~Holder() {
			if (slot != nullptr) {
				// Released inside the sequence: a reader that saw the old tid sees seq move.
				const uint32_t q = slot->seq.load(std::memory_order_relaxed);
				slot->seq.store(q + 1, std::memory_order_relaxed);
				std::atomic_thread_fence(std::memory_order_release);
				slot->v = {};
				slot->seq.store(q + 2, std::memory_order_release);
				// Freed only after the sequence is closed: the next owner's Set starts from an even number.
				slot->tid.store(0, std::memory_order_release);
				slot = nullptr;
			}
		}
	};
	static constexpr size_t kSlots = 1024;
	static Slot (&Table())[kSlots] {
		static Slot table[kSlots];
		return table;
	}
	static std::atomic<uint64_t>& Full() {
		static std::atomic<uint64_t> full {0};
		return full;
	}
	static Slot* Mine() {
		thread_local Holder holder;
		if (holder.slot == nullptr && !holder.tried) {
			holder.tried   = true;
			const auto tid = static_cast<uint32_t>(::syscall(SYS_gettid));
			for (Slot& s: Table()) {
				uint32_t expected = 0;
				if (s.tid.compare_exchange_strong(expected, tid, std::memory_order_acq_rel)) {
					holder.slot = &s;
					break;
				}
			}
			if (holder.slot == nullptr) {
				Full().fetch_add(1, std::memory_order_relaxed);
			}
		}
		return holder.slot;
	}
};

// For a "mutex_lock" wait's object (the guest's pthread mutex variable): the owner (its host thread id, 0: none; its
// pool entry; whether that entry says the thread exited or is exiting), the lock count and the number of waiters (up to
// 64). Reads through process_vm_readv, so a bad pointer is an error, not a fault; the fields are read without the
// mutex's lock (a stuck state does not change). False if the variable does not hold a readable mutex. pthread.cpp.
struct WaitStateMutex {
	uint64_t    owner_tid     = 0;
	const void* owner         = nullptr;
	uint32_t    count         = 0;
	uint32_t    waiters       = 0;
	bool        owner_free    = false;
	bool        owner_exiting = false;
};
bool WaitStateMutexOwner(const void* guest_mutex, WaitStateMutex* out);
// KYTY_LONG_WAITS=<ms>: every guest wait (event queue, condition variable, mutex, semaphore, event
// flag, sync-on-address, sleep) that blocks at least that long goes to stderr with its CLOCK_MONOTONIC
// span (the native flip trace's time base), the thread, the waited object and the guest caller, to
// line a stall up with the frames it delays. Off (no clock read) when unset.
// KYTY_LONG_WAITS_TRACE=<hex address>[,...]: every wait on those objects is logged whatever its length,
// and so is every signal to them (NoteSignal), to see who wakes a waiter and when.
// KYTY_LONG_WAITS_THREAD=<name>[,<name>...]: those threads' waits are logged from 0.5 ms on (at most 8 names).
// A logged wait on an object that was signaled while it waited names the last signaler.
class LongWait {
public:
	using Describe = int (*)(const void* arg, char* text, size_t size);

	// Every lock and wait of the title comes through here. With both switches off that is one load and one compare: the
	// fields stay unset, and nothing reads them.
	[[gnu::always_inline]] LongWait(const char* kind, const void* object, const void* caller, uint64_t detail = 0) {
		if (Off()) [[likely]] {
			m_on = false;
		} else {
			Begin(kind, object, caller, detail);
		}
	}
	[[gnu::always_inline]] ~LongWait() {
		if (m_on) [[unlikely]] {
			End();
		}
	}
	// The wait table's object once the call has resolved it (PthreadStaticObjects::CreateObject returns the same variable
	// today; kept so the table follows the object the lock actually uses).
	void SetWaitObject(const void* object) {
		if (m_on && m_ws) [[unlikely]] {
			(void)WaitState::Set({m_kind, object, m_caller, m_detail, m_ws_t0});
		}
	}
	LongWait(const LongWait&)            = delete;
	LongWait& operator=(const LongWait&) = delete;
	// What the wait returned, described when it is logged (an event queue's events).
	void SetDescribe(Describe describe, const void* arg) {
		if (m_on) [[unlikely]] {
			m_describe = describe;
			m_arg      = arg;
		}
	}
	// A signal, broadcast, unlock or trigger on a traced object.
	[[gnu::always_inline]] static void NoteSignal(const char* kind, const void* object, const void* caller, uint64_t detail = 0) {
		if (!Off()) [[unlikely]] {
			Note(kind, object, caller, detail);
		}
	}

private:
	enum : uint8_t { kUnread, kOff, kOn };
	static inline constinit std::atomic<uint8_t> s_state {kUnread}; // whether KYTY_LONG_WAITS or the W watch is on, read at the first wait
	static bool Off() { return s_state.load(std::memory_order_relaxed) == kOff; }
	static bool Read() {
		const bool on = Threshold() > 0.0 || WaitState::On();
		s_state.store(on ? kOn : kOff, std::memory_order_relaxed);
		return on;
	}
	[[gnu::noinline, gnu::cold]] void Begin(const char* kind, const void* object, const void* caller, uint64_t detail) {
		m_on = Read();
		if (!m_on) {
			return;
		}
		m_kind     = kind;
		m_object   = object;
		m_caller   = caller;
		m_detail   = detail;
		m_t0       = Threshold() > 0.0 ? Now() : 0.0;
		m_describe = nullptr;
		m_arg      = nullptr;
		m_ws       = WaitState::On();
		if (m_ws) {
			m_ws_t0 = m_t0 != 0.0 ? m_t0 : WaitState::NowCoarse();
			std::construct_at(&m_ws_prev, WaitState::Set({kind, object, caller, detail, m_ws_t0}));
		}
	}
	[[gnu::noinline, gnu::cold]] static void Note(const char* kind, const void* object, const void* caller, uint64_t detail) {
		if (Threshold() <= 0.0) {
			return;
		}
		Signal&     slot = Slot(object);
		const char* self = ThreadName();
		slot.time.store(0.0, std::memory_order_relaxed);
		slot.object = object;
		slot.caller = caller;
		std::memcpy(slot.thread, self, sizeof(slot.thread));
		slot.time.store(Now(), std::memory_order_release);
		if (!Traced(object)) {
			return;
		}
		char name[32] = "?";
		pthread_getname_np(pthread_self(), name, sizeof(name));
		std::fprintf(stderr, "wait signal: %s %.4f thread %s object %p caller %p detail 0x%llx\n", kind, Now(), name, object, caller,
		             static_cast<unsigned long long>(detail));
	}

	[[gnu::noinline, gnu::cold]] void End() {
		if (m_ws) {
			(void)WaitState::Set(m_ws_prev);
		}
		if (m_t0 == 0.0) {
			return;
		}
		const double t1 = Now();
		char         name[32] = "?";
		pthread_getname_np(pthread_self(), name, sizeof(name));
		if (t1 - m_t0 < Threshold() && !Traced(m_object) && !(t1 - m_t0 >= 0.0005 && WatchedThread(name))) {
			return;
		}
		char what[200] = "";
		if (m_describe != nullptr) {
			m_describe(m_arg, what, sizeof(what));
		} else if (const Signal& slot = Slot(m_object); slot.object == m_object) {
			const double t = slot.time.load(std::memory_order_acquire);
			if (t >= m_t0 && t <= t1) {
				std::snprintf(what, sizeof(what), "signaled by %s caller %p at %.4f", slot.thread, slot.caller, t);
			}
		}
		std::fprintf(stderr, "long wait: %s %.1f ms %.4f-%.4f thread %s object %p caller %p detail 0x%llx%s%s\n", m_kind,
		             (t1 - m_t0) * 1e3, m_t0, t1, name, m_object, m_caller, static_cast<unsigned long long>(m_detail),
		             what[0] != '\0' ? " " : "", what);
	}

	struct Signal {
		std::atomic<double> time {0.0};
		const void*         object = nullptr;
		const void*         caller = nullptr;
		char                thread[32] {};
	};
	// The calling thread's name, read again once a second (guest threads are named after they start).
	static const char* ThreadName() {
		thread_local char   name[32] = "?";
		thread_local double read_at  = -1.0;
		if (const double now = Now(); now - read_at > 1.0) {
			pthread_getname_np(pthread_self(), name, sizeof(name));
			read_at = now;
		}
		return name;
	}
	static Signal& Slot(const void* object) {
		static Signal table[4096];
		return table[(reinterpret_cast<uintptr_t>(object) >> 3u) % 4096u];
	}
	static bool WatchedThread(const char* name) {
		static const auto watched = [] {
			struct List {
				char names[8][32] {};
				int  n = 0;
			} list;
			const char* v = std::getenv("KYTY_LONG_WAITS_THREAD");
			for (const char* p = v; p != nullptr && *p != '\0' && list.n < 8;) {
				const char*  end = std::strchr(p, ',');
				const size_t len = end != nullptr ? static_cast<size_t>(end - p) : std::strlen(p);
				if (len > 0 && len < 32) {
					std::memcpy(list.names[list.n], p, len);
					list.n++;
				}
				p = end != nullptr ? end + 1 : p + len;
			}
			return list;
		}();
		for (int i = 0; i < watched.n; i++) {
			if (std::strcmp(watched.names[i], name) == 0) return true;
		}
		return false;
	}
	static bool Traced(const void* object) {
		static const auto traced = [] {
			struct List {
				uint64_t addr[8] {};
				int      n = 0;
			} list;
			const char* v = std::getenv("KYTY_LONG_WAITS_TRACE");
			while (v != nullptr && *v != '\0' && list.n < 8) {
				char* end = nullptr;
				list.addr[list.n++] = std::strtoull(v, &end, 16);
				v = (end != nullptr && *end == ',') ? end + 1 : nullptr;
			}
			return list;
		}();
		for (int i = 0; i < traced.n; i++) {
			if (traced.addr[i] == reinterpret_cast<uint64_t>(object)) {
				return true;
			}
		}
		return false;
	}
	static double Threshold() {
		static const double threshold = [] {
			const char* v = std::getenv("KYTY_LONG_WAITS");
			return v == nullptr ? 0.0 : std::atof(v) * 1e-3;
		}();
		return threshold;
	}
	static double Now() {
		struct timespec ts {};
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
	}

	bool        m_on; // the fields below are set only when it is
	bool        m_ws;
	const char* m_kind;
	const void* m_object;
	const void* m_caller;
	uint64_t    m_detail;
	double      m_t0;
	Describe    m_describe;
	const void* m_arg;
	double      m_ws_t0;
	union {
		WaitStateValue m_ws_prev;
	};
};

} // namespace Libs::LibKernel

#endif /* KERNEL_LONGWAIT_H_ */
