// What a pass that nobody wants costs RECORD, the thread that scans or translates a game's commands: of a frame's thousands of passes nearly all are such.
// Counted, for passes with more than a thousand different shaders, while each of Kyty's ways is on: no lock, no memory, no look at the shader's code or at
// other guest memory. The instructions of all that is asked at a pass are counted too, with a bound far above what it takes, which one more search in a
// table behind a lock or a copy of the profile goes over; they are printed. The same for the scan of a whole buffer that nobody wants anything of, and of
// one with nothing in it: some games submit a hundred short ones a frame, and what a scan sets up comes with each.
//   picture_cost_tests            every way
//   picture_cost_tests <way>      this one
//   picture_cost_tests k/n        the k-th of n parts, every n-th way: a build host runs the parts side by side
#include "PictureGoldenHarness.h"

#include <bitset>
#include <functional>
#include <initializer_list>
#include <new>

#include <signal.h>
#include <sys/wait.h>
#include <ucontext.h>

#include "graphics/native_gpu/nativeSafeForms.h"
#include "loader/pssrUnlock.h"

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
	if (NU::TaaWanted()) {
		NU::EffectsDraw effects;
		g_answers += NU::TakeEffectsPass(p.shader, g_ud, 0xffffu, &effects) ? 1 : 0;
	}
	if (NU::TaaWanted() && NU::CompositeDrawCount(3)) {
		uint64_t replacement = 0;
		g_answers += NU::TakeComposite(p.packet, p.shader, g_ud, 0xffffu, &boundary, &replacement) ? 1 : 0;
	}
	if (NU::FgHudlessWanted()) g_answers += NU::FgHudlessDraw(p.shader, g_ud, 0xffffu, ib) ? 1 : 0;
	g_answers += NU::FgHudlessShaderMatch(p.shader) ? 1 : 0;
	if (NU::FgHdrReplayWanted()) g_answers += NU::FgHdrUiSnapshot(p.shader, p.targets[0], 3840, 2160, 9, false, ib) ? 1 : 0;
	g_answers += NU::FgHudlessDisplayWanted(p.shader) ? 1 : 0;
}

// ---- The buffers ----
namespace SF = Libs::Graphics::NativeGpu::SafeForms;
constexpr unsigned kBuffers = 200, kSteppedBuffers = 4;
constexpr uint32_t Pkt(uint32_t op, uint32_t body, bool compute = false) { return (3u << 30u) | ((body - 1u) << 16u) | (op << 8u) | (compute ? 2u : 0u); }
std::vector<uint32_t> EmptyBuffer() { return {Pkt(0x10, 1), 0}; } // (a NOP)
std::vector<uint32_t> UnwantedBuffer(const std::vector<Pass>& passes) { // some 1,500 dwords
	std::vector<uint32_t> w;
	const auto            put = [&w](std::initializer_list<uint32_t> v) { w.insert(w.end(), v); };
	for (unsigned i = 0; w.size() < 1500; i++) {
		const Pass&    p  = passes[i];
		const uint32_t lo = static_cast<uint32_t>(p.shader >> 8u), hi = static_cast<uint32_t>(p.shader >> 40u);
		put({Pkt(0x76, 3, p.dispatch), p.dispatch ? 0x20Cu : 0x008u, lo, hi});              // its shader
		put({Pkt(0x76, 5, p.dispatch), p.dispatch ? 0x240u : 0x00Cu, i, 2, 3, 4});          // user data
		if (p.dispatch) {
			put({Pkt(0x15, 4, true), 8, 8, 1, 0x41});
			continue;
		}
		put({Pkt(0x69, 2), 0x318, static_cast<uint32_t>(p.targets[0] >> 8u)}); // CB_COLOR0_BASE
		put({Pkt(0x69, 3), 0x203, 7, i});                                       // registers that nobody keeps
		put({Pkt(0x2D, 2), 6, 2});                                              // DRAW_INDEX_AUTO
	}
	return w;
}
// One buffer from the question what to look for to its plan, as nativeShadow.cpp and nativeScanShadow.h do it. `hooks`: false for a game without a profile,
// where nothing is asked at a pass.
class Scanner {
public:
	Scanner() {
		for (const uint32_t at: {0x008u, 0x009u, 0x20Cu, 0x20Du}) sh_.set(at);
		for (uint32_t i = 0; i < 16; i++) sh_.set(0x00Cu + i).set(0x240u + i);
		for (uint32_t i = 0; i < 8; i++) context_.set(0x318u + 0xFu * i).set(0x31Cu + 0xFu * i).set(0x390u + i);
	}
	void Scan(const std::vector<uint32_t>& buffer, uint32_t also, bool hooks) {
		const uint32_t mask = NU::PassthroughHookMask() | also;
		const std::function<uint32_t(const SF::HookQuery&)> hook = [mask](const SF::HookQuery& q) {
			if ((mask & NU::kPtHookDepth) != 0) NU::PassthroughDepthNote(q.dispatch, q.shader, q.regs->ctx.data(), q.regs->sh.data());
			if ((mask & NU::kPtHookShader) != 0 && NU::PassthroughHookShader(q.shader) != NU::kPtShaderNone) return SF::kHookCut;
			if ((mask & NU::kPtHookPacket) != 0 && q.dispatch && NU::PassthroughHookPacket(q.va)) return SF::kHookCut;
			return (mask & NU::kPtHookDisplay) != 0 && !q.dispatch ? NU::PassthroughHookDisplayBits(q.cb) : 0u;
		};
		SF::Options opt;
		opt.plan          = true;
		opt.kyty_features = true;
		opt.kept_last     = true;
		opt.keep_ctx      = &context_;
		opt.keep_sh       = &sh_;
		opt.view          = [](uint64_t va, uint64_t) { return reinterpret_cast<const uint32_t*>(va); };
		if (hooks) opt.hook_cut = &hook, opt.hook_regs = &registers_;
		(void)scan_.Begin(reinterpret_cast<uint64_t>(buffer.data()), static_cast<uint32_t>(buffer.size()), std::move(opt));
		const auto& plan = scan_.Result().plan;
		g_answers += plan.items.size() != 1 || plan.refuse != SF::Refuse::None ? 1 : 0; // (all of it runs as the game wrote it, in one stretch)
	}

private:
	SF::BufferScan    scan_;
	SF::HookRegs      registers_;
	std::bitset<1024> context_, sh_;
};

