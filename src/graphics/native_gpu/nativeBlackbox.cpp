#include "graphics/native_gpu/nativeBlackbox.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#if defined(__linux__)
#include <elf.h>
#include <fcntl.h>
#include <filesystem>
#include <link.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// The stall black box, emulator side (switches in nativeBlackbox.h). The emulator gathers no evidence itself: at the
// watchdog's first gfx stall it writes a few facts an outside agent cannot get (the title's modules, the unmet labels,
// the deadline), tells the agent, and holds still for a bounded time while the agent captures the process and the GPU.
//
// Protocol with the agent (both sides; BC250/blackbox-design.md):
//   run directory /dev/shm/kyty-bb (mode 0700, made by whoever comes first);
//   the agent arms a game with an empty armed-<pid> and removes it when the pid is gone;
//   at a gfx stall, only when armed-<pid> exists, the emulator
//     1. makes <dir>/<pid>-<n>-<YYYYmmdd-HHMMSS>/ (n counts this process's events),
//     2. writes manifest.txt there (key=value lines, below),
//     3. writes that directory's path into trigger-<pid> (a temporary name, then rename),
//     4. polls for done-<pid> every 10 ms for at most hold_ms = min(KYTY_BLACKBOX_HOLD_MS (3000), 4000,
//        (gpu_deadline_mono - now) - 3500 ms), not below 0 (no trigger at all when the manifest could not be written);
//        "now" is taken before steps 1-3 and the poll ends at that now + hold_ms (hold_end_mono in the manifest), so the
//        time the writes took comes out of the hold and the poll never runs past gpu_deadline_mono - 3500 ms; the poll
//        is also bounded to hold_ms / 10 + 2 rounds (a failing clock cannot stretch it),
//     5. removes trigger-<pid> and done-<pid>, logs one line and goes on with the stop exactly as without the switch.
//   Manifest keys: version=1, reason, pid, mono and boottime (s.ns), build_id, exe_base (the lowest mapped address of
//   kyty_emulator), exe_bias (its load bias, 0 for a non-PIE build), title_code=<lo>-<hi>, module=<name> <base> <size>
//   per loaded module, label=<addr> <expected> <current> <what> per unmet wait or watched label (current "?" when the
//   CPU could not read it), hang_dump, wwatch, gpu_deadline_mono (the watchdog's deadline: what "deadline in N ms"
//   counts to; "none" without a timeout), amdgpu_timeout_mono (that plus the watchdog's margin), hold_ms, hold_end_mono
//   (CLOCK_MONOTONIC when the emulator stops waiting for done-<pid>; an extra key, the agent may use it). All numbers
//   but pid, hold_ms and version are hex without 0x, times are decimal seconds.
// At the hold only open, write, close, access, mkdir, rename, unlink, clock_gettime and nanosleep (no fork, exec or system).

