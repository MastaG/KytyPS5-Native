// The frame rate that the overlay shows: the real performanceOverlay.cpp, with ImGui's text caught and a clock that the test moves. What it names and this
// never calls is not linked (nativeGpu.cmake).
#include "graphics/presentation/performanceOverlay.cpp"

#include <cmath>
#include <functional>
#include <random>
#include <vector>

namespace {
std::atomic<int64_t> g_now {1000000000000000000}; // (far ahead of the real clock: a wait of the overlay's sampler never runs out)
std::string          g_text;
bool                 g_framegen = false;
int                  g_failed   = 0;

#define CHECK(x)                                                                                                                                                  \
	do {                                                                                                                                                          \
		if (!(x)) g_failed++, std::printf("PerformanceOverlayTests.cpp:%d: failed: %s (\"%s\")\n", __LINE__, #x, g_text.c_str());                                  \
	} while (false)

void Add(const char* fmt, va_list args) {
	char text[256];
	std::vsnprintf(text, sizeof(text), fmt, args);
	g_text += text;
	g_text += '|';
}
} // namespace

extern "C" int clock_gettime(clockid_t, timespec* ts) noexcept { // (steady_clock's too)
	const int64_t now = g_now.load();
	*ts               = {now / 1000000000, now % 1000000000};
	return 0;
}

namespace ImGui {
void   SetNextWindowPos(const ImVec2&, ImGuiCond, const ImVec2&) {}
void   SetNextWindowBgAlpha(float) {}
void   PushFont(ImFont*, float) {}
void   PopFont() {}
void   PushStyleVar(ImGuiStyleVar, float) {}
void   PushStyleVar(ImGuiStyleVar, const ImVec2&) {}
void   PopStyleVar(int) {}
bool   Begin(const char*, bool*, ImGuiWindowFlags) { return true; }
void   End() {}
void   SameLine(float, float) {}
ImVec2 GetWindowPos() { return {}; }
ImVec2 GetWindowSize() { return {}; }
ImVec4 ColorConvertU32ToFloat4(ImU32) { return {}; }
void   TextColored(const ImVec4&, const char* fmt, ...) {
	va_list args;
	va_start(args, fmt);
	Add(fmt, args);
	va_end(args);
}
void TextDisabled(const char* fmt, ...) {
	va_list args;
	va_start(args, fmt);
	Add(fmt, args);
	va_end(args);
}
} // namespace ImGui
namespace Common {
struct HostStatsSampler::Impl {};
HostStatsSampler::HostStatsSampler()  = default;
HostStatsSampler::~HostStatsSampler() = default;
HostStats HostStatsSampler::Sample() { return {}; }
void      HostStatsSampler::SetGpuLoadWanted(bool) {}
} // namespace Common
namespace Libs::Graphics {
ImFont* GameMenuFont() noexcept { return nullptr; }
std::string g_picture;
std::string GamePictureLine() { return g_picture; }
namespace FrameGen {
bool Runs() { return g_framegen; }
} // namespace FrameGen
uint32_t GraphicContext::GetHeapUsage(std::span<HeapUsage, VK_MAX_MEMORY_HEAPS>) const { return 0; }
} // namespace Libs::Graphics

namespace {
using namespace Libs::Graphics;
alignas(64) std::byte g_nothing[1 << 16]; // the graphics context: nothing of it is read

struct Reading {
	double fps = 0, shown = 0; // of the game, and of the display
};
// What a player reads while a game runs. `interval`: ms to the game's next flip, with `images` images on the display for each. The overlay is drawn into an
// image when that is ready, at any moment before it is shown.
struct Player {
	std::function<double(int)> interval;
	int                        images = 1;
	int                        frame  = 0;
	std::mt19937               random {3};