// ---- The ways ----
struct Way {
	const char* name;
	const char* profile;
	const char* settings[4][2]; // of the environment
	bool        pro = false, framegen = false;
	uint32_t    scan_bound = 0, translator_bound = 0; // instructions a pass
	uint64_t    locks = 0; // of all passes
	bool        route = false; // the loader has opened PSSR on a base console
};
constexpr const char* kTableTitle = "PPSA38500-01.003.001-a8a89fac5b24.json"; // (a TAA, a last pass with a table, PSSR on the Pro console)
constexpr const char* kDepthTitle = "PPSA21564-01.019.000-869427fee21b.json"; // (its TAA reads no depth: every pass is looked at for one)
constexpr const char* kFsr3Title  = "PPSA26344-02.002.000-0c5377bb5fa7.json"; // (the game's own FSR 3)
constexpr Way         kWays[]     = {
    {"nothing_on", kTableTitle, {}, false, false, 180, 700},
    {"taa", kTableTitle, {{"KYTY_UPSCALER", "hlx_fsr4"}}, false, false, 180, 700},
    {"pssr", kTableTitle, {{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_NATIVE_PSSR", "hlx-hdr"}}, true, false, 180, 500},
    {"pssr_base", kTableTitle, {{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_NATIVE_PSSR", "hlx-hdr"}}, false, false, 180, 500, 0, true},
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
// `body` does the same `times` times, or `stepped` times for the instructions; each may take `bound` of them, and all together `locks`.
template <class F>
bool Costs(const char* way, const char* what, const F& body, unsigned times, unsigned stepped, uint32_t bound, uint64_t locks) {
	const uint64_t answers = g_answers;
	g_count                = {.on = true};
	body(times);
	g_count.on       = false;
	const Counted at = g_count;
	struct sigaction trap {}, before {};
	trap.sa_sigaction = OnTrap;
	trap.sa_flags     = SA_SIGINFO | SA_NODEFER;
	::sigaction(SIGTRAP, &trap, &before);
	StepsBegin();
	body(stepped);
	StepsEnd();
	::sigaction(SIGTRAP, &before, nullptr);
	const uint64_t each    = g_count.instructions / stepped;
	const bool     nothing = at.locks <= locks && at.allocations == 0 && at.hashes == 0 && at.reads == 0;
#if defined(__OPTIMIZE__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
	const bool short_enough = each <= bound;
#else
	const bool short_enough = true;
#endif
	std::printf("%-18s %-22s %5llu instructions (at most %u); of %u: %llu locks, %llu allocations, %llu hashes, %llu reads%s%s%s\n", way, what,
	            static_cast<unsigned long long>(each), bound, times, static_cast<unsigned long long>(at.locks), static_cast<unsigned long long>(at.allocations),
	            static_cast<unsigned long long>(at.hashes), static_cast<unsigned long long>(at.reads), nothing ? "" : "   FAILED: what nobody wants takes none",
	            g_answers == answers ? "" : "   FAILED: something was wanted", short_enough ? "" : "   FAILED: too long");
	return nothing && short_enough && g_answers == answers;
}

int Run(const Way& way) {
	g_title_id = std::string(way.profile, 9);
	g_pro_mode = way.pro;
	if (way.route) {
		static const Loader::PssrUnlock::Title   title {};
		static const Loader::PssrUnlock::Session session {.title = &title};
		Loader::PssrUnlock::g_active.store(&session);
	}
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
	const uint32_t also   = way.framegen ? static_cast<uint32_t>(NU::kPtHookDisplay) : 0u, mask = NU::PassthroughHookMask() | also;
	const auto     scan   = [&](unsigned n) {
        for (unsigned i = 0; i < n; i++) Scanned(passes[i], mask);
	};
	const auto translate = [&](unsigned n) {
        for (unsigned i = 0; i < n; i++) Translated(passes[i]);
	};
	Scanner    scanner;
	const auto empty = EmptyBuffer(), unwanted = UnwantedBuffer(passes);
	const auto buffers = [&](const std::vector<uint32_t>& buffer, bool hooks) {
		return [&scanner, &buffer, also, hooks](unsigned n) {
			for (unsigned i = 0; i < n; i++) scanner.Scan(buffer, also, hooks);
		};
	};
	scan(kPasses), translate(kPasses); // (each shader is looked at once, and the scanner has its storage)
	if (way.route) { // (a packet of the game's comes in this frame, as in each one that is played)
		NU::Boundary boundary;
		(void)NU::PssrPacket(0x1000, nullptr, 0, false, false, true, &boundary);
	}
	buffers(unwanted, true)(2), buffers(unwanted, false)(2);
	bool good = Costs(way.name, "a pass, scanned", scan, kPasses, kStepped, way.scan_bound, way.locks);
	good      = Costs(way.name, "a pass, translated", translate, kPasses, kStepped, way.translator_bound, way.locks) && good;
	good      = Costs(way.name, "an empty buffer", buffers(empty, true), kBuffers, kSteppedBuffers, 3000, 0) && good;
	good      = Costs(way.name, "a buffer", buffers(unwanted, true), kBuffers, kSteppedBuffers, 200000, way.locks) && good;
	good      = Costs(way.name, "a buffer, nothing on", buffers(unwanted, false), kBuffers, kSteppedBuffers, 130000, 0) && good;
	std::fflush(stdout);
	return good ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
	unsigned   part = 0, parts = 0, at = 0, ran = 0, bad = 0;
	char       end   = 0;
	const bool split = argc == 2 && std::sscanf(argv[1], "%u/%u%c", &part, &parts, &end) == 2;
	if (split && (part == 0 || part > parts)) Die("there is no such part");
	for (const Way& way: kWays) {
		if (argc == 3 && std::strcmp(argv[2], way.name) == 0) std::_Exit(Run(way));
		if (split ? at++ % parts != part - 1 : argc > 1 && std::strcmp(argv[1], way.name) != 0) continue;
		const pid_t child = ::fork();
		if (child == 0) Start(way);
		int status = 0;
		::waitpid(child, &status, 0);
		if (!WIFEXITED(status) || WEXITSTATUS(status) > 1) std::printf("%s: did not end\n", way.name);
		ran++;
		bad += status == 0 ? 0 : 1;
	}
	std::printf("picture_cost_tests: %u of %zu ok\n", ran - bad, std::size(kWays));
	return bad == 0 && ran != 0 ? 0 : 1;
}