namespace Libs::Graphics::NativeGpu {

namespace {

constexpr int64_t  kBbHoldDefaultMs  = 3000;
constexpr int64_t  kBbHoldCapMs      = 4000;
constexpr int64_t  kBbDeadlineKeepMs = 3500; // the stop keeps at least this much before the watchdog's deadline
constexpr int64_t  kBbPollMs         = 10;
constexpr uint32_t kBbMaxEvents      = 4;   // per process (the watchdog stops at its first)
constexpr uint32_t kBbKeepDirs       = 20;  // event directories kept across runs (pruned at start)
constexpr uint32_t kBbModules        = 128; // module table; the oldest entry is evicted when full
constexpr uint32_t kBbWatchLabels    = 4;
constexpr char     kBbRunDir[]       = "/dev/shm/kyty-bb";

struct BbConfig {
	bool        on         = false;
	bool        corefilter = false;
	int64_t     hold_ms    = kBbHoldDefaultMs;
	std::string dir;
};

bool EnvOne(const char* name) {
	const char* v = std::getenv(name);
	return v != nullptr && v[0] == '1' && v[1] == '\0';
}

// Every switch, read once.
const BbConfig& Cfg() {
	static const BbConfig c = [] {
		BbConfig r;
		r.on         = EnvOne("KYTY_BLACKBOX");
		r.corefilter = EnvOne("KYTY_BLACKBOX_COREFILTER");
		if (!r.on) {
			return r;
		}
		if (const char* h = std::getenv("KYTY_BLACKBOX_HOLD_MS"); h != nullptr && h[0] != '\0') {
			r.hold_ms = std::clamp<int64_t>(std::strtoll(h, nullptr, 10), 0, kBbHoldCapMs);
		}
		if (const char* d = std::getenv("KYTY_BLACKBOX_DIR"); d != nullptr && d[0] != '\0') {
			r.dir = d;
		} else {
			const char* xdg  = std::getenv("XDG_DATA_HOME");
			const char* home = std::getenv("HOME");
			r.dir = (xdg != nullptr && xdg[0] != '\0' ? std::string(xdg) : std::string(home != nullptr ? home : ".") + "/.local/share") +
			        "/KytyPS5-Native/logs/blackbox";
		}
		while (r.dir.size() > 1 && r.dir.back() == '/') {
			r.dir.pop_back();
		}
		return r;
	}();
	return c;
}

#if defined(__linux__)

struct BbModule {
	char     name[64] {};
	uint64_t base = 0;
	uint64_t size = 0;
	uint64_t seq  = 0; // 0: free
};

std::mutex g_bb_mod_mutex;
BbModule   g_bb_mods[kBbModules];
uint64_t   g_bb_mod_seq     = 0;
uint64_t   g_bb_mod_evicted = 0;

char     g_bb_build_id[2 * 64 + 1] = "unknown";
uint64_t g_bb_exe_base             = 0;
uint64_t g_bb_exe_bias             = 0;

double Mono() {
	struct timespec ts {};
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

// mkdir -p, mode `mode` for what it makes.
void BbMkdirs(const char* path, mode_t mode) {
	char p[1024];
	std::snprintf(p, sizeof(p), "%s", path);
	for (char* s = p + 1; *s != '\0'; s++) {
		if (*s == '/') {
			*s = '\0';
			(void)::mkdir(p, mode);
			*s = '/';
		}
	}
	(void)::mkdir(p, mode);
}

bool BbWriteAll(int fd, const char* buf, size_t len) {
	while (len > 0) {
		const ssize_t w = ::write(fd, buf, len);
		if (w < 0 && errno == EINTR) {
			continue;
		}
		if (w <= 0) {
			return false;
		}
		buf += w;
		len -= static_cast<size_t>(w);
	}
	return true;
}

bool BbWriteFile(const char* path, const char* buf, size_t len) {
	const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) {
		return false;
	}
	const bool ok = BbWriteAll(fd, buf, len);
	return ::close(fd) == 0 && ok;
}

// Existence only: the agent runs as root, and its files need not be readable by the title.
bool BbExists(const char* path) {
	return ::access(path, F_OK) == 0;
}

void BbSleepMs(int64_t ms) {
	if (ms <= 0) {
		return;
	}
	struct timespec ts = {static_cast<time_t>(ms / 1000), static_cast<long>((ms % 1000) * 1000000)};
	while (::nanosleep(&ts, &ts) != 0 && errno == EINTR) {
	}
}

// The manifest, built in a fixed buffer (no allocation at the hold). Truncated lines are dropped whole.
struct BbBuf {
	char   data[64 * 1024];
	size_t len       = 0;
	bool   truncated = false;

