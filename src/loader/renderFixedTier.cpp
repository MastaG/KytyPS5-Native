#include "loader/renderFixedTier.h"

#include "loader/renderResolution.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#if defined(__linux__)
#include <sys/uio.h>
#include <unistd.h>
#endif

// Astro Bot 01.019.000 (PPSA21564, eboot sha256 869427fe...), the user's executable, analysed statically (notes
// astro-render-control.md, 2026-12-11). RVAs from the executable's base:
// - Render tiers: 0 1920x1080, 1 and 2 2432x1368, 3 3328x1872, 4 3840x2160 (the game's debug-menu labels; tiers 0 and 1
//   post-process at 2432x1368). The DRS controller moves its tier within [min, max] (max 4 or 2 by game state; on the
//   box: 3328x1872 at the title screen, 2432x1368 in a level).
// - Per frame, 0xc62a77: `tier = G->fixed_flag ? G->fixed_tier : S->drs_tier`; a change rebuilds the targets.
//   G = *(u64*)(base + 0xF372CF8) (the settings object, on the heap): u8 +0x308ad5 fixed flag, i32 +0x3093b0 fixed tier,
//   i32 +0x3093b4 tier in use, u8 +0x3093c4 DRS reset (the game's own setter sets it with the flag). Defaults: flag 0,
//   tier 3. Retail code writes the flag only from dev settings and the debug menu.
// Kyty reads G and writes the flag and tier through process_vm_readv / writev (a bad pointer is an error, not a crash),
// tier first, then the flag and the reset; re-applies them every 500 ms if the game changed them (logged, bounded);
// Game gives back the flag and tier as they were before Kyty's first write, with a reset.
// Not covered: run on the box; the sizes between the tiers (a startup patch of tier 3's size, 15 writes: notes 2b).
namespace Loader::RenderFixedTier {
namespace {
namespace RR = RenderResolution;

constexpr uint64_t kSelect    = 0xc62a77; // mov rax,[rip+disp32] (G); cmp byte [rax+0x308ad5],0; ...
constexpr uint8_t  kSelectBytes[] = {0x48, 0x8b, 0x05, 0x7a, 0x02, 0x71, 0x0e, 0x80, 0xb8, 0xd5, 0x8a, 0x30, 0x00,
                                     0x00, 0x74, 0x10, 0x8b, 0x80, 0xb0, 0x93, 0x30, 0x00, 0x39, 0xc8, 0x0f, 0x84,
                                     0x6f, 0xfd, 0xff, 0xff, 0xeb, 0x0e, 0x8b, 0x83, 0xf0, 0x23, 0x00, 0x00};
constexpr uint64_t kSettings  = 0xF372CF8; // u64 G
constexpr uint64_t kFlag      = 0x308ad5;  // u8, in G
constexpr uint64_t kTier      = 0x3093b0;  // i32
constexpr uint64_t kTierInUse = 0x3093b4;  // i32
constexpr uint64_t kReset     = 0x3093c4;  // u8
constexpr char     kTitle[]   = "PPSA21564";
constexpr int      kLogMax    = 200;
constexpr auto     kTick      = std::chrono::milliseconds(500);

std::mutex              g_mutex;
std::condition_variable g_cv;
uint64_t                g_base   = 0;
int                     g_status = 0;
RR::Choice              g_choice;
bool                    g_wake  = false;
bool                    g_held  = false;
bool                    g_saved = false;
uint8_t                 g_saved_flag = 0; // the game's flag and tier before Kyty's first write
int32_t                 g_saved_tier = 3;
int                     g_logged     = 0;
Info                    g_last;

bool ReadGuest(uint64_t va, void* dst, size_t n) {
#if defined(__linux__)
	if (va < 0x10000 || va > 0x7fffffffffffULL) return false;
	iovec local {dst, n}, remote {reinterpret_cast<void*>(va), n};
	return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
#else
	(void)va, (void)dst, (void)n;
	return false;
#endif
}
bool WriteGuest(uint64_t va, const void* src, size_t n) {
#if defined(__linux__)
	if (va < 0x10000 || va > 0x7fffffffffffULL) return false;
	iovec local {const_cast<void*>(src), n}, remote {reinterpret_cast<void*>(va), n};
	return process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
#else
	(void)va, (void)src, (void)n;
	return false;
#endif
}

uint64_t Settings() {
	uint64_t g = 0;
	return ReadGuest(g_base + kSettings, &g, 8) ? g : 0;
}

void Log(const char* what, int tier, int in_use) {
	if (g_logged > kLogMax) return;
	if (g_logged++ == kLogMax) {
		::printf("render fixed tier: further re-apply lines not logged\n");
	} else {
		::printf("render fixed tier: %s: %s, tier %d = %dx%d (in use %d)\n", what, RR::Key(g_choice).c_str(), tier, RR::TierWidth(tier),
		         RR::TierHeight(tier), in_use);
	}
	std::fflush(stdout);
}

// Under g_mutex.
void Tick() {
	const uint64_t g = Settings();
	g_last.ready     = g != 0;
	if (g == 0) return;
	uint8_t flag = 0;
	int32_t tier = -1, in_use = -1;
	if (!ReadGuest(g + kFlag, &flag, 1) || !ReadGuest(g + kTier, &tier, 4) || !ReadGuest(g + kTierInUse, &in_use, 4)) return;
	g_last.tier          = in_use >= 0 && in_use < 5 ? in_use : -1;
	const uint8_t reset  = 1;
	const bool    want   = g_choice.kind == RR::Kind::Fixed;
	if (!want) {
		if (g_held) {
			WriteGuest(g + kTier, &g_saved_tier, 4);
			WriteGuest(g + kFlag, &g_saved_flag, 1);
			WriteGuest(g + kReset, &reset, 1);
			g_held = g_saved = false;
			::printf("render fixed tier: released (Game): flag %u, tier %d restored\n", g_saved_flag, g_saved_tier);
			std::fflush(stdout);
		}
		return;
	}
	const int32_t want_tier = RR::TierFor(g_choice.value);
	if (!g_saved) {
		g_saved_flag = flag;
		g_saved_tier = tier;
		g_saved      = true;
	}
	if (flag != 1 || tier != want_tier) {
		const bool    again = g_held;
		const uint8_t one   = 1;
		WriteGuest(g + kTier, &want_tier, 4);
		WriteGuest(g + kFlag, &one, 1);
		WriteGuest(g + kReset, &reset, 1);
		g_held = true;
		Log(again ? "re-applied" : "held", want_tier, in_use);
	}
}

void Worker() {
	std::unique_lock lock(g_mutex);
	for (;;) {
		const bool active = !g_last.ready || g_held || g_choice.kind == RR::Kind::Fixed;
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
	const char* off = std::getenv("KYTY_RENDER_FIXED_TIER");
	if (base == 0 || (off != nullptr && std::strcmp(off, "0") == 0)) return;
	const bool astro = TitleOfMenu() == kTitle;
	bool       ok    = kSelect + sizeof(kSelectBytes) <= size && kSettings + 8 <= size &&
	          std::memcmp(reinterpret_cast<const void*>(base + kSelect), kSelectBytes, sizeof(kSelectBytes)) == 0;
#if !defined(__linux__)
	ok = false;
#endif
	if (!ok) {
		if (astro) {
			std::scoped_lock lock(g_mutex);
			g_status = -1;
			::printf("render fixed tier: this executable is not Astro Bot 01.019.000 as analysed (tier selection differs): the "
			         "Render resolution rows are not available for this version\n");
			std::fflush(stdout);
		}
		return;
	}
	const char* rr = std::getenv("KYTY_RENDER_RESOLUTION");
	{
		std::scoped_lock lock(g_mutex);
		g_base   = base;
		g_status = 1;
		g_choice = RR::Parse(rr);
		g_wake   = true;
	}
	::printf("render fixed tier: Astro Bot 01.019.000, settings pointer at 0x%llx, KYTY_RENDER_RESOLUTION=%s%s\n",
	         static_cast<unsigned long long>(base + kSettings), rr != nullptr ? rr : "",
	         RR::Parse(rr).kind == RR::Kind::Fixed ? " (held once the game's settings exist)" : "");
	std::fflush(stdout);
	std::thread(Worker).detach();
}

Info State() {
	std::scoped_lock lock(g_mutex);
	Info i   = g_last;
	i.status = g_status;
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

} // namespace Loader::RenderFixedTier
