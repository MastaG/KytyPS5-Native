// What a pass that nobody wants costs RECORD, the thread that scans or translates a game's commands: of a frame's thousands of passes nearly all are such.
// Counted, for passes with more than a thousand different shaders, while each of Kyty's ways is on: no lock, no memory, no look at the shader's code or at
// other guest memory. The instructions of all that is asked at a pass are counted too, with a bound far above what it takes, which one more search in a
// table behind a lock or a copy of the profile goes over; they are printed.
//   picture_cost_tests            every way
//   picture_cost_tests <way>      this one
#include "PictureGoldenHarness.h"

#include <new>

#include <signal.h>
#include <sys/wait.h>
#include <ucontext.h>

#include "graphics/native_gpu/nativeSafeForms.h"

// ---- What is counted ----
namespace {
struct Counted {
	bool     on = false;
	uint64_t locks = 0, allocations = 0, hashes = 0, reads = 0, instructions = 0;
} g_count;
} // namespace
extern "C" {
int pthread_mutex_lock(pthread_mutex_t* mutex) noexcept {
	static const auto real = Golden::TheRealOne("pthread_mutex_lock", &pthread_mutex_lock);
	g_count.locks += g_count.on ? 1 : 0;
	return real(mutex);
}
int pthread_rwlock_rdlock(pthread_rwlock_t* lock) noexcept {
	static const auto real = Golden::TheRealOne("pthread_rwlock_rdlock", &pthread_rwlock_rdlock);
	g_count.locks += g_count.on ? 1 : 0;
	return real(lock);
}
}
void* operator new(size_t bytes) {
	g_count.allocations += g_count.on ? 1 : 0;
	if (void* p = std::malloc(bytes)) return p;
	std::abort();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {
using namespace Golden;

extern "C" __attribute__((noinline)) void StepsBegin() { __asm__ volatile("int3"); }
extern "C" __attribute__((noinline)) void StepsEnd() { __asm__ volatile("int3"); }
bool g_stepping = false;
void OnTrap(int, siginfo_t*, void* context) { // int3 turns the processor's trap flag on and off; with it on each instruction comes here
	auto& flags = static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_EFL];
	const auto at = static_cast<uint64_t>(static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP]);
	const auto in = [at](void (*f)()) { return at - reinterpret_cast<uint64_t>(f) < 32; };
	if (in(&StepsBegin)) g_stepping = true;
	if (in(&StepsEnd)) g_stepping = false;
	flags = g_stepping ? flags | 0x100 : flags & ~0x100ll;
	g_count.instructions += g_stepping ? 1 : 0;
}

// ---- The passes ----
constexpr unsigned kShaders = 1500, kPasses = 4000, kStepped = 400;
constexpr uint64_t kShaderVa = 0x10fb000000ull, kTargetVa = 0x200000000ull, kDepthVa = 0x300000000ull, kDisplayVa = 0x750000000ull;
struct Pass {
	uint64_t packet = 0, shader = 0;
	bool     dispatch = false;
	uint64_t targets[8] {};
};
std::vector<Pass> Passes() {
	std::vector<Pass> passes(kPasses);
	uint32_t          x = 1;
	for (unsigned i = 0; i < kPasses; i++) {
		x = x * 1664525u + 1013904223u;
		Pass& p    = passes[i];
		p.packet   = 0x2200000000ull + i * 0x100ull;
		p.dispatch = i % 10 < 7;
		p.shader   = kShaderVa + (i % 3 == 0 ? x >> 16u : i) % kShaders * 0x700ull; // some again and again, some in turn
		for (unsigned t = 0; !p.dispatch && t < 1 + i % 4; t++) p.targets[t] = kTargetVa + ((x >> 8u) % 64 + t) * 0x1000000ull;
	}
	return passes;
}
uint32_t g_ud[32], g_context[1024], g_sh[1024];
uint64_t g_answers = 0; // (so that nothing is left out)

