#include "libs/qssrMeasure.h"

#include "common/abi.h"
#include "common/dipRecorder.h"
#include "graphics/native_gpu/hostCallTimes.h"
#include "graphics/native_gpu/libraryMeasure.h"
#include "graphics/shader/shaderBindings.h"
#include "libs/mfsr2Parameters.h"

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

namespace Libs::QssrMeasure {
namespace {

using Graphics::NativeGpu::CommandKinds;
using Graphics::NativeGpu::CommandStretch;
using Graphics::NativeGpu::g_library_ranges;
using Graphics::NativeGpu::HostCallNow;
using Graphics::NativeGpu::LibraryRanges;
using Graphics::NativeGpu::RegisterList;
using Graphics::NativeGpu::TimeWindow;
using LibPsml::MemoryRequirements;
using LibPsml::Mfsr2::ContextParameters;
using LibPsml::Mfsr2::DispatchParameters;

constexpr double   kWindow        = 10.0; // seconds between two lines of figures
constexpr uint32_t kDispatchWords = 12288; // what a dispatch fills, always
constexpr uint32_t kContextLines  = 64;    // context sizes and creates logged at most
constexpr uint32_t kChangeLines   = 8;     // changed dispatches logged at most in a window

// The head of libSceAgc's command buffer object (agc.cpp, CommandBuffer).
struct CommandBuffer {
	const uint32_t* bottom;
	const uint32_t* top;
	const uint32_t* cursor_up;
};

// What a dispatch was asked, as numbers.
struct Image {
	uint32_t width = 0, height = 0, format = 0; // 0 x 0: none given
	bool     operator==(const Image&) const = default;
};
struct Dispatch {
	uint32_t             x = 0, y = 0, width = 0, height = 0;
	std::array<Image, 6> images {}; // as kImages
	uint32_t             encoding = 0, particle_bits = 0, flags = 0, reset = 0, sharpness = 0; // (sharpness: a float's bits, which compare even as a NaN)
	uint32_t             words = 0, code = 0;
	bool                 extended = false;
	bool                 operator==(const Dispatch&) const = default;
};
constexpr const char* kImages[] = {"output", "colour", "motion", "depth", "exposure", "particle mask"};

struct Kinds {
	enum : uint32_t { Wanted, Filling, Ready, Told };
	std::atomic<uint32_t> state {Wanted};
	CommandKinds          kinds;
	uint32_t              words = 0;
};

struct State {
	std::mutex                         mutex; // the members up to `kinds`; held for a few stores, never while something is logged
	std::array<TimeWindow, 2>          cpu;
	uint32_t                           cpu_now = 0;
	uint32_t                           calls = 0, refused = 0, unread = 0; // dispatches since the last line; those it refused; those whose commands cannot be followed
	Dispatch                           last;
	bool                               any = false;
	std::array<Dispatch, kChangeLines> changed;      // for the thread's next look
	uint32_t                           changes = 0;
	uint32_t                           shown = 0, more = 0; // changes of this window that got a line, and that did not
	Dispatch                           smallest, largest;   // of the latter, by their render size
	std::array<Kinds, 2>               kinds; // of a plain dispatch, of a reset
	std::atomic<uint32_t>              context_lines {0};
	std::array<std::array<float, 2>, 96> jitters;    // of the first dispatches of a window, in the title's order
	uint32_t                           jitter_n = 0; // (one at another render size starts them again)
	uint32_t                           jitter_w = 0, jitter_h = 0;
	volatile uint64_t*                 stamps = nullptr;
};
State& The() {
	static State* const s = new State; // (never destroyed: the title's threads and the reporter may outlive main)
	return *s;
}

enum Call : uint32_t { Size, Create, Run, SizeExtended, CreateExtended, RunExtended, CallCount };
std::array<std::atomic<uint64_t>, CallCount> g_real {};

template <typename... A>
int CallReal(Call call, A... a) {
	return reinterpret_cast<int KYTY_SYSV_ABI (*)(A...)>(g_real[call].load(std::memory_order_acquire))(a...);
}

// `extended`: the version, two numbers and a byte that the extended calls add.
void LogContext(const char* what, const ContextParameters* params, const uint32_t* extended, int code, const char* answer) {
	const uint32_t n = The().context_lines.fetch_add(1, std::memory_order_relaxed);
	if (n >= kContextLines) return;
	char more[96] = "";
	if (extended != nullptr) {
		std::snprintf(more, sizeof(more), ", extended version %u (%u, %d, %u)", extended[0], extended[1], static_cast<int>(extended[2]), extended[3] & 0xffu);
	}
	if (params != nullptr) {
		std::fprintf(stderr, "qssr measure: %s: output %ux%u, colour space %u, profile %u%s -> code 0x%x%s%s\n", what, params->width, params->height,
		             params->color_space, params->profile, more, static_cast<uint32_t>(code), answer, n + 1 == kContextLines ? " (no more of these lines)" : "");
	} else {
		std::fprintf(stderr, "qssr measure: %s: no parameters -> code 0x%x\n", what, static_cast<uint32_t>(code));
	}
}

template <Call kCall>
int KYTY_SYSV_ABI ContextSize(MemoryRequirements* out, const ContextParameters* params, const uint32_t* extended) {
	if (kCall != SizeExtended) extended = nullptr; // (the plain call has no third argument)
	const int code       = CallReal(kCall, out, params, extended);
	char      answer[128] = "";
	if (code == 0 && out != nullptr) {
		std::snprintf(answer, sizeof(answer), ", %llu bytes (%.1f MiB), alignment %llu, blocks %llu", static_cast<unsigned long long>(out->block_size),
		              static_cast<double>(out->block_size) / 1048576.0, static_cast<unsigned long long>(out->alignment),
		              static_cast<unsigned long long>(out->block_count));
	}
	LogContext("context size", params, extended, code, answer);
	return code;
}

template <Call kCall>
int KYTY_SYSV_ABI CreateContext(void** out, const ContextParameters* params, const uint32_t* extended) {
	if (kCall != CreateExtended) extended = nullptr;
	const int code       = CallReal(kCall, out, params, extended);
	char      answer[96] = "";
	if (params != nullptr && params->blocks != nullptr && params->block_count != 0) {
		std::snprintf(answer, sizeof(answer), ", given %llu block(s), the first of %llu bytes", static_cast<unsigned long long>(params->block_count),
		              static_cast<unsigned long long>(params->blocks[0].size));
	}
	LogContext("context create", params, extended, code, answer);
	return code;
}

Dispatch Describe(const DispatchParameters* params, bool extended, uint32_t words, int code) {
	Dispatch d;
	d.extended = extended;
	d.words    = words;
	d.code     = static_cast<uint32_t>(code);
	if (params == nullptr) return d;
	d.x             = params->x;
	d.y             = params->y;
	d.width         = params->width;
	d.height        = params->height;
	d.encoding      = params->encoding;
	d.particle_bits = params->particle_bits;
	d.flags         = params->flags;
	d.reset         = params->reset;
	d.sharpness     = std::bit_cast<uint32_t>(params->sharpness);
	if (code != 0) return d; // (the library did not vouch for the images)
	const uint32_t* const images[] = {params->output, params->color, params->motion, params->depth, params->exposure, params->particle_mask};
	for (size_t i = 0; i < d.images.size(); i++) {
		if (images[i] == nullptr) continue;
		Graphics::ShaderTextureResource image;
		std::memcpy(image.fields, images[i], sizeof(image.fields));
		d.images[i] = {image.Width5() + 1u, image.Height5() + 1u, static_cast<uint32_t>(image.Format())};
	}
	return d;
}

template <Call kCall>
int KYTY_SYSV_ABI RunDispatch(const void* context, CommandBuffer* commands, const DispatchParameters* params, const void* extended) {
	if (kCall != RunExtended) extended = nullptr;
	const uint32_t* const before = commands != nullptr ? commands->cursor_up : nullptr;
	const double          t0     = HostCallNow();
	const int             code   = CallReal(kCall, context, commands, params, extended);
	const double          now    = HostCallNow();

	State&                    s = The();
	std::span<const uint32_t> words;
	if (code == 0 && commands != nullptr) words = Graphics::NativeGpu::CallWords(commands->bottom, before, commands->cursor_up, kDispatchWords);
	Kinds&     kinds  = s.kinds[params != nullptr && params->reset != 0 ? 1 : 0];
	uint32_t   wanted = Kinds::Wanted;
	const bool fill   = !words.empty() && kinds.state.load(std::memory_order_relaxed) == Kinds::Wanted &&
	                  kinds.state.compare_exchange_strong(wanted, Kinds::Filling, std::memory_order_acquire);
	const CommandStretch stretch = Graphics::NativeGpu::ScanCommands(words, fill ? &kinds.kinds : nullptr);
	if (fill) {
		kinds.words = static_cast<uint32_t>(words.size());
		kinds.state.store(Kinds::Ready, std::memory_order_release);
	}
	const bool     follow = stretch.ok && stretch.last > stretch.first;
	const Dispatch d      = Describe(params, extended != nullptr, static_cast<uint32_t>(words.size()), code);

	std::lock_guard lock(s.mutex);
	s.cpu[s.cpu_now].Add(static_cast<float>((now - t0) * 1e3));
	s.calls++;
	if (code == 0 && params != nullptr) {
		if (d.width != s.jitter_w || d.height != s.jitter_h) s.jitter_n = 0;
		s.jitter_w = d.width;
		s.jitter_h = d.height;
		if (s.jitter_n < s.jitters.size()) s.jitters[s.jitter_n++] = {params->jitter[0], params->jitter[1]};
	}
	if (code != 0) {
		s.refused++;
	} else if (!follow) {
		s.unread++;
	} else if (g_library_ranges.On()) {
		const auto at = reinterpret_cast<uint64_t>(words.data());
		g_library_ranges.Note(at + 4ull * stretch.first, at + 4ull * stretch.last, now);
	}
	if (!s.any || d != s.last) {
		s.any  = true;
		s.last = d;
		if (s.shown < kChangeLines && s.changes < kChangeLines) {
			s.changed[s.changes++] = d;
			s.shown++;
		} else {
			const auto size = [](const Dispatch& of) { return static_cast<uint64_t>(of.width) * of.height; };
			if (s.more == 0 || size(d) < size(s.smallest)) s.smallest = d;
			if (s.more == 0 || size(d) > size(s.largest)) s.largest = d;
			s.more++;
		}
	}
	return code;
}

struct Function {
	const char* nid;
	const char* what;
	uint64_t    ours; // 0: it is not measured
	Call        call;
};
const Function* FunctionOf(std::string_view nid) {
	// libScePsmlMfsr2b's exports: the plain calls and the ones with extended parameters. The last four do it for several contexts at once or say more.
	static const Function functions[] = {
	    {"+f2lu7RLR8w", "context size", reinterpret_cast<uint64_t>(&ContextSize<Size>), Size},
	    {"TYJO30eBgDU", "context create", reinterpret_cast<uint64_t>(&CreateContext<Create>), Create},
	    {"PZazHznDmRk", "dispatch", reinterpret_cast<uint64_t>(&RunDispatch<Run>), Run},
	    {"uRTsFXYzZDM", "context size (extended)", reinterpret_cast<uint64_t>(&ContextSize<SizeExtended>), SizeExtended},
	    {"BUEzu5r4sfE", "context create (extended)", reinterpret_cast<uint64_t>(&CreateContext<CreateExtended>), CreateExtended},
	    {"CnQ0Rc59TBY", "dispatch (extended)", reinterpret_cast<uint64_t>(&RunDispatch<RunExtended>), RunExtended},
	    {"n3jJHuMrm-M", "context size (with more answers)", 0, CallCount},
	    {"NBONI7ZRemQ", "context size (several)", 0, CallCount},
	    {"WlcbgtlrJyY", "context size (several, extended)", 0, CallCount},
	    {"MjIThYtUI5U", "context create (several)", 0, CallCount},
	};
	for (const Function& f: functions) {
		if (nid == f.nid) return &f;
	}
	return nullptr;
}

void LogDispatch(const Dispatch& d) {
	std::string images;
	for (size_t i = 0; i < d.images.size(); i++) {
		char        text[80];
		const auto& image = d.images[i];
		if (image.width == 0) {
			std::snprintf(text, sizeof(text), ", %s none", kImages[i]);
		} else {
			std::snprintf(text, sizeof(text), ", %s %ux%u format %u", kImages[i], image.width, image.height, image.format);
		}
		images += text;
	}
	std::fprintf(stderr,
	             "qssr measure: dispatch%s: render %ux%u at %u,%u%s, encoding %u, particle bits 0x%x, flags 0x%x, sharpness %.2f, reset %u -> code 0x%x, "
	             "%u dwords of commands\n",
	             d.extended ? " (extended)" : "", d.width, d.height, d.x, d.y, d.code == 0 ? images.c_str() : "", d.encoding, d.particle_bits, d.flags,
	             static_cast<double>(std::bit_cast<float>(d.sharpness)), d.reset, d.code, d.words);
}

void LogKinds(const char* which, const Kinds& k) {
	std::string ops;
	char        text[48];
	for (size_t i = 0; i < k.kinds.ops.size(); i++) {
		if (k.kinds.ops[i] == 0) continue;
		std::snprintf(text, sizeof(text), " 0x%02zx:%u", i, k.kinds.ops[i]);
		ops += text;
	}
	for (size_t i = 0; i < k.kinds.markers.size(); i++) {
		if (k.kinds.markers[i] == 0) continue;
		std::snprintf(text, sizeof(text), " marker 0x%02zx:%u", i, k.kinds.markers[i]);
		ops += text;
	}
	std::fprintf(stderr, "qssr measure: packets of a %s dispatch (%u dwords), opcode:count:%s\n", which, k.words, ops.c_str());
	std::fprintf(stderr, "qssr measure: registers of a %s dispatch: SH%s | context%s | UCONFIG%s | past these %u\n", which,
	             RegisterList(k.kinds.sh).c_str(), RegisterList(k.kinds.context).c_str(), RegisterList(k.kinds.uconfig).c_str(), k.kinds.other);
}

// The GPU's clock in MHz, a mean of one reading a second.
class Clock {
public:
	void Read(double now) {
#if defined(__linux__)
		if (now < m_next) return;
		m_next = now + 1.0;
		char text[32];
		if (Common::DipRecorder::Recorder::ReadFile(m_fd, text, sizeof(text))) {
			m_sum += static_cast<double>(std::strtoull(text, nullptr, 10)) * 1e-6;
			m_n++;
		}
#endif
	}
	[[nodiscard]] double Take() {
		const double mean = m_n != 0 ? m_sum / m_n : 0.0;
		m_sum             = 0;
		m_n               = 0;
		return mean;
	}

private:
#if defined(__linux__)
	int m_fd = Common::DipRecorder::Recorder::OpenGpuClock();
#endif
	double   m_next = 0, m_sum = 0;
	uint32_t m_n    = 0;
};

// The dispatches of a window that got no GPU time, by reason; `unread`: those whose commands could not be followed.
std::string TakeWithoutTime(uint32_t unread) {
	static constexpr const char* kWhy[] = {"no slot", "not seen", "split", "conditional", "no barrier", "unfinished"};
	static_assert(std::size(kWhy) == LibraryRanges::LostCount);
	std::string reasons;
	uint32_t    all = 0;
	const auto  add = [&](const char* why, uint32_t n) {
		if (n == 0) return;
		reasons += std::string(all == 0 ? " (" : ", ") + why + " " + std::to_string(n);
		all += n;
	};
	add("unreadable", unread);
	for (uint32_t i = 0; i < LibraryRanges::LostCount; i++) add(kWhy[i], g_library_ranges.TakeLost(static_cast<LibraryRanges::Lost>(i)));
	return "without a GPU time: " + std::to_string(all) + reasons + (all != 0 ? ")" : "");
}

void LogWindow(State& s, double seconds, TimeWindow& gpu, double mhz) {
	uint32_t    calls = 0, refused = 0, unread = 0, more = 0;
	Dispatch    smallest, largest;
	TimeWindow* cpu = nullptr;
	std::string jitters;
	{
		std::lock_guard lock(s.mutex);
		cpu = &s.cpu[s.cpu_now];
		s.cpu_now ^= 1u; // (the calls go on in the other one)
		calls    = std::exchange(s.calls, 0u);
		refused  = std::exchange(s.refused, 0u);
		unread   = std::exchange(s.unread, 0u);
		more     = std::exchange(s.more, 0u);
		smallest = s.smallest;
		largest  = s.largest;
		s.shown  = 0;
		if (s.jitter_n != 0) jitters = std::to_string(s.jitter_w) + "x" + std::to_string(s.jitter_h) + ":";
		for (uint32_t i = 0; i < s.jitter_n; i++) {
			char text[40];
			std::snprintf(text, sizeof(text), " %.5f,%.5f", static_cast<double>(s.jitters[i][0]), static_cast<double>(s.jitters[i][1]));
			jitters += text;
		}
		s.jitter_n = 0;
	}
	if (!jitters.empty()) std::fprintf(stderr, "qssr measure: %.1f s: jitter of dispatches in a row, render %s\n", seconds, jitters.c_str());
	const auto        c = cpu->Take(), g = gpu.Take();
	const std::string without = TakeWithoutTime(unread);
	if (more != 0) {
		std::fprintf(stderr, "qssr measure: %.1f s: %u more changes of the dispatch's parameters not shown, render %ux%u to %ux%u\n", seconds, more, smallest.width,
		             smallest.height, largest.width, largest.height);
	}
	if (calls == 0 && g.n == 0) {
		uint32_t bound = 0;
		for (uint32_t i = 0; i < CallCount; i++) bound += g_real[i].load(std::memory_order_relaxed) != 0 ? 1 : 0;
		std::fprintf(stderr, "qssr measure: %.1f s: no dispatch came through; %s; from before, %s\n", seconds,
		             bound == 0 ? "the title has bound none of the library's measured functions"
		                        : "the title has bound the library's functions, but does not call dispatch now",
		             without.c_str());
		return;
	}
	std::fprintf(stderr,
	             "qssr measure: %.1f s: host time of a dispatch: n=%u median %.3f p95 %.3f max %.3f ms (steady clock round the library's call, on the title's "
	             "thread); refused %u; past the window's room %u\n",
	             seconds, c.n, c.median, c.p95, c.max, refused, c.left_out);
	if (!g_library_ranges.On()) {
		std::fprintf(stderr, "qssr measure: %.1f s: GPU time of a dispatch: none, the native GPU path is not up\n", seconds);
		return;
	}
	std::fprintf(stderr,
	             "qssr measure: %.1f s: GPU time of a dispatch: n=%u median %.3f p5 %.3f p95 %.3f max %.3f ms at %.0f MHz (mean of a reading a second, 0: not read) | "
	             "graphics ring, end-of-pipe clocks: the first behind CS_PARTIAL_FLUSH and a full barrier before its first command, the second behind CS_PARTIAL_FLUSH "
	             "after its last one, caches written back; earlier work of the ring is not in it, async compute beside it slows it unseen | %s\n",
	             seconds, g.n, g.median, g.p5, g.p95, g.max, mhz, without.c_str());
}

void Report() {
#if defined(__linux__)
	pthread_setname_np(pthread_self(), "kyty-qssr");
#endif
	State&                             s = The();
	TimeWindow                         gpu;
	Clock                              clock;
	std::array<Dispatch, kChangeLines> changed;
	double                             since = HostCallNow();
	for (;;) {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		const double now = HostCallNow();
		if (g_library_ranges.On()) g_library_ranges.Read(s.stamps, now, [&](float ms) { gpu.Add(ms); });
		clock.Read(now);
		uint32_t changes = 0;
		{
			std::lock_guard lock(s.mutex);
			changes = std::exchange(s.changes, 0u);
			std::copy_n(s.changed.begin(), changes, changed.begin());
		}
		for (uint32_t i = 0; i < changes; i++) LogDispatch(changed[i]);
		for (size_t i = 0; i < s.kinds.size(); i++) {
			if (s.kinds[i].state.load(std::memory_order_acquire) != Kinds::Ready) continue;
			LogKinds(i == 0 ? "plain" : "reset", s.kinds[i]);
			s.kinds[i].state.store(Kinds::Told, std::memory_order_relaxed);
		}
		if (now - since >= kWindow) {
			LogWindow(s, now - since, gpu, clock.Take());
			since = now;
		}
	}
}

} // namespace

bool On() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_QSSR_MEASURE");
		return v != nullptr && v[0] != '\0' && v[0] != '0';
	}();
	return on;
}

