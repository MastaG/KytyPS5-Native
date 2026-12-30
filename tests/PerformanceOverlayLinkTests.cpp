// KytyLink's figures on the performance overlay: in which view what stands, that nothing of it is there without an app, and that the panel stays on the screen. The real
// performanceOverlay.cpp with the real ImGui; the machine and the app are made up. What the test does not reach is left without a definition (nativeGpu.cmake).
//   performance_overlay_link_tests [folder]   also writes pictures of all views, with and without an app, there (BMP)
#include "graphics/presentation/performanceOverlay.cpp"

#include "MenuPicture.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "imgui_internal.h"

#include <filesystem>
#include <vector>

namespace {
std::atomic<int64_t> g_now {1000000000000000000}; // (as in PerformanceOverlayTests.cpp)
std::string          g_text;
int                  g_failed = 0;
int                  g_asked  = 0; // GetFigures
ImFont*              g_font   = nullptr;

std::optional<Libs::Link::Figures> g_app;

#define CHECK(x)                                                                                                                                                  \
	do {                                                                                                                                                          \
		if (!(x)) g_failed++, std::printf("PerformanceOverlayLinkTests.cpp:%d: failed: %s\n%s\n", __LINE__, #x, g_text.c_str());                                   \
	} while (false)
} // namespace

extern "C" int clock_gettime(clockid_t, timespec* ts) noexcept { // (steady_clock's too)
	const int64_t now = g_now.load();
	*ts               = {now / 1000000000, now % 1000000000};
	return 0;
}

namespace Common {
struct HostStatsSampler::Impl {};
HostStatsSampler::HostStatsSampler()  = default;
HostStatsSampler::~HostStatsSampler() = default;
void      HostStatsSampler::SetGpuLoadWanted(bool) {}
HostStats HostStatsSampler::Sample() {
	constexpr uint64_t GIB = 1ull << 30u;
	HostStats          s;
	s.logical_cores       = 12;
	s.process_cpu_percent = 41;
	s.system_cpu_percent  = 47;
	s.core_percent        = {61, 40, 55, 38, 47, 52, 44, 39, 58, 41, 36, 50};
	s.cpu_temp_c          = 63;
	s.thread_count        = 118;
	s.busiest_threads     = {{"GPU", 64}, {"Present", 21}, {"Main", 48}, {"Job 0", 33}, {"Job 1", 31}};
	s.context_switches_per_s = 41000;
	s.page_faults_per_s      = 120;
	s.process_memory = s.process_resident = 9 * GIB;
	s.process_file_backed                 = GIB;
	s.process_virtual                     = 80 * GIB;
	s.system_memory_used                  = 13 * GIB;
	s.system_memory_total                 = 15 * GIB;
	s.system_cached = s.system_free = GIB;
	s.swap_used                     = GIB;
	s.swap_total                    = 16 * GIB;
	s.memory_stall_percent          = 0.1;
	s.gpu_percent                   = 71;
	s.gpu_temp_c                    = 66;
	s.gpu_clock_mhz                 = 2000;
	s.gpu_power_w                   = 118;
	return s;
}
} // namespace Common
namespace Libs::Graphics {
ImFont*                 GameMenuFont() noexcept { return g_font; }
const RunningTitleInfo& RunningTitle() noexcept {
	static const RunningTitleInfo title {"A title of this name", "PPSA00000", "01.000"};
	return title;
}
std::string ClockNow() { return "21:47"; }
std::string GamePictureLine() { return "1440p → HLX FSR 4.1.2 Lite → 2160p"; } // as wide as it gets, beside the link's
namespace FrameGen {
bool Runs() { return false; }
} // namespace FrameGen
uint32_t GraphicContext::GetHeapUsage(std::span<HeapUsage, VK_MAX_MEMORY_HEAPS>) const { return 0; }
} // namespace Libs::Graphics
namespace Libs::VideoOut::Vrr {
bool Active() { return false; }
} // namespace Libs::VideoOut::Vrr
namespace Libs::LibKernel::Memory {
DebugStats GetDebugStats() { return {}; }
} // namespace Libs::LibKernel::Memory
namespace Libs::Link {
std::optional<Figures> GetFigures() {
	g_asked++;
	return g_app;
}
} // namespace Libs::Link

namespace {
using namespace Libs::Graphics;
using Libs::Link::Figures;
using Libs::Link::Times;
alignas(64) std::byte g_nothing[1 << 16]; // the graphics context: next to nothing of it is read

constexpr ImU32 GROUND = IM_COL32(70, 96, 120, 255);
struct Panel {
	ImVec2 at, size;
	long   coloured = 0; // corners of what is drawn in the colour of a fault
};

Panel Draw(int width, int height, const std::string& save = {}) {
	auto& io       = ImGui::GetIO();
	io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
	Panel panel;
	for (int i = 0; i < 3; i++) { // (its size is that of what it had in the frame before)
		ImGui::NewFrame();
		ImGui::LogBegin(ImGuiLogFlags_OutputBuffer, 99);
		(void)DrawPerformanceOverlay(*reinterpret_cast<const GraphicContext*>(g_nothing), {static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
		g_text = ImGui::GetCurrentContext()->LogBuffer.c_str();
		ImGui::LogFinish();
		ImGui::Render();
		if (i < 2) MenuPicture textures(1, 1, 0);
	}
	if (const auto* window = ImGui::FindWindowByName("##kyty_performance_overlay"); window != nullptr) {
		panel.at   = window->Pos;
		panel.size = window->Size;
	}
	for (const auto* list: ImGui::GetDrawData()->CmdLists) {
		panel.coloured += std::count_if(list->VtxBuffer.begin(), list->VtxBuffer.end(), [](const ImDrawVert& v) { return v.col == MEDIUM || v.col == BAD; });
	}
	MenuPicture drawn(width, height, GROUND);
	if (!save.empty()) CHECK(drawn.Save(save));
	return panel;
}
// The title goes on at 60 for some seconds, and the overlay with it. `ms`: how long a frame takes.
void Seconds(int count, double ms = 1000 / 60.0) {
	for (const int64_t end = g_now + count * 1000000000ll; g_now < end;) {
		g_now += static_cast<int64_t>(ms * 1e6);
		PerformanceOverlayRecordFlip(3840, 2160);
		if (g_now % 100000000 < static_cast<int64_t>(ms * 1e6)) {
			ImGui::NewFrame();
			(void)DrawPerformanceOverlay(*reinterpret_cast<const GraphicContext*>(g_nothing), {1920, 1080});
			ImGui::Render();
			MenuPicture textures(1, 1, 0);
		}
	}
}
void App(std::optional<Figures> app) {
	g_app = std::move(app);
	Libs::Vr::g_link_revision++;
}
bool Has(const char* what) { return g_text.find(what) != std::string::npos; }

constexpr int DETAILS = 5; // the developer's
void Show(int mode) {
	SetPerformanceOverlayMode(0);
	SetPerformanceOverlayMode(mode == DETAILS ? 4 : mode);
	if (mode == DETAILS) TogglePerformanceOverlayDetails();
	usleep(30000); // (the machine is looked at by a thread of its own)
	Seconds(3);
}

Figures Well() {
	Figures f {.input = Times {8400, 17900}, .encode = Times {1900, 2600}, .network = Times {10800, 12100}, .display = Times {3300, 8100}, .total = Times {16100, 21700}, .kbit = 118400,
	           .quality = 100, .dropped_in_all = {.lost = 3, .late = 1}, .spare_in_all = 12, .longest_gap_us = 17100, .width = 3840, .height = 2160, .shown = 60, .app_says = true};
	std::snprintf(f.reason.data(), f.reason.size(), "120 Mbit/s, as asked");
	return f;
}
Figures Badly() {
	Figures f         = Well();
	f.input           = Times {19400, 61000};
	f.network         = Times {38200, 97000};
	f.total           = Times {61400, 143000};
	f.kbit            = 41300;
	f.quality         = 34;
	f.short_of        = Figures::Short::Network;
	f.dropped         = {.left_out = 4, .lost = 3, .late = 1};
	f.dropped_in_all  = {.uncoded = 2, .left_out = 131, .crowded = 3, .lost = 57, .late = 9};
	f.damaged         = 6;
	f.longest_gap_us  = 84000;
	f.sound_gaps      = 2;
	f.shown           = 52;
	std::snprintf(f.reason.data(), f.reason.size(), "asked 120 Mbit/s, running 41 with pictures left out: the network gives 44 while a picture goes out");
	return f;
}
Figures InVr() {
	Figures f = Well();
	f.width   = 4800;
	f.height  = 2040;
	f.headset = Figures::Headset {.per_second = 120, .pose = Times {41200, 52800}};
	return f;
}
// Whatever comes, also from an app that says nonsense.
Figures Endless() {
	const Times most {5000000, 60000000};
	Figures     f = InVr();
	f.input = f.encode = f.network = f.display = f.total = f.headset->pose = most;
	f.kbit = 4000000000u;
	f.dropped        = {.uncoded = 1000000, .left_out = 1000000, .crowded = 1000000, .lost = 1000000, .late = 1000000};
	f.dropped_in_all = {.uncoded = 1000000000, .left_out = 1000000000, .crowded = 1000000000, .lost = 1000000000, .late = 1000000000};
	f.spare = f.damaged = f.sound_gaps = f.shown = 1000000;
	f.spare_in_all                               = 1000000000;
	f.longest_gap_us                             = 60000000;
	f.quality                                    = 1;
	f.headset->per_second                        = 1000000;
	f.reason.fill('W');
	f.reason.back() = '\0';
	return f;
}
} // namespace

int main(int argc, char** argv) {
	setvbuf(stdout, nullptr, _IOLBF, 0);
	setenv("KYTY_OVERLAY_NEW", "0", 1); // the former overlay; the new one has overlay_live_tests
	const std::string folder = argc > 1 ? argv[1] : "";
	static Common::Subsystems subsystems;
	Common::InitializeThreads();
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	ImGui::CreateContext();
	auto& io       = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = {1920.0f, 1080.0f};
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	for (const char* path: {"/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"}) {
		if (std::filesystem::exists(path) && g_font == nullptr) g_font = io.Fonts->AddFontFromFileTTF(path);
	}
	std::printf("PerformanceOverlayLinkTests: with %s\n", g_font != nullptr ? "the menu's font" : "ImGui's own font");

	const char* const names[] = {"", "fps", "bar", "compact", "full", "details"};
	for (const int mode: {1, 2, 3, 4, DETAILS}) {
		const auto file = [&](const char* app, int height) { return folder.empty() ? std::string() : folder + "/" + names[mode] + "-" + app + "-" + std::to_string(height) + ".bmp"; };
		// Nobody is there: not a word, and nobody is asked more than once a second.
		App({});
		g_asked = 0;
		Show(mode);
		const auto alone = Draw(1920, 1080, file("no-app", 1080));
		const auto text  = g_text;
		CHECK(!Has("Link") && !Has("Limit") && !Has("Encode") && g_asked <= (mode == 1 ? 0 : 5));
		CHECK(alone.size.y > 0);
		(void)Draw(1280, 720, file("no-app", 720));
		// An app, and all is well: it has no colour.
		App(Well());
		Seconds(3);
		const auto well = Draw(1920, 1080, file("app", 1080));
		if (mode == 1) {
			CHECK(g_text == text && g_asked == 0);
			continue;
		}
		CHECK(Has("16 ms") || Has("16.1 ms"));
		CHECK(well.coloured == alone.coloured && Has("Limit | - |") == (mode >= 4) && !Has("Network\n"));
		CHECK((mode == 2) == (well.size.y == alone.size.y));
		switch (mode) {
			case 2: CHECK(Has("Link") && !Has("Mbit") && !Has("KytyLink")); break;
			case 3: CHECK(Has("Link") && Has("118 Mbit/s") && !Has("dropped") && !Has("KytyLink")); break;
			case 4:
				for (const char* row: {"KytyLink", "Input", "8.4 ms", "Encode", "1.9 ms", "Network", "10.8 ms", "Display", "3.3 ms", "Total", "Bitrate", "118 Mbit/s", "Quality", "100%", "Dropped",
				                       "Longest gap", "17 ms", "Limit"}) {
					CHECK(Has(row));
				}
				CHECK(!Has("Head pose") && !Has("Sound gaps") && !Has("worst 1"));
				break;
			default: CHECK(Has("KytyLink") && Has("worst 21.7") && Has("3840x2160") && Has("120 Mbit/s, as asked") && Has("not coded") && Has("(4 total)") && Has("Above its rate") && !Has("Head pose"));
		}
		const auto inside = [&](const char* what, int width, int height, const Panel& p) {
			const bool ok = p.at.x >= 0 && p.at.y >= 0 && p.at.x + p.size.x <= static_cast<float>(width) && p.at.y + p.size.y <= static_cast<float>(height);
			std::printf("  %-8s %-7s %4d: %4.0f x %4.0f at %4.0f, %3.0f%s\n", names[mode], what, height, p.size.x, p.size.y, p.at.x, p.at.y, ok ? "" : "  NOT ON THE SCREEN");
			CHECK(ok);
		};
		inside("app", 1920, 1080, well);
		inside("app", 1280, 720, Draw(1280, 720, file("app", 720)));
		// In VR.
		App(InVr());
		Seconds(2);
		inside("vr", 1920, 1080, Draw(1920, 1080, file("vr", 1080)));
		CHECK((mode >= 4) == Has("Head pose") && (mode >= 4) == Has("120 FPS, game 60"));
		inside("vr", 1280, 720, Draw(1280, 720, file("vr", 720)));
		// The network is weak: what is wrong has a colour, and the word is there at once.
		App(Badly());
		Seconds(2);
		const auto badly = Draw(1920, 1080, file("weak", 1080));
		CHECK(badly.coloured > well.coloured + 30 && Has("Network"));
		CHECK(mode == 2 || Has(mode == 3 ? "8 dropped" : "Sound gaps"));
		inside("weak", 1920, 1080, badly);
		inside("weak", 1280, 720, Draw(1280, 720, file("weak", 720)));
		App(Endless());
		Seconds(2);
		inside("endless", 1920, 1080, Draw(1920, 1080));
		inside("endless", 1280, 720, Draw(1280, 720));
		// One that does not tell its part.
		Figures old = Well();
		old.display = old.total = std::nullopt;
		old.longest_gap_us = old.shown = 0;
		old.app_says                   = false;
		App(old);
		Seconds(7);
		(void)Draw(1920, 1080);
		CHECK(Has("Link") && Has("-") && !Has("0.0 ms"));
		// It goes, and with it all of that, at the next picture and not only after a second.
		App({});
		CHECK(Draw(1920, 1080).size.y == alone.size.y && !Has("Link") && !Has("Limit"));
	}
	if (g_failed != 0) return 1;
	std::puts("PerformanceOverlayLinkTests: ok");
	return 0;
}