// What the scan asks (nativeShadow.cpp, PassthroughHookFn).
void Scanned(const Pass& p, uint32_t mask) {
	if ((mask & NU::kPtHookDepth) != 0) NU::PassthroughDepthNote(p.dispatch, p.shader, g_context, g_sh);
	if ((mask & NU::kPtHookShader) != 0) g_answers += NU::PassthroughHookShader(p.shader);
	if ((mask & NU::kPtHookPacket) != 0 && p.dispatch) g_answers += NU::PassthroughHookPacket(p.packet) ? 1 : 0;
	if ((mask & NU::kPtHookDisplay) != 0 && !p.dispatch) g_answers += NU::PassthroughHookDisplayBits(p.targets);
}
// What the translator asks (nativePm4.cpp) at a dispatch, and at a full-screen draw, which is asked about most.
void Translated(const Pass& p) {
	NU::Boundary                 boundary;
	static std::vector<uint32_t> ib;
	if (p.dispatch) {
		if (!NU::Enabled() && !NU::TaaWanted()) return;
		if (NU::TaaWanted()) {
			NU::NoteKeepTaaShader(p.shader, true);
			NU::TaaCapture(p.packet, p.shader, g_ud, 0xffffu, false);
		}
		g_answers += NU::SkipFsr3Dispatch(p.packet) ? 1 : 0;
		g_answers += NU::TakeBoundary(p.packet, p.shader, false, &boundary) ? 1 : 0;
		NU::PssrObserveDispatch(p.shader, 0);
		return;
	}
	if (NU::TaaBoundaryBeforeDispatch()) g_answers += (NU::TaaRasterShaderMatch(p.shader) ? 1 : 0) + (NU::TaaRasterConsumerMatch(p.shader) ? 1 : 0);
	if (NU::DepthTargetWanted()) NU::NoteDepthTarget(kDepthVa, 1920, 1080, 1);
	if (NU::FgWatchDisplay()) {
		for (const uint64_t t: p.targets) g_answers += NU::FgNoteDisplayWrite(t) ? 1 : 0;
		g_answers += NU::FgDisplayRecorded() ? 1 : 0;
	}
	if (NU::TaaWanted()) NU::NoteKeepTaaShader(p.shader, false);
	if (NU::TaaWanted() && NU::CompositeDrawCount(3)) {
		uint64_t replacement = 0;
		g_answers += NU::TakeComposite(p.packet, p.shader, g_ud, 0xffffu, &boundary, &replacement) ? 1 : 0;
	}
	if (NU::FgHudlessWanted()) g_answers += NU::FgHudlessDraw(p.shader, g_ud, 0xffffu, ib) ? 1 : 0;
	g_answers += NU::FgHudlessShaderMatch(p.shader) ? 1 : 0;
	if (NU::FgHdrReplayWanted()) g_answers += NU::FgHdrUiSnapshot(p.shader, p.targets[0], 3840, 2160, 9, false, ib) ? 1 : 0;
	g_answers += NU::FgHudlessDisplayWanted(p.shader) ? 1 : 0;
}