uint64_t Bind(const std::string& symbol, uint64_t vaddr) {
	[[maybe_unused]] static const bool reporting = [] { // at the title's first import: what the lines say does not depend on the GPU path
		std::fprintf(stderr, "qssr measure: on (KYTY_QSSR_MEASURE): waits for the title to call libScePsmlMfsr2b\n");
		std::thread(Report).detach();
		return true;
	}();
	const std::string_view nid = Graphics::NativeGpu::ExportOf(symbol, "PsmlMfsr2b");
	if (vaddr == 0 || nid.empty()) return vaddr;
	const Function* const f = FunctionOf(nid);
	if (f == nullptr || f->ours == 0) {
		static std::mutex            mutex;
		static std::set<std::string> told; // (every import is bound again when a module is loaded; the module has a few dozen exports)
		bool                         first = false;
		{
			std::lock_guard lock(mutex);
			first = told.emplace(nid).second;
		}
		if (first) {
			std::fprintf(stderr, "qssr measure: the title binds %s, export %.*s: not measured\n", f != nullptr ? f->what : "a function not known here",
			             static_cast<int>(nid.size()), nid.data());
		}
		return vaddr;
	}
	if (g_real[f->call].exchange(vaddr, std::memory_order_release) != vaddr) {
		std::fprintf(stderr, "qssr measure: the title binds %s: measured from here on\n", f->what);
	}
	return f->ours;
}

void Start(uint64_t stamps_va, volatile uint64_t* stamps) {
	static std::atomic<bool> started {false};
	if (started.exchange(true)) return;
	for (uint64_t i = 0; i < LibraryRanges::kStampBytes / 8u; i++) stamps[i] = 0;
	The().stamps = stamps;
	g_library_ranges.Start(stamps_va);
}

} // namespace Libs::QssrMeasure