	__attribute__((format(printf, 2, 3))) void Add(const char* fmt, ...) {
		if (truncated) {
			return;
		}
		va_list ap;
		va_start(ap, fmt);
		const int n = std::vsnprintf(data + len, sizeof(data) - len, fmt, ap);
		va_end(ap);
		if (n < 0 || static_cast<size_t>(n) >= sizeof(data) - len) {
			data[len] = '\0';
			truncated = true;
			return;
		}
		len += static_cast<size_t>(n);
	}
};

BbBuf g_bb_buf; // only the watch thread, once per event

void BbHex(const uint8_t* p, uint32_t n, char* out, size_t out_size) {
	static const char kHex[] = "0123456789abcdef";
	size_t o = 0;
	for (uint32_t i = 0; i < n && o + 2 < out_size; i++) {
		out[o++] = kHex[p[i] >> 4u];
		out[o++] = kHex[p[i] & 0xfu];
	}
	out[o] = '\0';
}

// NT_GNU_BUILD_ID in [p, end), notes aligned to `align` (4 or 8). True when found.
bool BbFindBuildId(const uint8_t* p, const uint8_t* end, uint64_t align) {
	const uint64_t a = align == 8 ? 8 : 4;
	while (p + sizeof(ElfW(Nhdr)) <= end) {
		const auto*    n    = reinterpret_cast<const ElfW(Nhdr)*>(p);
		const uint8_t* name = p + sizeof(ElfW(Nhdr));
		const uint8_t* desc = name + ((n->n_namesz + a - 1) & ~(a - 1));
		const uint8_t* next = desc + ((n->n_descsz + a - 1) & ~(a - 1));
		if (next > end || desc + n->n_descsz > end) {
			return false;
		}
		if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && std::memcmp(name, "GNU", 4) == 0 && n->n_descsz > 0 && n->n_descsz <= 64) {
			BbHex(desc, n->n_descsz, g_bb_build_id, sizeof(g_bb_build_id));
			return true;
		}
		p = next;
	}
	return false;
}

// The main program is the first object dl_iterate_phdr reports: its load bias, its lowest PT_LOAD and its build id
// from the PT_NOTE segments as mapped.
int BbPhdr(struct dl_phdr_info* info, size_t /*size*/, void* found) {
	g_bb_exe_bias = info->dlpi_addr;
	uint64_t lo   = UINT64_MAX;
	for (int i = 0; i < info->dlpi_phnum; i++) {
		const ElfW(Phdr)& ph = info->dlpi_phdr[i];
		if (ph.p_type == PT_LOAD) {
			lo = std::min<uint64_t>(lo, ph.p_vaddr & ~0xfffull);
		}
		if (ph.p_type == PT_NOTE && !*static_cast<bool*>(found)) {
			const auto* p = reinterpret_cast<const uint8_t*>(info->dlpi_addr + ph.p_vaddr);
			*static_cast<bool*>(found) = BbFindBuildId(p, p + ph.p_memsz, ph.p_align);
		}
	}
	if (lo != UINT64_MAX) {
		g_bb_exe_base = info->dlpi_addr + lo;
	}
	return 1;
}

// The same from the file, when the notes are not mapped.
bool BbBuildIdFromExe() {
	const int fd = ::open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	bool       found = false;
	ElfW(Ehdr) eh {};
	if (::pread(fd, &eh, sizeof(eh), 0) == static_cast<ssize_t>(sizeof(eh)) && std::memcmp(eh.e_ident, ELFMAG, SELFMAG) == 0 &&
	    eh.e_phentsize == sizeof(ElfW(Phdr)) && eh.e_phnum < 256) {
		for (uint32_t i = 0; i < eh.e_phnum && !found; i++) {
			ElfW(Phdr) ph {};
			if (::pread(fd, &ph, sizeof(ph), static_cast<off_t>(eh.e_phoff + i * sizeof(ph))) != static_cast<ssize_t>(sizeof(ph)) ||
			    ph.p_type != PT_NOTE || ph.p_filesz == 0 || ph.p_filesz > 64 * 1024) {
				continue;
			}
			std::vector<uint8_t> notes(ph.p_filesz);
			if (::pread(fd, notes.data(), notes.size(), static_cast<off_t>(ph.p_offset)) == static_cast<ssize_t>(notes.size())) {
				found = BbFindBuildId(notes.data(), notes.data() + notes.size(), ph.p_align);
			}
		}
	}
	::close(fd);
	return found;
}

// Event directories are <pid>-<n>-<YYYYmmdd-HHMMSS>: the newest kBbKeepDirs (by that stamp) are kept.
void BbPrune(const std::string& dir) {
	std::error_code                                  ec;
	std::vector<std::pair<std::string, std::string>> dirs; // (stamp, name)
	// increment(ec), not ++: no exceptions in this build, so an error must not throw.
	for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		const std::string name = it->path().filename().string();
		std::error_code   dec;
		if (name.size() < 20 || name[0] < '0' || name[0] > '9' || !it->is_directory(dec)) {
			continue;
		}
		const std::string stamp = name.substr(name.size() - 15);
		if (stamp[8] != '-' || std::count(name.begin(), name.end(), '-') < 3) {
			continue;
		}
		dirs.emplace_back(stamp, name);
	}
	if (dirs.size() <= kBbKeepDirs) {
		return;
	}
	std::sort(dirs.begin(), dirs.end());
	const size_t drop = dirs.size() - kBbKeepDirs;
	size_t       removed = 0;
	for (size_t i = 0; i < drop; i++) {
		if (std::filesystem::remove_all(dir + "/" + dirs[i].second, ec) != static_cast<std::uintmax_t>(-1) && !ec) {
			removed++;
		}
	}
	std::fprintf(stderr, "black box: %zu old event directories removed from %s (%zu could not be), the newest %u kept\n", removed,
	             dir.c_str(), drop - removed, kBbKeepDirs);
}