// ---- The ways ----
struct Way {
	const char* name;
	const char* profile;
	const char* settings[4][2]; // of the environment
	bool        pro = false, framegen = false;
	uint32_t    scan_bound = 0, translator_bound = 0; // instructions a pass
	uint64_t    locks = 0; // of all passes
};
constexpr const char* kTableTitle = "PPSA38500-01.003.001-a8a89fac5b24.json"; // (a TAA, a last pass with a table, PSSR on the Pro console)
constexpr const char* kDepthTitle = "PPSA21564-01.019.000-869427fee21b.json"; // (its TAA reads no depth: every pass is looked at for one)
constexpr const char* kFsr3Title  = "PPSA26344-02.002.000-0c5377bb5fa7.json"; // (the game's own FSR 3)
constexpr Way         kWays[]     = {
    {"nothing_on", kTableTitle, {}, false, false, 180, 700},
    {"taa", kTableTitle, {{"KYTY_UPSCALER", "hlx_fsr4"}}, false, false, 180, 700},
    {"pssr", kTableTitle, {{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_NATIVE_PSSR", "hlx-hdr"}}, true, false, 180, 500},
    {"framegen", kTableTitle, {{"KYTY_FRAMEGEN", "fsr3"}}, false, true, 270, 1200},
    {"taa_and_framegen", kTableTitle, {{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_FRAMEGEN", "fsr3"}}, false, true, 270, 1200},
    {"taa_without_depth", kDepthTitle, {{"KYTY_UPSCALER", "hlx_fsr4"}}, false, false, 420, 1000, kPasses / 64}, // (draws into the same depth are told together)
    {"game_fsr3", kFsr3Title, {{"KYTY_UPSCALER", "hlx_fsr4"}}, false, false, 50, 200},
};

// The settings are read while a program starts: this one starts itself again for each way.
[[noreturn]] void Start(const Way& way) {
	::setenv("KYTY_UPSCALER_PROFILE", (std::string(KYTY_GOLDEN_PROFILES "/") + way.profile).c_str(), 1);
	for (const auto& [name, value]: way.settings) {
		if (name != nullptr) ::setenv(name, value, 1);
	}
	::execl("/proc/self/exe", "picture_cost_tests", "--run", way.name, nullptr);
	Die("cannot start this program again");
}
int Run(const Way& way) {
	g_title_id = std::string(way.profile, 9);
	g_pro_mode = way.pro;
	MakeWorld();
	Picture::Gpu::SetGuestBacking({.copy = [](uint64_t, void*, size_t) { return g_count.reads += g_count.on ? 1 : 0, false; },
	                               .try_copy = [](uint64_t, void*, size_t) { return g_count.reads += g_count.on ? 1 : 0, Picture::Gpu::GuestBacking::Try::NoBacking; },
	                               .patched_hash = [](uint64_t shader, uint64_t* hash) {
		                               g_count.hashes += g_count.on ? 1 : 0;
		                               return Libs::Graphics::NativeGpu::NativePatchedShaderHash(shader, hash);
	                               },
	                               .proc_mem_when_busy = [] { return false; }});
	for (unsigned i = 0; i < kShaders; i++) g_shader_hash[kShaderVa + i * 0x700ull] = 0x1000 + i;
	for (unsigned i = 0; i < 3; i++) NU::FgAddDisplayBuffer(kDisplayVa + i * 0x4000000ull, 0x2000000);
	(void)NU::Enabled();
	if (way.framegen) Inside::GuidesAreUp();
	const auto     passes = Passes();
	const uint32_t mask   = NU::PassthroughHookMask() | (way.framegen ? static_cast<uint32_t>(NU::kPtHookDisplay) : 0u);
	const auto     all    = [&](bool scan, unsigned most = kPasses) {
        for (unsigned i = 0; i < most; i++) scan ? Scanned(passes[i], mask) : Translated(passes[i]);
	};
	all(true), all(false); // (each shader is looked at once)
	bool good = true;
	for (const bool scan: {true, false}) {
		const uint64_t answers = g_answers;
		g_count                = {.on = true};
		all(scan);
		g_count.on       = false;
		const Counted at = g_count;
		struct sigaction trap {}, before {};
		trap.sa_sigaction = OnTrap;
		trap.sa_flags     = SA_SIGINFO | SA_NODEFER;
		::sigaction(SIGTRAP, &trap, &before);
		StepsBegin();
		all(scan, kStepped);
		StepsEnd();
		::sigaction(SIGTRAP, &before, nullptr);
		const uint64_t each  = g_count.instructions / kStepped;
		const uint32_t bound = scan ? way.scan_bound : way.translator_bound;
		const bool     free = at.locks <= way.locks && at.allocations == 0 && at.hashes == 0 && at.reads == 0 && g_answers == answers;
#if defined(__OPTIMIZE__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
		const bool short_enough = each <= bound;
#else
		const bool short_enough = true;
#endif
		std::printf("%-18s %-10s %4llu instructions a pass (at most %u); %llu locks, %llu allocations, %llu hashes, %llu reads%s%s\n", way.name,
		            scan ? "scan" : "translator", static_cast<unsigned long long>(each), bound, static_cast<unsigned long long>(at.locks),
		            static_cast<unsigned long long>(at.allocations), static_cast<unsigned long long>(at.hashes), static_cast<unsigned long long>(at.reads),
		            free ? "" : g_answers == answers ? "   FAILED: a pass that nobody wants takes none" : "   FAILED: a pass was wanted", short_enough ? "" : "   FAILED: too long");
		good = good && free && short_enough;
	}
	std::fflush(stdout);
	return good ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
	bool good = true;
	for (const Way& way: kWays) {
		if (argc == 3 && std::strcmp(argv[2], way.name) == 0) std::_Exit(Run(way));
		if (argc > 1 && std::strcmp(argv[1], way.name) != 0) continue;
		const pid_t child = ::fork();
		if (child == 0) Start(way);
		int status = 0;
		::waitpid(child, &status, 0);
		if (!WIFEXITED(status) || WEXITSTATUS(status) > 1) std::printf("%s: did not end\n", way.name);
		good = good && status == 0;
	}
	return good ? 0 : 1;
}
