// The performance overlay while a title runs (graphics/presentation/overlayLive.h), behind its door in performanceOverlay.cpp: from threads of its own as in Kyty, in real
// time, with a made-up machine. What it says comes from TextOf; how it looks is tested in OverlayPictureTests.cpp. Under five seconds.
#include "graphics/presentation/overlayLive.cpp"
#include "graphics/presentation/performanceOverlay.cpp"

#include <unistd.h>
#include <string>
#include <iterator>
#include <fstream>
#include <filesystem>
#include <cmath>

using namespace Libs;
using namespace Libs::Graphics;
using OverlayRules::PictureKind;

namespace {

std::atomic<int>    g_failed {0}, g_samples {0};
std::atomic<bool>   g_menu {false}, g_link {false};
std::string         g_line;

#define CHECK(x)                                                                                                                 \
	do {                                                                                                                         \
		if (!(x)) g_failed++, std::printf("OverlayLiveTests.cpp:%d: failed: %s (\"%s\")\n", __LINE__, #x, g_line.c_str());        \
	} while (false)

bool Has(const char* part) { return g_line.find(part) != std::string::npos; }

void Sleep(double ms) { std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms)); }

} // namespace

// ---- The machine, and the rest of Kyty
const char* KytyBuildInfo() { return "v1 \xc2\xb7 1a2b3c4d5 \xc2\xb7 built now"; }
namespace Common {
struct HostStatsSampler::Impl {};
HostStatsSampler::HostStatsSampler()  = default;
HostStatsSampler::~HostStatsSampler() = default;
HostStats HostStatsSampler::Sample() {
	g_samples++;
	HostStats s;
	s.gpu_percent = 80, s.gpu_temp_c = 78, s.gpu_clock_mhz = 1963, s.cpu_temp_c = 77, s.system_cpu_percent = 58;
	s.system_memory_total = 16ull << 30, s.system_memory_used = 14ull << 30;
	s.busiest_threads.push_back({"x", 61});
	s.core_percent = {71, 12}, s.process_resident = 3ull << 30;
	s.disk_read_per_s = g_samples == 1 ? 9e8 : 3e8; // (the first is the most)
	return s;
}
void HostStatsSampler::SetGpuLoadWanted(bool) {}
} // namespace Common
namespace Picture {
double MonoSec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
namespace Memory {
SystemMemory ReadSystemMemory(bool with_gpu) { return {.available = 2000, .gpu = with_gpu ? 10240 : -1, .gpu_limit = with_gpu ? 14336 : -1}; }
} // namespace Memory
} // namespace Picture
namespace Config {
uint32_t GetVblankFrequency() { return 60; }
} // namespace Config
namespace Libs::VideoOut::Vrr {
uint32_t DisplayHz() { return 120; }
uint32_t FrameLimit() { return 0; }
bool     InUseOnDisplay() { return true; }
double   PictureHz() { return 120; }
} // namespace Libs::VideoOut::Vrr
namespace Libs::Link {
std::optional<Figures> GetFigures() {
	if (!g_link) return std::nullopt;
	Figures f;
	f.total = Times {24200, 31000};
	f.kbit  = 118000;
	return f;
}
} // namespace Libs::Link
namespace Picture::Run {
Control::FrameGenMode FrameGen() { return Control::FrameGenMode::Fsr3; }
FrameGen::Machine     FrameGenNow() { return {FrameGen::State::Running}; }
float                 UpscalerMs() { return 2.4F; }
std::string           GameUpscalerLabel() { return "TAA (game)"; }
bool                  PssrRoute() { return false; }
} // namespace Picture::Run
static bool g_fkat = false;
namespace Libs::Graphics::Fkat {
bool On() { return g_fkat; }
} // namespace Libs::Graphics::Fkat
namespace Libs::Graphics {
std::optional<OverlayRules::Heat::Limits> AskGovernor() { return OverlayRules::Heat::Limits {90, 85, 1963}; }
bool        GameMenuOpen() noexcept { return g_menu; }
ImFont*     GameMenuFont() noexcept { return nullptr; }
std::string ClockNow() { return "21:14"; }
const RunningTitleInfo& RunningTitle() noexcept {
	static const RunningTitleInfo title {"", "PPSA00000", "01.000"};
	return title;
}
std::optional<OverlayLive::PictureNow> GameOverlayPicture() {
	return OverlayLive::PictureNow {.render_h = 1440, .up_to = true, .upscaler = "FSR 4 Lite", .output_h = 2160, .feature = {.name = "FSR 4", .state = {}, .reason = {}, .instead = {}}};
}
} // namespace Libs::Graphics