void BbTimeLine(BbBuf& b, const char* key, clockid_t clock) {
	struct timespec ts {};
	clock_gettime(clock, &ts);
	b.Add("%s=%lld.%09ld\n", key, static_cast<long long>(ts.tv_sec), ts.tv_nsec);
}

void BbSecLine(BbBuf& b, const char* key, double s) {
	if (!std::isfinite(s)) {
		b.Add("%s=none\n", key);
		return;
	}
	const double sec = std::floor(s);
	long         ns  = std::lround((s - sec) * 1e9);
	long long    si  = static_cast<long long>(sec);
	if (ns >= 1000000000L) {
		si++;
		ns -= 1000000000L;
	}
	b.Add("%s=%lld.%09ld\n", key, si, ns);
}

bool BbWriteManifest(const char* ev, const char* reason, int pid, double gpu_deadline_mono, double margin_ms, const char* hang_dump,
                     const BlackboxLabel* labels, uint32_t label_count, int64_t hold_ms, double hold_end_mono) {
	BbBuf& b = g_bb_buf;
	b.len       = 0;
	b.truncated = false;
	b.data[0]   = '\0';
	b.Add("version=1\nreason=%s\npid=%d\n", reason, pid);
	BbTimeLine(b, "mono", CLOCK_MONOTONIC);
	BbTimeLine(b, "boottime", CLOCK_BOOTTIME);
	b.Add("build_id=%s\nexe_base=%llx\nexe_bias=%llx\n", g_bb_build_id, static_cast<unsigned long long>(g_bb_exe_base),
	      static_cast<unsigned long long>(g_bb_exe_bias));
	uint64_t lo = 0, hi = 0;
	WwatchCode(&lo, &hi);
	b.Add("title_code=%llx-%llx\n", static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi));
	// Modules, by base. The loader holds the table's lock only to copy one entry: 20 ms is plenty.
	{
		std::unique_lock<std::mutex> lock(g_bb_mod_mutex, std::defer_lock);
		for (int i = 0; i < 20 && !lock.try_lock(); i++) {
			BbSleepMs(1);
		}
		if (lock.owns_lock()) {
			BbModule mods[kBbModules];
			uint32_t n = 0;
			for (const BbModule& m: g_bb_mods) {
				if (m.seq != 0) {
					mods[n++] = m;
				}
			}
			std::sort(mods, mods + n, [](const BbModule& x, const BbModule& y) { return x.base < y.base; });
			for (uint32_t i = 0; i < n; i++) {
				b.Add("module=%s %llx %llx\n", mods[i].name, static_cast<unsigned long long>(mods[i].base),
				      static_cast<unsigned long long>(mods[i].size));
			}
			if (g_bb_mod_evicted != 0) {
				b.Add("modules_evicted=%llu\n", static_cast<unsigned long long>(g_bb_mod_evicted));
			}
		} else {
			b.Add("modules_evicted=table busy\n");
		}
	}
	// The W watch's labels: W is set to 1 by the writer the watch looks for.
	uint64_t w[kBbWatchLabels]     = {};
	uint32_t w_now[kBbWatchLabels] = {};
	bool     w_ok[kBbWatchLabels]  = {};
	const uint32_t nw              = WwatchSetWatches(w, w_now, w_ok, kBbWatchLabels);
	for (uint32_t i = 0; i < nw; i++) {
		char cur[16] = "?";
		if (w_ok[i]) {
			std::snprintf(cur, sizeof(cur), "%x", w_now[i]);
		}
		b.Add("label=%llx 1 %s W watch (X = W - 0x20)\n", static_cast<unsigned long long>(w[i]), cur);
	}
	for (uint32_t i = 0; i < label_count; i++) {
		char cur[16] = "?";
		if (labels[i].read_ok) {
			std::snprintf(cur, sizeof(cur), "%x", labels[i].current);
		}
		b.Add("label=%llx %x %s %s\n", static_cast<unsigned long long>(labels[i].addr), labels[i].expected, cur, labels[i].what);
	}
	char ww[512] = "";
	(void)WwatchFilePath(ww, sizeof(ww));
	b.Add("hang_dump=%s\nwwatch=%s\n", hang_dump != nullptr ? hang_dump : "", ww);
	BbSecLine(b, "gpu_deadline_mono", gpu_deadline_mono);
	BbSecLine(b, "amdgpu_timeout_mono", gpu_deadline_mono + margin_ms * 1e-3);
	BbSecLine(b, "hold_end_mono", hold_end_mono);
	b.Add("hold_ms=%lld\n", static_cast<long long>(hold_ms));
	if (b.truncated) {
		// The hold lines must be there: drop what did not fit and end with them.
		b.truncated = false;
		b.Add("truncated=1\n");
		BbSecLine(b, "hold_end_mono", hold_end_mono);
		b.Add("hold_ms=%lld\n", static_cast<long long>(hold_ms));
		if (b.truncated) {
			return false;
		}
	}
	char path[1200];
	std::snprintf(path, sizeof(path), "%s/manifest.txt", ev);
	return BbWriteFile(path, b.data, b.len);
}