	static void Draw() {
		g_text.clear();
		(void)DrawPerformanceOverlay(*reinterpret_cast<const GraphicContext*>(g_nothing), {1920, 1080});
	}
	std::vector<Reading> Watch(double seconds) {
		std::vector<Reading> out;
		std::string          before = g_text;
		for (const int64_t end = g_now + static_cast<int64_t>(seconds * 1e9); g_now < end;) {
			const auto part = static_cast<int64_t>(interval(frame++) * 1e6 / images);
			for (int i = 0; i < images; i++) {
				const auto drawn = static_cast<int64_t>(random() % static_cast<uint64_t>(part));
				g_now += drawn;
				Draw();
				if (Reading r; g_text != before && std::sscanf(g_text.c_str(), "%lf FPS|%*[^|]| %lf shown", &r.fps, &r.shown) >= 1) out.push_back(r);
				before = g_text;
				g_now += part - drawn;
				PerformanceOverlayRecordPresent(0, OverlayRules::PictureKind::Real, false);
			}
			PerformanceOverlayRecordFlip(1920, 1080);
		}
		return out;
	}
	// The display alone goes on: the menu, or the overlay's own second.
	static void Stand(double seconds) {
		for (int i = 0; i < static_cast<int>(seconds * 10); i++) {
			g_now += 100000000;
			Draw();
		}
	}
};
void Start(bool framegen = false) {
	SetPerformanceOverlayMode(0);
	SetPerformanceOverlayMode(1);
	g_framegen = framegen;
	g_text.clear();
	g_now += 5000000000;
}
} // namespace

int main() {
	setvbuf(stdout, nullptr, _IOLBF, 0);
	setenv("KYTY_OVERLAY_NEW", "0", 1); // the former overlay; the new one has overlay_live_tests
	// An even game reads its rate, wherever the overlay's second falls. (Its last digit never moves, so the first text stays.)
	for (const double fps: {60.0, 59.94, 30.0, 47.3, 120.0}) {
		Start();
		Player     p {.interval = [fps](int) { return 1000 / fps; }};
		const auto seen = p.Watch(30);
		CHECK(seen.size() == 1);
		for (const auto& r: seen) CHECK(std::abs(r.fps - fps) < 0.051);
	}
	// One whose flips come up to 1.5 ms early or late at 60: no reading is a frame off.
	{
		Start();
		std::mt19937 random(7);
		double       late = 0;
		Player       p {.interval = [&](int) {
            const double was = late;
            late             = 3.0 * random() / 4294967295.0 - 1.5;
            return 1000 / 60.0 + late - was;
        }};
		const auto   seen = p.Watch(60);
		CHECK(seen.size() > 5);
		for (const auto& r: seen) CHECK(std::abs(r.fps - 60) < 0.25);
	}
	// Frame generation: what the display shows is measured the same way.
	{
		Start(true);
		Player     p {.interval = [](int) { return 1000 / 45.7; }, .images = 2};
		const auto seen = p.Watch(30);
		CHECK(!seen.empty());
		for (const auto& r: seen) CHECK(std::abs(r.fps - 45.7) < 0.051 && std::abs(r.shown - 91.4) < 0.11);
	}
	// What does not run as chosen stands behind the rate, and no generated pictures are told of then; it goes with the reason.
	{
		Start(true);
		Player p {.interval = [](int) { return 1000 / 40.0; }};
		using namespace Picture::Control;
		const auto room = [](FallbackState state, Because why) { ReportFallback("framegen_room", {.asked = "FSR 3.1.6 FG (2x)", .why = {why, "30"}, .state = state}); };
		room(FallbackState::Paused, Because::Limit);
		(void)p.Watch(5);
		CHECK(g_text.ends_with(" ms| FG paused: limit 30|") && g_text.find("shown") == std::string::npos);
		room(FallbackState::NotNeeded, Because::LimitReached);
		(void)p.Watch(5);
		CHECK(g_text.ends_with(" ms| FG not needed|"));
		room(FallbackState::Paused, Because::Limit);
		ReportFallback("upscaler", {.asked = "HLX FSR 4.1.2 Lite", .runs = {"game", "Game"}, .why = {Because::Memory}, .state = FallbackState::Paused});
		(void)p.Watch(5);
		CHECK(g_text.ends_with(" ms| FG paused: limit 30| Upscaler paused: needs memory|"));
		Picture::Control::ClearFallback("framegen_room");
		(void)p.Watch(5);
		CHECK(g_text.find("shown (FG)| Upscaler paused: needs memory|") != std::string::npos);
		Picture::Control::ClearFallback("upscaler");
		(void)p.Watch(5);
		CHECK(g_text.ends_with("shown (FG)|"));
	}
	// A game that changes its rate is followed within two readings.
	{
		Start();
		Player p {.interval = [](int i) { return i < 600 ? 1000 / 60.0 : 1000 / 30.0; }};
		CHECK(std::abs(p.Watch(20).back().fps - 30) < 0.051);
	}
	// A game that stands still: the reading in which it stopped tells of the wait too, the next is 0, and the first after it is of the new frames alone.
	for (const double part: {0.3, 0.5, 0.95}) {
		Start();
		Player p {.interval = [](int) { return 1000 / 60.0; }};
		(void)p.Watch(5 + part);
		Player::Stand(1.1);
		double fps = 0;
		CHECK(std::sscanf(g_text.c_str(), "%lf FPS", &fps) != 1 || fps < 59);
		Player::Stand(1.1);
		CHECK(g_text.starts_with("No frames for "));
		Player::Stand(7);
		CHECK(g_text == "No frames for 9 s|");
		const auto seen = p.Watch(5);
		CHECK(!seen.empty());
		for (const auto& r: seen) CHECK(std::abs(r.fps - 60) < 0.051);
	}
	// Less than a frame a second is a rate too.
	{
		Start();
		Player     p {.interval = [](int) { return 1400.0; }};
		const auto seen = p.Watch(20);
		CHECK(!seen.empty());
		for (const auto& r: seen) CHECK(r.fps < 0.75);
	}
	if (g_failed != 0) return 1;
	std::puts("PerformanceOverlayTests: ok");
	return 0;
}