int main() {
	unsetenv("KYTY_OVERLAY_NEW"); // the new overlay is the one that comes without a word
	setenv("KYTY_OVERLAY_LEVEL", "bar", 1);
	setenv("KYTY_OVERLAY_SCALE", "100", 1);
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	auto& io       = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	io.DisplaySize = {1920, 1080};

	PerformanceOverlayRecordPresent(Picture::MonoSec(), PictureKind::Real, false); // (nothing before it is shown)
	CHECK(!PerformanceOverlayEnabled() && PerformanceOverlayModes() == 6);
	StartPerformanceOverlay();
	CHECK(PerformanceOverlayMode() == static_cast<int>(OverlayRules::Level::Bar));

	alignas(16) static char nothing[64] {};
	const auto              draw = [&] {
		ImGui::NewFrame();
		const auto edges = DrawPerformanceOverlay(*reinterpret_cast<const GraphicContext*>(nothing), {1920, 1080});
		ImGui::Render();
		if (PerformanceOverlayEnabled()) {
			auto&            fed = OverlayLive::TheFed();
			std::scoped_lock lock(fed.mutex);
			OverlayLive::OfNow(fed, fed.Ms(Picture::MonoSec())); // (as Draw does: the machine may have been measured since)
			g_line = OverlayRules::TextOf(OverlayRules::Head(fed.judge, fed.figures, static_cast<OverlayRules::Level>(PerformanceOverlayMode()), {}));
		}
		return edges;
	};

	// The title flips from a thread of its own, 40 a second; each frame is shown, and a generated one after it.
	std::atomic<bool> run {true};
	std::thread       title([&] {
		for (auto next = std::chrono::steady_clock::now(); run; next += std::chrono::milliseconds(25)) {
			std::this_thread::sleep_until(next);
			PerformanceOverlayRecordFlip(1920, 1080);
		}
	});
	const auto play = [&](double ms, bool generated) {
		const double end = Picture::MonoSec() + ms / 1000;
		for (auto next = std::chrono::steady_clock::now(); Picture::MonoSec() < end; next += std::chrono::milliseconds(25)) {
			std::this_thread::sleep_until(next);
			PerformanceOverlayRecordPresent(Picture::MonoSec(), PictureKind::Real, true);
			PerformanceOverlayRecordPresent(Picture::MonoSec(), std::nullopt, true); // (shown again: counts for nothing)
			(void)draw();
			if (generated) {
				std::this_thread::sleep_until(next + std::chrono::microseconds(12500));
				PerformanceOverlayRecordPresent(Picture::MonoSec(), PictureKind::Generated, true);
				(void)draw();
			}
		}
	};
	play(2300, true);
	CHECK((Has("40 fps") || Has("39 fps")) && (Has("+40") || Has("+39") || Has("+41")));
	CHECK(Has("FSR 4 \xc2\xb7 FG 2x") && Has("GPU 80 %") && Has("78 \xc2\xb0""C") && Has("CPU 58 %") && Has("Free 2.0 GB") && Has("21:14") && !Has("Link"));
	const auto corner = draw();
	CHECK(corner.right > 500 && corner.right < 1700 && corner.bottom > 20 && corner.bottom < 50 && corner.Above(1800) == 0 && corner.Above(100) == corner.bottom);
	// The one for an app that hangs it at a hand: below all else, into the list that it is given, and the display keeps its own. The scale is how wide it hangs there, not how many pixels it has.
	for (const auto& [level, percent]: {std::pair {OverlayRules::Level::Fps, 100}, {OverlayRules::Level::Line, 200}, {OverlayRules::Level::Bar, 75}, {OverlayRules::Level::Panel, 100}, {OverlayRules::Level::Full, 150}}) {
		ImGui::NewFrame();
		ImDrawList list(ImGui::GetDrawListSharedData());
		const int  others = ImGui::GetBackgroundDrawList()->VtxBuffer.Size;
		const auto at     = OverlayLive::DrawDocked(list, {1920, 1080}, level, percent, OverlayRules::DOCK_MM, 1080);
		CHECK(at.x == 0 && at.y == 1080 && at.height <= std::ceil(OverlayRules::DockRoom(level)) && at.width > OverlayRules::DockSizeOf(level).width * OverlayRules::DOCK_SCALE);
		CHECK(std::abs(at.width_mm - (OverlayRules::DockSizeOf(level).width + 2 * OverlayRules::Arranged::DOCKED_AT) * OverlayRules::DOCK_MM * static_cast<float>(percent) / 100) < 1);
		CHECK(ImGui::GetBackgroundDrawList()->VtxBuffer.Size == others);
		CHECK(std::ranges::all_of(list.VtxBuffer, [&](const ImDrawVert& v) { return v.pos.y >= at.y && v.pos.y <= at.y + at.height && v.pos.x >= at.x && v.pos.x <= at.x + at.width; }));
		CHECK(!list.CmdBuffer.empty() && std::ranges::all_of(list.CmdBuffer, [&](const ImDrawCmd& c) { return c.ClipRect.y == at.y && c.ClipRect.w == at.y + at.height; }));
		// Its letters too: each is a piece of the font's picture, four points, and all else is one white point of it or a line's.
		const auto blank = ImGui::GetIO().Fonts->TexUvWhitePixel;
		int        letters = 0;
		for (int i = 0; i + 3 < list.VtxBuffer.Size; i++) {
			const ImDrawVert *v = list.VtxBuffer.Data + i;
			letters += v[0].uv.x != blank.x && v[0].uv.x < v[1].uv.x && v[1].uv.y < v[2].uv.y && v[0].pos.y == v[1].pos.y && v[2].pos.y - v[0].pos.y > 4 && v[0].pos.x == v[3].pos.x;
		}
		CHECK(letters >= (level == OverlayRules::Level::Fps ? 6 : level < OverlayRules::Level::Panel ? 10 : 60));
		ImGui::Render();
		const auto after = draw();
		CHECK(after.right == corner.right && after.bottom == corner.bottom && PerformanceOverlayMode() == static_cast<int>(OverlayRules::Level::Bar));
	}
	// The graph moves 15 times a second. In between nothing does: the display's own image of the overlay is not drawn anew.
	const auto painted = [&draw] {
		(void)draw();
		uint64_t hash = 0;
		for (const auto* list: ImGui::GetDrawData()->CmdLists) {
			for (const auto& v: list->VtxBuffer) {
				hash = hash * 1000003 + std::hash<float>()(v.pos.x) + 3 * std::hash<float>()(v.pos.y) + v.col;
			}
		}
		return hash;
	};
	int moves = 0;
	const double from = Picture::MonoSec();
	for (uint64_t last = painted(); Picture::MonoSec() < from + 0.8;) {
		PerformanceOverlayRecordPresent(Picture::MonoSec(), PictureKind::Real, true);
		moves += std::exchange(last, painted()) != last ? 1 : 0;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	std::fprintf(stderr, "the graph moved %d times in 0.8 s\n", moves);
	CHECK(moves >= 6 && moves <= 14);

	// Another scale is there with the next picture, not with the next refresh.
	const auto asked = PerformanceOverlayRevision();
	SetPerformanceOverlayScale(200);
	CHECK(PerformanceOverlayRevision() > asked);
	const auto twice = draw();
	CHECK(PerformanceOverlayScale() == 200 && twice.right > corner.right && std::abs(twice.bottom - corner.bottom * 2) < 3);
	SetPerformanceOverlayScale(100);
	SetPerformanceOverlayPosition(OverlayRules::Position::TopRight);
	const auto over = draw(); // (what else is in that corner goes below it)
	CHECK(over.right == 1920 && over.bottom == corner.bottom && over.Above(1800) == over.bottom);
	SetPerformanceOverlayPosition(OverlayRules::Position::BottomRight);
	CHECK(draw().Above(1800) == 0 && draw().bottom == 0);
	SetPerformanceOverlayPosition(OverlayRules::Position::TopLeft);
	g_fkat = true; // (its marks are over the overlay)
	SetPerformanceOverlayPosition(OverlayRules::Position::TopRight);
	CHECK(std::abs(draw().bottom - (over.bottom + 60 - OverlayRules::Arranged::EDGE * OverlayRules::SizeOf(100, false))) <= 1);
	g_fkat = false;
	SetPerformanceOverlayPosition(OverlayRules::Position::TopLeft);
	CHECK(draw().bottom == over.bottom);
	CHECK(OverlayRules::PositionOfKey(nullptr) == OverlayRules::Position::TopLeft && OverlayRules::PositionOfKey("middle") == OverlayRules::Position::TopLeft);
	for (int i = 0; i < OverlayRules::POSITIONS; i++) {
		const auto position = static_cast<OverlayRules::Position>(i);
		CHECK(OverlayRules::PositionOfKey(OverlayRules::PositionKey(position)) == position);
	}
	// In a headset: the same, and the hands and sleeves, which the display does not have.
	for (int i = 0; i < OverlayRules::VR_POSITIONS; i++) {
		const auto position = static_cast<OverlayRules::Position>(i);
		CHECK(OverlayRules::VrPositionOfKey(OverlayRules::PositionKey(position)) == position && OverlayRules::OnArm(position) == (i >= OverlayRules::POSITIONS));
		CHECK(i < OverlayRules::POSITIONS || (OverlayRules::PositionOfKey(OverlayRules::PositionKey(position)) == OverlayRules::Position::TopLeft && !OverlayRules::AtBottom(position)));
	}
	CHECK(!OverlayRules::VrPositionOfKey(nullptr) && !OverlayRules::VrPositionOfKey("") && !OverlayRules::VrPositionOfKey("middle"));
	const auto changed = PerformanceOverlayRevision();
	CHECK(!PerformanceOverlayVrPosition());
	SetPerformanceOverlayVrPosition(OverlayRules::Position::LeftSleeve);
	CHECK(PerformanceOverlayVrPosition() == OverlayRules::Position::LeftSleeve && PerformanceOverlayPosition() == OverlayRules::Position::TopLeft && PerformanceOverlayRevision() > changed);
	SetPerformanceOverlayVrPosition(std::nullopt);
	CHECK(OverlayRules::ScaleOfKey(nullptr) == 100 && OverlayRules::ScaleOfKey("200") == 200 && OverlayRules::ScaleOfKey("60") == 100 && OverlayRules::ScaleOfKey("") == 100);

	{
		std::scoped_lock lock(OverlayLive::TheFed().mutex);
		const auto&      f = OverlayLive::TheFed().figures;
		CHECK(f.game_upscaler == "TAA (game)" && f.read_mb == 300 && f.read_mb_most == 900 && f.upscaler_ms > 2.3 && f.upscaler_ms < 2.5);
	}

	// An app comes; the menu is opened, and that the title stands then is no trouble.
	PerformanceOverlayRecordPresent(Picture::MonoSec(), PictureKind::Real, true); // (no generated one waits to be counted afterwards)
	g_link = g_menu = true;
	run             = false;
	title.join();
	const auto before = PerformanceOverlayRevision();
	Sleep(1300);
	CHECK(PerformanceOverlayRevision() > before); // (nobody presents: it asks)
	(void)draw();
	CHECK(!Has("\xe2\x96\xb2") && Has("Link 24 ms"));
	// Nor is it while a menu of the system lies over it at the app.
	g_menu = false;
	Sleep(300);
	play(500, true);
	MenuPause::g_covered_there = true;
	Sleep(1300);
	(void)draw();
	CHECK(!Has("\xe2\x96\xb2") && Has("Link 24 ms"));
	g_menu                     = true;
	MenuPause::g_covered_there = false;

	// What F2 and Shift+F2 choose is there at the next start, in every game; the level that F2 brings back as well.
	{
		const auto folder = std::filesystem::temp_directory_path() / ("overlay-live-" + std::to_string(getpid()));
		std::filesystem::create_directories(folder / "menu");
		setenv("KYTY_MENU_SETTINGS", (folder / "menu" / "PPSA00000").c_str(), 1);
		std::ofstream(folder / "env-default") << "KYTY_MENU_PAUSE=0\n";
		const auto kept = [&folder] {
			std::ifstream in(folder / "env-default");
			return std::string {std::istreambuf_iterator<char>(in), {}};
		};
		const auto start = [](const char* level, const char* f2) {
			SetPerformanceOverlayMode(4);
			SetPerformanceOverlayMode(0);
			level != nullptr ? setenv("KYTY_OVERLAY_LEVEL", level, 1) : unsetenv("KYTY_OVERLAY_LEVEL");
			f2 != nullptr ? setenv("KYTY_OVERLAY_F2", f2, 1) : unsetenv("KYTY_OVERLAY_F2");
			StartPerformanceOverlay();
		};
		const std::string own = "KYTY_MENU_PAUSE=0\n";
		TogglePerformanceOverlay();
		CHECK(PerformanceOverlayMode() == 0 && kept() == own + "KYTY_OVERLAY_F2=bar\n");
		start(nullptr, "bar");
		CHECK(PerformanceOverlayMode() == 0);
		TogglePerformanceOverlay();
		CHECK(PerformanceOverlayMode() == 3 && kept() == own + "KYTY_OVERLAY_LEVEL=bar\n");
		TogglePerformanceOverlayDetails();
		CHECK(kept() == own + "KYTY_OVERLAY_LEVEL=full\n");
		start("full", nullptr);
		CHECK(PerformanceOverlayMode() == 5);
		start(nullptr, nullptr); // never chosen: F2 has the panel, which needs no line when off
		TogglePerformanceOverlay();
		CHECK(PerformanceOverlayMode() == 4 && kept() == own + "KYTY_OVERLAY_LEVEL=panel\n");
		TogglePerformanceOverlay();
		CHECK(kept() == own);
		setenv("KYTY_EVERY_GAME_OVERRIDDEN", "KYTY_OVERLAY_LEVEL", 1); // this game has its own
		TogglePerformanceOverlay();
		CHECK(PerformanceOverlayMode() == 4 && kept() == own);
		unsetenv("KYTY_EVERY_GAME_OVERRIDDEN");
		start("bar", nullptr);
		CHECK(PerformanceOverlayMode() == 3);
		// In a headset the level and the scale are as on the display until others are chosen there. Those are the headset's alone, now and at the next start.
		const auto headset = [](bool there) {
			Vr::g_headset_app = there ? Vr::HeadsetApp::ForArm : Vr::HeadsetApp::None;
			Vr::HeadsetAppChanged(true);
		};
		SetPerformanceOverlayScale(150);
		const auto flat = [] { return PerformanceOverlayMode() == 3 && PerformanceOverlayScale() == 150 && !PerformanceOverlayInHeadset(); };
		headset(true);
		CHECK(PerformanceOverlayInHeadset() && PerformanceOverlayMode() == 3 && PerformanceOverlayScale() == 150);
		SetPerformanceOverlayMode(4);
		KeepPerformanceOverlay();
		SetPerformanceOverlayScale(75);
		CHECK(kept() == own + "KYTY_OVERLAY_LEVEL_VR=panel\n");
		headset(false);
		CHECK(flat());
		headset(true);
		CHECK(PerformanceOverlayMode() == 4 && PerformanceOverlayScale() == 75);
		Vr::HeadsetAppChanged(false); // (switched off in the menu)
		CHECK(flat());
		Vr::HeadsetAppChanged(true);
		TogglePerformanceOverlay(); // off there, and on again with the level of there
		CHECK(PerformanceOverlayMode() == 0 && kept() == own + "KYTY_OVERLAY_LEVEL_VR=off\n");
		headset(false);
		CHECK(flat());
		headset(true);
		CHECK(PerformanceOverlayMode() == 0);
		PerformanceOverlayLevelAsOnTv();
		PerformanceOverlayScaleAsOnTv();
		CHECK(PerformanceOverlayMode() == 3 && PerformanceOverlayScale() == 150 && kept() == own);
		headset(false);
		CHECK(flat());
		// Off on the display, and seen in the headset from the start; F2 has the display's level afterwards.
		setenv("KYTY_OVERLAY_LEVEL_VR", "line", 1);
		setenv("KYTY_OVERLAY_SCALE_VR", "100", 1);
		start(nullptr, "bar");
		CHECK(PerformanceOverlayMode() == 0);
		headset(true);
		CHECK(PerformanceOverlayMode() == 2 && PerformanceOverlayEnabled() && PerformanceOverlayScale() == 100);
		headset(false);
		CHECK(PerformanceOverlayMode() == 0 && !PerformanceOverlayEnabled());
		TogglePerformanceOverlay();
		CHECK(PerformanceOverlayMode() == 3 && kept() == own + "KYTY_OVERLAY_LEVEL=bar\n");
		unsetenv("KYTY_OVERLAY_LEVEL_VR");
		unsetenv("KYTY_OVERLAY_SCALE_VR");
		start("bar", nullptr);
		unsetenv("KYTY_MENU_SETTINGS");
		std::filesystem::remove_all(folder);
		g_line.clear();
		for (int i = 0; i < 100 && !Has("GPU"); i++) { // (the first figures after a start)
			Sleep(50);
			(void)draw();
		}
		CHECK(Has("GPU"));
	}

	// Shift+F2 and back; off, and nothing is measured any more; on again, from the beginning.
	TogglePerformanceOverlayDetails();
	CHECK(PerformanceOverlayMode() == static_cast<int>(OverlayRules::Level::Full) && draw().bottom > 200);
	TogglePerformanceOverlayDetails();
	CHECK(PerformanceOverlayMode() == static_cast<int>(OverlayRules::Level::Bar));
	TogglePerformanceOverlay();
	CHECK(PerformanceOverlayMode() == 0 && draw().bottom == 0);
	TogglePerformanceOverlayDetails(); // from hidden: Full, hidden again, and F2 has the old level
	CHECK(PerformanceOverlayMode() == static_cast<int>(OverlayRules::Level::Full));
	TogglePerformanceOverlayDetails();
	CHECK(PerformanceOverlayMode() == 0);
	TogglePerformanceOverlay();
	CHECK(PerformanceOverlayMode() == static_cast<int>(OverlayRules::Level::Bar));
	TogglePerformanceOverlay();
	for (int i = 0; i < 200; i++) { // as fast as it goes, with pictures from another thread meanwhile
		std::thread other([] { PerformanceOverlayRecordFlip(1920, 1080); });
		TogglePerformanceOverlay();
		PerformanceOverlayRecordPresent(Picture::MonoSec(), PictureKind::Real, false);
		(void)draw();
		other.join();
	}
	CHECK(PerformanceOverlayMode() == 0);
	Sleep(50);
	const int samples = g_samples;
	Sleep(300);
	CHECK(g_samples == samples);
	SetPerformanceOverlayMode(1);
	(void)draw();
	CHECK(PerformanceOverlayMode() == 1 && Has("\xe2\x80\x93 fps"));

	// One generated picture now and then, as the dynamic cadence has it, is no other rhythm: a hitch right after it is still seen. With made-up times, nobody looks now.
	SetPerformanceOverlayMode(0);
	Sleep(300);
	OverlayLive::Begin();
	auto&  fed = OverlayLive::TheFed();
	double at  = fed.began + 1;
	for (int i = 0; i < 400; i++) {
		at += i == 305 ? 0.070 : 0.0167;
		OverlayLive::Presented(at, i == 300 ? PictureKind::Generated : PictureKind::Real, false);
		std::scoped_lock lock(fed.mutex);
		fed.judge.Tick(fed.Ms(at), {});
	}
	CHECK(fed.judge.Events() == 1);
	for (int i = 0; i < 8; i++) { // several are one
		at += 0.0083;
		OverlayLive::Presented(at, i % 2 == 0 ? PictureKind::Generated : PictureKind::Real, false);
	}
	CHECK(fed.judge.Beat() > 0 && fed.in_a_row >= OverlayLive::GENERATES_FROM);

	// Generated pictures given 9 ms after the real one and finished 6 ms later: on the display they are as far apart as they should be. Counted from when they were given they are not.
	for (const bool told: {true, false}) {
		OverlayLive::Begin();
		at = fed.began + 1;
		for (int i = 0; i < 300; i++) {
			OverlayLive::Presented(at + 0.0089, PictureKind::Generated, false);
			if (told) OverlayLive::Finished(at + 0.0148);
			at += 0.0295;
			OverlayLive::Presented(at, PictureKind::Real, false);
			std::scoped_lock lock(fed.mutex);
			fed.judge.Tick(fed.Ms(at), {});
		}
		CHECK((fed.judge.Now().word == OverlayRules::Word::FgUneven) == !told);
	}
	std::printf("OverlayLiveTests: %s\n", g_failed == 0 ? "ok" : "failed");
	std::fflush(stdout);
	std::_Exit(g_failed != 0 ? 1 : 0); // (what is not linked could be called by what ends)
}