#endif // __linux__

} // namespace

bool BlackboxOn() {
	return Cfg().on;
}

bool BlackboxArmed() {
#if defined(__linux__)
	if (!Cfg().on) {
		return false;
	}
	char armed[128];
	std::snprintf(armed, sizeof(armed), "%s/armed-%d", kBbRunDir, static_cast<int>(::getpid()));
	return BbExists(armed);
#else
	return false;
#endif
}

void BlackboxStartup(bool watch_hook) {
#if defined(__linux__)
	static std::once_flag once;
	std::call_once(once, [watch_hook] {
		const BbConfig& c = Cfg();
		if (c.corefilter) {
			const int  fd = ::open("/proc/self/coredump_filter", O_WRONLY | O_CLOEXEC);
			const bool ok = fd >= 0 && BbWriteAll(fd, "0x31", 4);
			const int  e  = errno;
			if (fd >= 0) {
				::close(fd);
			}
			std::fprintf(stderr, "black box: coredump_filter %s (KYTY_BLACKBOX_COREFILTER=1: no shared anonymous memory, so no guest memory, in a core)%s%s\n",
			             ok ? "set to 0x31" : "NOT set", ok ? "" : ": ", ok ? "" : std::strerror(e));
		}
		if (!c.on) {
			return;
		}
		tzset(); // localtime_r at the hold reads no file
		bool found = false;
		dl_iterate_phdr(BbPhdr, &found);
		if (!found) {
			found = BbBuildIdFromExe();
		}
		BbMkdirs(c.dir.c_str(), 0755);
		if (::mkdir(kBbRunDir, 0700) != 0 && errno != EEXIST) {
			std::fprintf(stderr, "black box: cannot make %s: %s\n", kBbRunDir, std::strerror(errno));
		}
		BbPrune(c.dir);
		std::fprintf(stderr,
		             "black box: on (KYTY_BLACKBOX=1): at a gfx stall with %s/armed-%d present, a manifest in %s and a hold of up to %lld ms; "
		             "build id %s, exe base 0x%llx\n",
		             kBbRunDir, static_cast<int>(::getpid()), c.dir.c_str(), static_cast<long long>(c.hold_ms), g_bb_build_id,
		             static_cast<unsigned long long>(g_bb_exe_base));
		if (watch_hook) {
			std::fprintf(stderr, "black box: WARNING: KYTY_NATIVE_GPU_WATCH_HOOK=1 is set as well: the hang hook still runs after the "
			                     "hold (its children went into D state at 12:16); nothing else changes\n");
		}
	});
#else
	(void)watch_hook;
#endif
}

