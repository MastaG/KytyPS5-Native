#include "loader/renderDrsBounds.h"

#include "loader/drsGrid.h"
#include "loader/renderGuestMemory.h"
#include "loader/renderResolution.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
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
// Read only, for diagnosis: the heuristic's own cvars (same object layout, registered in the same function 0x259d090;
// compiled defaults FrameTimeBudget 33.3 ms, DynamicFrameTime 0, TargetedGPUHeadRoomPercentage 10,
// OverBudgetGPUHeadRoomPercentage 0, MaxConsecutiveOverBudgetGPUFrameCount 2, GPUTimingMeasureMethod 0,
// ThrottlingMaxScreenPercentage 0) are logged once the game's bounds are seen and on each change for ten minutes after
// (at most kHeurLogMax lines). Whether the game runs with a 30 or a 60 fps budget decides why its resolution does not
// drop at 17 ms frames (ISSUES.md 2026-12-16). Nothing is written to them.
namespace Loader::RenderDrsBounds {
namespace {
namespace RR = RenderResolution;

// The heuristic's cvars (read only): name, object RVA, float or int32.
struct HeurCvar {
	const char* name;
	uint64_t    obj;
	bool        is_float;
};
constexpr HeurCvar kHeur[] = {
	{"FrameTimeBudget", 0x9315318, true},
	{"DynamicFrameTime", 0x9315348, false},
	{"DynamicFrameTime.Track", 0x9315378, false},
	{"TargetedGPUHeadRoomPercentage", 0x93153a8, true},
	{"OverBudgetGPUHeadRoomPercentage", 0x93153c0, true},
	{"MaxConsecutiveOverBudgetGPUFrameCount", 0x9315450, false},
	{"GPUTimingMeasureMethod", 0x9315468, false},
	{"ThrottlingMaxScreenPercentage", 0x9315300, true},
	{"UseGameThreadCriticalPath", 0x9315330, false},
};
constexpr int kHeurCount  = static_cast<int>(sizeof(kHeur) / sizeof(kHeur[0]));
constexpr int kHeurLogMax = 20;
constexpr int kHeurTicks  = 1200; // ten minutes of 500 ms ticks after the game's bounds are seen
// A few bytes of the title's code and what takes their place, of the same length.
struct CodeChange {
	uint64_t rva  = 0;
	uint8_t  size = 0;
	uint8_t  from[6] {}, to[6] {};
};
// A title: its cvar objects (RVAs), two code sites whose bytes prove the version, and its device profile's bounds.
struct Title {
	const char* id;     // the title ID (the menu file's name)
	const char* label;  // for the log; the Decky plugin looks for it in the binary (main.py RENDER_RES_BOUNDS_ALL)
	uint64_t    min_obj, max_obj, mode_obj;
	uint64_t    site[2];
	uint8_t     site_bytes[2][8];
	double      game_min, game_max;
	bool        heur; // kHeur's RVAs are this title's
	uint64_t    upsample_obj; // r.TemporalAA.Upsampling's object (int32; 0: not used for this title)
	uint64_t    secondary_obj; // r.SecondaryScreenPercentage.GameViewport's object (float; 0: not used)
	CodeChange  fsr2_off[2] {}; // keeps the title's own FSR 2 off (FirstTaaCode; size 0: none)
	bool        modes = false; // its graphics modes have bounds of their own (ForeignMode)
};
// PPSA10112 01.000.001 (UE 4.27; the user's executable, 2026-12-22, ISSUES.md): the same object layout, found from the
// running game (the console manager's name map gives each object; the executable's data has one pointer pair per
// object). OperationMode reads 2, the device profile sets Min 60 and leaves Max at 100; FrameTimeBudget 33.3 ms. The
// sites are the `lea rsi, [name]` of r.DynamicRes.MinScreenPercentage's registration and of an OperationMode lookup.
// PPSA13195 01.014.001 (UE 4; eboot sha256 aa3ca01e..., found in the executable and checked in the running game, 2026-12-24):
// the same object layout, OperationMode reads 1. Its Balanced mode (4K output) sets 50 / 66.67, its Performance mode
// (1440p output) and its Resolution mode (4K output, 30 fps) 90 / 100, so the rows hold only where Balanced's bounds were
// seen. The engine's own TAA upscales (the title sets r.TemporalAA.Upsampling to 1 by itself), but in Balanced the
// title's FSR 2 plugin takes its place: see fsr2_off. Two places turn that on: the function that writes r.FidelityFX.FSR2.Enabled for the graphics settings
// (0x34d6690), and the one that writes it back five frames after those settings were applied (0x33e205f: 1 unless the
// title uses PSSR). The sites are the first of them and the `lea rsi, [name]` of r.DynamicRes.MinScreenPercentage's registration.
constexpr Title kTitles[] = {
	{"PPSA07631", "Saros 01.005.002", 0x93152d0, 0x93152e8, 0x9344260, {0x259d1cd, 0x259d1ef},
	 {{0x41, 0xc7, 0x04, 0x24, 0x00, 0x00, 0x48, 0x42}, {0x41, 0xc7, 0x04, 0x24, 0x00, 0x00, 0xc8, 0x42}}, kGameMin, kGameMax, true, 0, 0},
	{"PPSA10112", "PPSA10112 01.000.001", 0x7dbeb40, 0x7dbeb58, 0x7ded280, {0x39485d2, 0xf9215a},
	 {{0x48, 0x8d, 0x35, 0x43, 0x09, 0x20, 0x03, 0x48}, {0x48, 0x8d, 0x35, 0xbf, 0x65, 0x99, 0x05, 0x48}}, 60.0, 100.0, false, 0x7de5378, 0x7dc1340},
	{"PPSA13195", "PPSA13195 01.014.001", 0x83931c0, 0x83931d8, 0x83b9370, {0x34d6697, 0x4e02f9f},
	 {{0x89, 0xfb, 0x48, 0x8b, 0x3d, 0xd8, 0x72, 0xd1}, {0x48, 0x8d, 0x35, 0x5c, 0x92, 0x0d, 0x02, 0x48}}, 50.0, 66.67, false, 0, 0,
	 {{0x34d6697, 2, {0x89, 0xfb}, {0x31, 0xdb}}, // mov ebx, edi -> xor ebx, ebx
	  {0x33e205f, 6, {0x8b, 0x15, 0xfb, 0xd0, 0xd9, 0x04}, {0x31, 0xd2, 0x0f, 0x1f, 0x40, 0x00}}}, // mov edx, [wanted] -> xor edx, edx; nop
	 true},
};
constexpr int      kLogMax   = 200;
constexpr auto     kTick     = std::chrono::milliseconds(500);
constexpr double   kOutputH  = 2160.0; // UE's percentages are of the output; Kyty reports 3840x2160

std::mutex              g_mutex;
std::condition_variable g_cv;
uint64_t                g_base   = 0;
const Title*            g_t      = &kTitles[0]; // the running title's row (set once in Setup)
int                     g_status = 0;
RR::Choice              g_choice;
bool                    g_wake  = false;
bool                    g_lock  = false; // KYTY_RENDER_DRS_LOCK=1
bool                    g_ready = false; // the profile's bounds were seen
bool                    g_held  = false;
float                   g_game[2][2] {}; // the game's {min, max} x {game thread, render thread}, as seen
int                     g_logged = 0;
int                     g_waited = 0;    // ticks without the game's bounds (one line after a minute)
int                     g_foreign = 0;   // ticks in a row with another graphics mode's bounds in place of ours
uint32_t                g_heur[kHeurCount][2] {}; // the heuristic cvars last logged, raw {game, render} words
int                     g_heur_logged = 0;
int                     g_heur_ticks  = 0; // ticks left to watch them for changes
Info                    g_last;          // State() between ticks
bool                    g_up_off  = false; // KYTY_RENDER_DRS_UPSAMPLING=0
bool                    g_up_want = false; // WantUpsampling
bool                    g_up_held = false; // written by us, not put back yet
int32_t                 g_up_game = -1;    // the game's own value, as first read
int                     g_up_logged = 0;
int                     g_out_h    = 0;     // the Upscale to row's height below 4K: KYTY_UPSCALE_OUTPUT at the start, RequestOutput after (0: the 2160p output)
bool                    g_sec_held = false; // the secondary percentage written by us, not put back yet
float                   g_sec_game = -1;    // the game's own value, as first read

// Under g_mutex: the height the TAA step writes at now.
int OutH() {
	return g_up_want && !g_up_off && g_out_h != 0 && g_t->secondary_obj != 0 && g_t->upsample_obj != 0 ? g_out_h : static_cast<int>(kOutputH);
}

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
	n.at[0] = DataOf(g_t->min_obj);
	n.at[1] = DataOf(g_t->max_obj);
	if (const uint64_t m = DataOf(g_t->mode_obj); m != 0) {
		int32_t mode = -1;
		if (ReadGuest(m, &mode, 4)) n.opmode = mode;
	}
	n.ok = n.at[0] != 0 && n.at[1] != 0 && ReadGuest(n.at[0], n.v[0], 8) && ReadGuest(n.at[1], n.v[1], 8);
	return n;
}

// Under g_mutex: log the heuristic's cvars (game thread / render thread) when first read and when any changes.
void HeurWatch() {
	if (g_heur_ticks <= 0 || g_heur_logged >= kHeurLogMax) return;
	g_heur_ticks--;
	uint32_t now[kHeurCount][2] {};
	for (int i = 0; i < kHeurCount; i++) {
		const uint64_t d = DataOf(kHeur[i].obj);
		if (d == 0 || !ReadGuest(d, now[i], 8)) return; // not readable now: try again next tick
	}
	if (g_heur_logged > 0 && std::memcmp(now, g_heur, sizeof(now)) == 0) return;
	std::memcpy(g_heur, now, sizeof(now));
	std::string line = g_heur_logged++ == 0 ? "render drs bounds: heuristic:" : "render drs bounds: heuristic changed:";
	for (int i = 0; i < kHeurCount; i++) {
		char buf[96];
		if (kHeur[i].is_float) {
			float f[2];
			std::memcpy(f, now[i], 8);
			std::snprintf(buf, sizeof(buf), " %s %.3f/%.3f", kHeur[i].name, f[0], f[1]);
		} else {
			std::snprintf(buf, sizeof(buf), " %s %d/%d", kHeur[i].name, static_cast<int32_t>(now[i][0]), static_cast<int32_t>(now[i][1]));
		}
		line += buf;
	}
	::printf("%s (game/render thread)\n", line.c_str());
	std::fflush(stdout);
}

// Under g_mutex: the TAA upsampling cvar ({game thread, render thread} int32) follows WantUpsampling.
void UpTick() {
	if (g_t->upsample_obj == 0 || g_up_off) return;
	const uint64_t d = DataOf(g_t->upsample_obj);
	int32_t        v[2] {};
	if (d == 0 || !ReadGuest(d, v, 8)) return;
	if (g_up_game < 0) g_up_game = v[0] == 0 || v[0] == 1 ? v[0] : 0;
	g_last.upsampling = v[0];
	if (!g_up_want && !g_up_held) return;
	const int32_t want = g_up_want ? 1 : g_up_game;
	if (v[0] != want || v[1] != want) {
		const int32_t w[2] = {want, want};
		WriteGuest(d, w, 8);
		g_last.upsampling = want;
		if (g_up_logged++ < 40) {
			::printf("render drs bounds: TAA upsampling %s (r.TemporalAA.Upsampling %d -> %d)\n",
			         g_up_want ? "on: the TAA step writes at the output size" : "back to the game's own", v[0], want);
			std::fflush(stdout);
		}
	}
	g_up_held = g_up_want;
	// The upscale target (the Upscale to row): the secondary screen percentage, {game thread, render thread} floats.
	const uint64_t sd = g_t->secondary_obj != 0 ? DataOf(g_t->secondary_obj) : 0;
	float          s[2] {};
	if (sd == 0 || !ReadGuest(sd, s, 8)) return;
	if (g_sec_game < 0) g_sec_game = s[0] >= 0 && s[0] <= 100 ? s[0] : 0;
	const int oh = OutH();
	if (oh == static_cast<int>(kOutputH) && !g_sec_held) return;
	const float sw = oh != static_cast<int>(kOutputH) ? static_cast<float>(Under(100.0 * oh / kOutputH)) : g_sec_game;
	if (s[0] != sw || s[1] != sw) {
		const float w[2] = {sw, sw};
		WriteGuest(sd, w, 8);
		if (g_up_logged++ < 40) {
			::printf("render drs bounds: upscale target %dp (r.SecondaryScreenPercentage.GameViewport %.3f -> %.3f)\n", oh, s[0], sw);
			std::fflush(stdout);
		}
	}
	g_sec_held = oh != static_cast<int>(kOutputH);
}

// Under g_mutex: the choice sets bounds (Scale, Fixed, or a floor under Game / Default).
bool Wanted() {
	return g_choice.kind == RR::Kind::Scale || g_choice.kind == RR::Kind::Fixed || g_choice.floor > 0;
}

bool Near(float a, double b) {
	return std::fabs(static_cast<double>(a) - b) < 0.01;
}

void Log(const char* what, const Bounds& b, const Now& n) {
	if (g_logged > kLogMax) return;
	if (g_logged++ == kLogMax) {
		::printf("render drs bounds: further re-apply lines not logged\n");
	} else {
		const double oh = OutH(); // (the percentages count from the upscale target)
		// (the Decky plugin finds "max %.3f %% (%.0fp to " in the binary: main.py RENDER_RES_FLOOR_MARK)
		::printf("render drs bounds: %s: %s, min %.3f max %.3f %% (%.0fp to %.0fx%.0f) of %.0fp, opmode %d\n", what, RR::Key(g_choice).c_str(),
		         b.min, b.max, std::ceil(oh * b.min / 100.0), std::ceil(oh * 16.0 / 9.0 * b.max / 100.0), std::ceil(oh * b.max / 100.0), oh,
		         n.opmode);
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
	const bool profile = n.ok && Near(n.v[0][0], g_t->game_min) && Near(n.v[0][1], g_t->game_min) && Near(n.v[1][0], g_t->game_max) &&
	                     Near(n.v[1][1], g_t->game_max);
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
		g_heur_ticks = g_t->heur ? kHeurTicks : 0;
	}
	HeurWatch();
	UpTick();
	g_last.output_h = OutH();
	const bool want = Wanted() || OutH() != static_cast<int>(kOutputH);
	if (!want) {
		if (g_held) {
			WriteGuest(n.at[0], g_game[0], 8);
			WriteGuest(n.at[1], g_game[1], 8);
			g_held = false;
			g_last.min = g_game[0][0];
			g_last.max = g_game[1][0];
			::printf("render drs bounds: released (Game): min %.3f max %.3f %% restored\n", g_game[0][0], g_game[1][0]);
			std::fflush(stdout);
		}
		return;
	}
	const Bounds b  = Under(BoundsAtOutput(Wanted() ? BoundsFor(static_cast<int>(g_choice.kind), g_choice.value, g_lock, g_choice.floor, g_t->game_min, g_t->game_max)
	                                                : Bounds {},
	                                       g_t->game_min, g_t->game_max, OutH()));
	const auto   mn = static_cast<float>(b.min), mx = static_cast<float>(b.max);
	if (g_t->modes && g_held && ForeignMode(n.v, mn, mx, g_t->game_min, g_t->game_max)) {
		// The title writes a mode's bounds one by one: only a pair that stays for a second tick is a mode.
		if (++g_foreign < 2) return;
		g_foreign = 0;
		g_ready = g_held = false;
		g_waited = 0;
		::printf("render drs bounds: another graphics mode (min %.3f max %.3f %%): its own bounds stay until the first mode is back\n", n.v[0][0],
		         n.v[1][0]);
		std::fflush(stdout);
		return;
	}
	g_foreign = 0;
	if (n.v[0][0] != mn || n.v[0][1] != mn || n.v[1][0] != mx || n.v[1][1] != mx) {
		const bool again = g_held;
		Put(n, mn, mx);
		g_held     = true;
		g_last.min = mn; // (with output_h above: State() gives the pair that belongs together)
		g_last.max = mx;
		Log(again ? "re-applied" : "set", b, n);
	}
}

void Worker() {
	std::unique_lock lock(g_mutex);
	for (;;) {
		// Ticks until the game's bounds are seen (to show them), then while a choice is held.
		const bool active = !g_ready || g_held || Wanted() || g_up_want || g_up_held || g_sec_held || (g_heur_ticks > 0 && g_heur_logged < kHeurLogMax) ||
		                    DrsGrid::Follows();
		if (active) {
			g_cv.wait_for(lock, kTick, [] { return g_wake; });
		} else {
			g_cv.wait(lock, [] { return g_wake; });
		}
		g_wake = false;
		Tick();
		if (g_ready) DrsGrid::Follow({.min = g_last.min, .max = g_last.max, .output_h = g_last.output_h});
	}
}

// A title whose own FSR 2 takes the place of the engine's TAA: with one of Kyty's upscalers chosen for this start, and a
// profile for it, FSR 2 is never turned on, so the TAA pass that the upscaler replaces runs. Before the game's code
// runs, and for the whole run: turned off or on while it renders, the title follows a null pointer.
void FirstTaaCode(uint64_t base, const Title& t) {
	if (t.fsr2_off[0].size == 0) return;
	const char* profile = std::getenv("KYTY_UPSCALER_PROFILE");
	const char* up      = std::getenv("KYTY_UPSCALER");
	if (!KeepsFsr2Off(up, profile)) {
		::printf("render drs bounds: the game's own FSR 2 stays (KYTY_UPSCALER=%s, %s): Kyty's upscalers need a new start\n", up != nullptr ? up : "",
		         profile != nullptr && *profile != '\0' ? "a profile" : "no profile");
	} else if (std::any_of(std::begin(t.fsr2_off), std::end(t.fsr2_off), [&](const CodeChange& c) {
		           return std::memcmp(reinterpret_cast<const void*>(base + c.rva), c.from, c.size) != 0;
	           })) {
		::printf("render drs bounds: the game's own FSR 2 stays: its code is not the one known\n");
	} else {
		for (const CodeChange& c: t.fsr2_off) std::memcpy(reinterpret_cast<void*>(base + c.rva), c.to, c.size); // (module bytes are writable here, like GamePatch's)
		::printf("render drs bounds: the game's own FSR 2 is kept off for this start, for KYTY_UPSCALER=%s\n", up);
	}
	std::fflush(stdout);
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
	// The executable's bytes decide which row it is; the menu file's title ID only says whose version is not known.
	const auto matches = [&]([[maybe_unused]] const Title& k) {
#if defined(__linux__)
		return k.mode_obj + 0x18 <= size && k.max_obj + 0x18 <= size && k.min_obj + 0x18 <= size && k.site[0] + 8 <= size &&
		       k.site[1] + 8 <= size && k.upsample_obj + 0x18 <= size && k.secondary_obj + 0x18 <= size &&
		       std::memcmp(reinterpret_cast<const void*>(base + k.site[0]), k.site_bytes[0], 8) == 0 &&
		       std::memcmp(reinterpret_cast<const void*>(base + k.site[1]), k.site_bytes[1], 8) == 0;
#else
		return false;
#endif
	};
	const std::string menu = TitleOfMenu();
	const Title*      t    = nullptr;
	bool              ok   = false;
	for (const auto& k: kTitles) {
		if (matches(k)) {
			t  = &k;
			ok = true;
			break;
		}
		if (menu == k.id) t = &k;
	}
	if (t == nullptr) return;
	if (!ok) {
		std::scoped_lock lock(g_mutex);
		g_t      = t;
		g_status = -1;
		::printf("render drs bounds: this executable is not %s as analysed (the checked code differs): the Render resolution rows "
		         "are not available for this version\n", t->label);
		std::fflush(stdout);
		return;
	}
	FirstTaaCode(base, *t);
	const char* rr   = std::getenv("KYTY_RENDER_RESOLUTION");
	const char* lock = std::getenv("KYTY_RENDER_DRS_LOCK");
	{
		std::scoped_lock l(g_mutex);
		g_base   = base;
		g_t      = t;
		g_status = 1;
		g_choice = RR::Parse(rr);
		g_lock   = lock != nullptr && std::strcmp(lock, "1") == 0;
		const char* up = std::getenv("KYTY_RENDER_DRS_UPSAMPLING");
		g_up_off = up != nullptr && std::strcmp(up, "0") == 0;
		const char* out = std::getenv("KYTY_UPSCALE_OUTPUT");
		const int   oh  = out != nullptr ? std::atoi(out) : 0;
		g_out_h         = RR::ReducedOutput(oh);
		g_wake   = true;
	}
	// (the Decky plugin finds each title's label in the binary: kTitles' strings)
	::printf("render drs bounds: %s, cvars at 0x%llx / 0x%llx, game bounds %.3f-%.3f %%, KYTY_RENDER_RESOLUTION=%s%s%s\n", t->label,
	         static_cast<unsigned long long>(base + t->min_obj), static_cast<unsigned long long>(base + t->max_obj), t->game_min, t->game_max,
	         rr != nullptr ? rr : "",
	         RR::Parse(rr).kind == RR::Kind::Scale || RR::Parse(rr).kind == RR::Kind::Fixed || RR::Parse(rr).floor > 0 ? " (set once the game's bounds are seen)" : "",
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
	i.floor_h = g_choice.floor;
	i.game_min = g_t->game_min;
	i.game_max = g_t->game_max;
	i.target   = g_status == 1 && g_t->secondary_obj != 0 && g_t->upsample_obj != 0 && !g_up_off;
	return i;
}

void WantUpsampling(bool on) {
	{
		std::scoped_lock lock(g_mutex);
		if (g_status != 1 || g_up_want == on) return;
		g_up_want = on;
		g_wake    = true;
	}
	g_cv.notify_one();
}

void Request(int kind, int value, int floor_h) {
	{
		std::scoped_lock lock(g_mutex);
		if (g_status != 1) return;
		g_choice = {static_cast<RR::Kind>(kind), value, floor_h};
		g_wake   = true;
	}
	g_cv.notify_one();
}

void RequestOutput(int height) {
	{
		std::scoped_lock lock(g_mutex);
		if (g_status != 1 || g_t->secondary_obj == 0) return;
		g_out_h = RR::ReducedOutput(height);
		g_wake  = true;
	}
	g_cv.notify_one();
}

} // namespace Loader::RenderDrsBounds
