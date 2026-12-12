#include "loader/renderDrsBounds.h"

#include "loader/renderGuestMemory.h"
#include "loader/renderResolution.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

// Saros 01.005.002 (PPSA07631, eboot sha256 6d383b38...), the user's executable, analysed statically (notes
// saros-render-control.md, 2026-12-11). RVAs from the executable's base:
// - Dynamic resolution is on: the PS5 device-profile module sets r.DynamicRes.OperationMode to 2 by code (0xc68f90);
//   the base PS5 device profile (PS5DeviceProfiles.ini in the game's pak) sets MinScreenPercentage 41.666 and
//   MaxScreenPercentage 60 (2304x1296: the only scene size in Kyty's native trace; the maximum sizes the engine's
//   preallocated scene buffers). TSR upscales to the 3840x2160 output.
// - The cvars are TAutoConsoleVariable objects {vptr, IConsoleObject*, TConsoleVariableData*} at 0x93152d0 (Min) and
//   0x93152e8 (Max), OperationMode at 0x9344260; the data holds the value per thread: float [0] game thread, [1] render
//   thread (read sites 0x4732df9 / 0x4732e55 / 0x4732e63). Registration sites (version check): 0x259d1cd
//   `41 c7 04 24 00 00 48 42` (Min's default 50.0), 0x259d1ef `41 c7 04 24 00 00 c8 42` (Max's default 100.0).
// Kyty reads the data pointers and values through loader/renderGuestMemory.h (the GEM backing's alias for the heap, which
// process_vm_readv cannot reach on its own: the first box run never saw the bounds; a bad pointer is an error, not a
// crash), waits until both bounds read the device profile's values (proof the layout holds; the values Game gives back),
// then writes its bounds into both slots and re-applies them every 500 ms if they change (each re-apply logged, bounded).
// Not covered: run on the box; where the engine's heuristic sits inside the bounds (the trace logs buffer sizes, not the
// viewport); r.DynamicRes.ThrottlingMaxScreenPercentage; PS5 Pro mode (other profile values: not touched).
namespace Loader::RenderDrsBounds {
namespace {
namespace RR = RenderResolution;

constexpr uint64_t kMinObj   = 0x93152d0;
constexpr uint64_t kMaxObj   = 0x93152e8;
constexpr uint64_t kModeObj  = 0x9344260;
constexpr uint64_t kRegMin   = 0x259d1cd;
constexpr uint64_t kRegMax   = 0x259d1ef;
constexpr uint8_t  kRegMinBytes[] = {0x41, 0xc7, 0x04, 0x24, 0x00, 0x00, 0x48, 0x42};
constexpr uint8_t  kRegMaxBytes[] = {0x41, 0xc7, 0x04, 0x24, 0x00, 0x00, 0xc8, 0x42};
constexpr char     kTitle[]  = "PPSA07631";
constexpr int      kLogMax   = 200;
constexpr auto     kTick     = std::chrono::milliseconds(500);
constexpr double   kOutputH  = 2160.0; // UE's percentages are of the output; Kyty reports 3840x2160

std::mutex              g_mutex;
std::condition_variable g_cv;
uint64_t                g_base   = 0;
int                     g_status = 0;
RR::Choice              g_choice;
bool                    g_wake  = false;
bool                    g_lock  = false; // KYTY_RENDER_DRS_LOCK=1
bool                    g_ready = false; // the profile's bounds were seen
bool                    g_held  = false;
float                   g_game[2][2] {}; // the game's {min, max} x {game thread, render thread}, as seen
int                     g_logged = 0;
int                     g_waited = 0;    // ticks without the game's bounds (one line after a minute)
Info                    g_last;          // State() between ticks

bool ReadGuest(uint64_t va, void* dst, size_t n) {
	return RenderGuestMemory::Read(va, dst, n);
}
bool WriteGuest(uint64_t va, const void* src, size_t n) {
	return RenderGuestMemory::Write(va, src, n);
}

// The data pointer of a cvar object (0: not constructed yet, or unreadable).
uint64_t DataOf(uint64_t obj) {
	uint64_t p = 0;
	return ReadGuest(g_base + obj + 0x10, &p, 8) && (p & 3u) == 0 ? p : 0;
}

struct Now {
	bool  ok = false;
	float v[2][2] {}; // {min, max} x {game, render}
	int   opmode = -1;
	uint64_t at[2] {};
};
Now ReadNow() {
	Now n;
	n.at[0] = DataOf(kMinObj);
	n.at[1] = DataOf(kMaxObj);
	if (const uint64_t m = DataOf(kModeObj); m != 0) {
		int32_t mode = -1;
		if (ReadGuest(m, &mode, 4)) n.opmode = mode;
	}
	n.ok = n.at[0] != 0 && n.at[1] != 0 && ReadGuest(n.at[0], n.v[0], 8) && ReadGuest(n.at[1], n.v[1], 8);
	return n;
}

bool Near(float a, double b) {
	return std::fabs(static_cast<double>(a) - b) < 0.01;
}

void Log(const char* what, const Bounds& b, const Now& n) {
	if (g_logged > kLogMax) return;
	if (g_logged++ == kLogMax) {
		::printf("render drs bounds: further re-apply lines not logged\n");
	} else {
		::printf("render drs bounds: %s: %s, min %.3f max %.3f %% (up to %.0fx%.0f), opmode %d\n", what, RR::Key(g_choice).c_str(),
		         b.min, b.max, std::ceil(3840.0 * b.max / 100.0), std::ceil(kOutputH * b.max / 100.0), n.opmode);
	}
	std::fflush(stdout);
}

void Put(const Now& n, float mn, float mx) {
	const float a[2] = {mn, mn}, b[2] = {mx, mx};
	WriteGuest(n.at[0], a, 8);
	WriteGuest(n.at[1], b, 8);
}

// Under g_mutex.
void Tick() {
	const Now n = ReadNow();
	g_last.opmode = n.opmode;
	g_last.min    = n.ok ? n.v[0][0] : 0;
	g_last.max    = n.ok ? n.v[1][0] : 0;
	const bool profile = n.ok && Near(n.v[0][0], kGameMin) && Near(n.v[0][1], kGameMin) && Near(n.v[1][0], kGameMax) &&
	                     Near(n.v[1][1], kGameMax);
	if (!g_ready && !profile && ++g_waited == 120) { // a minute: say what is there (a run that never sees them is not silent)
		::printf("render drs bounds: the game's bounds not seen yet: data at 0x%llx / 0x%llx, %s min %.3f/%.3f max %.3f/%.3f, opmode %d\n",
		         static_cast<unsigned long long>(n.at[0]), static_cast<unsigned long long>(n.at[1]), n.ok ? "read" : "NOT READABLE,",
		         n.v[0][0], n.v[0][1], n.v[1][0], n.v[1][1], n.opmode);
		std::fflush(stdout);
	}
	if (!n.ok) return;
	if (!g_ready) {
		// Wait for the device profile: both bounds at its values on both threads.
		if (!profile) return;
		std::memcpy(g_game, n.v, sizeof(g_game));
		g_ready = true;
		::printf("render drs bounds: the game's bounds seen: min %.3f max %.3f %%, opmode %d\n", n.v[0][0], n.v[1][0], n.opmode);
		std::fflush(stdout);
	}
	const bool want = g_choice.kind == RR::Kind::Scale || g_choice.kind == RR::Kind::Fixed;
	if (!want) {
		if (g_held) {
			WriteGuest(n.at[0], g_game[0], 8);
			WriteGuest(n.at[1], g_game[1], 8);
			g_held = false;
			::printf("render drs bounds: released (Game): min %.3f max %.3f %% restored\n", g_game[0][0], g_game[1][0]);
			std::fflush(stdout);
		}
		return;
	}
	const Bounds b  = BoundsFor(static_cast<int>(g_choice.kind), g_choice.value, g_lock);
	const auto   mn = static_cast<float>(b.min), mx = static_cast<float>(b.max);
	if (n.v[0][0] != mn || n.v[0][1] != mn || n.v[1][0] != mx || n.v[1][1] != mx) {
		const bool again = g_held;
		Put(n, mn, mx);
		g_held = true;
		Log(again ? "re-applied" : "set", b, n);
	}
}

void Worker() {
	std::unique_lock lock(g_mutex);
	for (;;) {
		// Ticks until the game's bounds are seen (to show them), then while a choice is held.
		const bool active = !g_ready || g_held || g_choice.kind == RR::Kind::Scale || g_choice.kind == RR::Kind::Fixed;
		if (active) {
			g_cv.wait_for(lock, kTick, [] { return g_wake; });
		} else {
			g_cv.wait(lock, [] { return g_wake; });
		}
		g_wake = false;
		Tick();
	}
}

std::string TitleOfMenu() {
	const char* m = std::getenv("KYTY_MENU_SETTINGS"); // <config>/menu/<title id>, set by the run script
	if (m == nullptr) return "";
	const char* s = std::strrchr(m, '/');
	return s != nullptr ? s + 1 : m;
}
} // namespace

void Setup(uint64_t base, uint64_t size) {
	const char* off = std::getenv("KYTY_RENDER_DRS_BOUNDS");
	if (base == 0 || (off != nullptr && std::strcmp(off, "0") == 0)) return;
	const bool saros = TitleOfMenu() == kTitle;
	bool ok = kModeObj + 0x18 <= size && kMaxObj + 0x18 <= size && kRegMin + 8 <= size && kRegMax + 8 <= size;
#if !defined(__linux__)
	ok = false;
#endif
	ok = ok && std::memcmp(reinterpret_cast<const void*>(base + kRegMin), kRegMinBytes, 8) == 0 &&
	     std::memcmp(reinterpret_cast<const void*>(base + kRegMax), kRegMaxBytes, 8) == 0;
	if (!ok) {
		if (saros) {
			std::scoped_lock lock(g_mutex);
			g_status = -1;
			::printf("render drs bounds: this executable is not Saros 01.005.002 as analysed (cvar registration differs): the "
			         "Render resolution rows are not available for this version\n");
			std::fflush(stdout);
		}
		return;
	}
	const char* rr   = std::getenv("KYTY_RENDER_RESOLUTION");
	const char* lock = std::getenv("KYTY_RENDER_DRS_LOCK");
	{
		std::scoped_lock l(g_mutex);
		g_base   = base;
		g_status = 1;
		g_choice = RR::Parse(rr);
		g_lock   = lock != nullptr && std::strcmp(lock, "1") == 0;
		g_wake   = true;
	}
	::printf("render drs bounds: Saros 01.005.002, cvars at 0x%llx / 0x%llx, KYTY_RENDER_RESOLUTION=%s%s%s\n",
	         static_cast<unsigned long long>(base + kMinObj), static_cast<unsigned long long>(base + kMaxObj), rr != nullptr ? rr : "",
	         RR::Parse(rr).kind == RR::Kind::Scale || RR::Parse(rr).kind == RR::Kind::Fixed ? " (set once the game's bounds are seen)" : "",
	         g_lock ? ", KYTY_RENDER_DRS_LOCK=1 (min = max)" : "");
	std::fflush(stdout);
	std::thread(Worker).detach();
}

Info State() {
	std::scoped_lock lock(g_mutex);
	Info i   = g_last;
	i.status = g_status;
	i.ready  = g_ready;
	i.held   = g_held;
	i.kind   = static_cast<int>(g_choice.kind);
	i.value  = g_choice.value;
	return i;
}

void Request(int kind, int value) {
	{
		std::scoped_lock lock(g_mutex);
		if (g_status != 1) return;
		g_choice = {static_cast<RR::Kind>(kind), value};
		g_wake   = true;
	}
	g_cv.notify_one();
}

} // namespace Loader::RenderDrsBounds