void BlackboxNoteModule(const char* name, uint64_t base, uint64_t size, bool loaded) {
#if defined(__linux__)
	if (!Cfg().on || name == nullptr) {
		return;
	}
	std::lock_guard<std::mutex> lock(g_bb_mod_mutex);
	if (!loaded) {
		for (BbModule& m: g_bb_mods) {
			if (m.seq != 0 && m.base == base) {
				m = BbModule {};
			}
		}
		return;
	}
	BbModule* slot = nullptr;
	for (BbModule& m: g_bb_mods) {
		if (m.seq != 0 && m.base == base) { // mapped again at the same base: replace
			slot = &m;
			break;
		}
		if (slot == nullptr && m.seq == 0) {
			slot = &m;
		}
	}
	if (slot == nullptr) {
		slot = &g_bb_mods[0];
		for (BbModule& m: g_bb_mods) {
			if (m.seq < slot->seq) {
				slot = &m;
			}
		}
		g_bb_mod_evicted++;
	}
	*slot = BbModule {};
	std::snprintf(slot->name, sizeof(slot->name), "%s", name);
	for (char* p = slot->name; *p != '\0'; p++) {
		if (*p == ' ' || *p == '\n' || *p == '=') {
			*p = '_'; // one token in the manifest's module= line
		}
	}
	slot->base = base;
	slot->size = size;
	slot->seq  = ++g_bb_mod_seq;
#else
	(void)name;
	(void)base;
	(void)size;
	(void)loaded;
#endif
}

void BlackboxHold(const char* reason, double gpu_deadline_mono, double margin_ms, const char* hang_dump, const BlackboxLabel* labels,
                  uint32_t label_count) {
#if defined(__linux__)
	const BbConfig& c = Cfg();
	if (!c.on) {
		return;
	}
	const int pid = static_cast<int>(::getpid());
	char      armed[128], trigger[128], trigger_tmp[128], done[128];
	std::snprintf(armed, sizeof(armed), "%s/armed-%d", kBbRunDir, pid);
	std::snprintf(trigger, sizeof(trigger), "%s/trigger-%d", kBbRunDir, pid);
	std::snprintf(trigger_tmp, sizeof(trigger_tmp), "%s/.trigger-%d.tmp", kBbRunDir, pid);
	std::snprintf(done, sizeof(done), "%s/done-%d", kBbRunDir, pid);
	if (!BbExists(armed)) {
		std::fprintf(stderr, "black box: %s: no agent (%s missing): no manifest, no hold\n", reason, armed);
		return;
	}
	static std::atomic<uint32_t> events {0};
	const uint32_t               n = events.fetch_add(1) + 1;
	if (n > kBbMaxEvents) {
		std::fprintf(stderr, "black box: %s: event %u of this process, past the limit of %u: no hold\n", reason, n, kBbMaxEvents);
		return;
	}
	// The hold and its absolute end, fixed before anything is written: the time the directory, manifest and trigger take
	// comes out of the hold, so the poll below never runs past gpu_deadline_mono - 3.5 s.
	const double t_hold = Mono();
	int64_t      hold   = c.hold_ms;
	if (std::isfinite(gpu_deadline_mono)) {
		const double left = (gpu_deadline_mono - t_hold) * 1e3 - static_cast<double>(kBbDeadlineKeepMs);
		hold              = std::min<int64_t>(hold, left > 0.0 ? static_cast<int64_t>(left) : 0);
	}
	hold              = std::clamp<int64_t>(hold, 0, kBbHoldCapMs);
	const double end  = t_hold + static_cast<double>(hold) * 1e-3;
	const time_t wall = ::time(nullptr);
	struct tm    tm {};
	localtime_r(&wall, &tm);
	char stamp[32] = "00000000-000000";
	std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
	char ev[1100];
	std::snprintf(ev, sizeof(ev), "%s/%d-%u-%s", c.dir.c_str(), pid, n, stamp);
	BbMkdirs(c.dir.c_str(), 0755);
	(void)::mkdir(kBbRunDir, 0700);
	bool ok = ::mkdir(ev, 0755) == 0 || errno == EEXIST;
	ok      = ok && BbWriteManifest(ev, reason, pid, gpu_deadline_mono, margin_ms, hang_dump, labels, label_count, hold, end);
	if (!ok) {
		std::fprintf(stderr, "black box: %s: cannot write the manifest in %s (%s): no trigger, no hold\n", reason, ev, std::strerror(errno));
		return;
	}
	(void)::unlink(done); // a stale answer must not end this hold
	char   line[1200];
	const int len = std::snprintf(line, sizeof(line), "%s\n", ev);
	if (!BbWriteFile(trigger_tmp, line, static_cast<size_t>(len)) || ::rename(trigger_tmp, trigger) != 0) {
		std::fprintf(stderr, "black box: %s: cannot write %s (%s): manifest in %s, no hold\n", reason, trigger, std::strerror(errno), ev);
		(void)::unlink(trigger_tmp);
		return;
	}
	const double  t0        = Mono();
	const int64_t max_polls = hold / kBbPollMs + 2; // each round sleeps 10 ms but the last
	bool          answered  = false;
	for (int64_t i = 0;; i++) {
		if (BbExists(done)) {
			answered = true;
			break;
		}
		const double now = Mono();
		if (now >= end || i >= max_polls) {
			break;
		}
		const int64_t rem = static_cast<int64_t>(std::ceil((end - now) * 1e3));
		BbSleepMs(std::min<int64_t>(kBbPollMs, std::max<int64_t>(1, rem)));
	}
	const double held = (Mono() - t0) * 1e3;
	(void)::unlink(trigger);
	(void)::unlink(done);
	std::fprintf(stderr, "black box: %s: held %.0f ms of %lld (the writes before took %.0f ms), %s; %s\n", reason, held,
	             static_cast<long long>(hold), (t0 - t_hold) * 1e3, answered ? "the agent is done" : "timed out (no done file)", ev);
#else
	(void)reason;
	(void)gpu_deadline_mono;
	(void)margin_ms;
	(void)hang_dump;
	(void)labels;
	(void)label_count;
#endif
}

} // namespace Libs::Graphics::NativeGpu
