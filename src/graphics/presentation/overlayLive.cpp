#include "graphics/presentation/fkat.h"
#include "graphics/presentation/overlayLive.h"

#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/hostStats.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/memory/pressure.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/presentation/gameMenu.h"
#include "graphics/presentation/governorLimits.h"
#include "graphics/presentation/linkFigures.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/menuPause.h"
#include "graphics/presentation/overlayPaint.h"
#include "graphics/presentation/overlayStates.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/tvOnly.h"
#include "graphics/presentation/vrr.h"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno> // program_invocation_short_name
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <utility>

const char* KytyBuildInfo(); // (buildTime.cpp)

namespace Libs::Graphics::OverlayLive {

namespace {

namespace PC = Picture::Control;
using namespace OverlayRules;

// Generated pictures come as a rule from three within a second on, until none has come for so many milliseconds. The dynamic cadence leaves most out while the title
// is fast enough: one now and then is no other rhythm, and the judge would learn anew at each.
constexpr double RESTS_2X = 2000, RESTS_DYNAMIC = 10000;
constexpr int    GENERATES_FROM = 3;
constexpr auto   LOOKS_EVERY   = std::chrono::milliseconds(static_cast<int>(Judge::TICK_MS));
// The graph moves so often, in milliseconds; the figures stay as long as it takes to read them. Each step is a small drawing on the title's graphics queue.
constexpr double GRAPH_EVERY = 1000.0 / 15;
constexpr int    MEASURES      = 4; // every so many looks the machine is measured

// The judge and what it is given. From the present thread, the one that flips, and the one below: a lock around each, and none of them waits for anything in it.
struct Fed {
	std::mutex mutex;
	Judge      judge;
	double     began = 0; // Picture::MonoSec
	double     shown = -1, flipped = -1, generated = -1e9, drawn = 0; // milliseconds since then; -1: none yet
	double     rests_for = RESTS_2X;
	int        in_a_row  = 0; // generated ones, less than a second apart
	double     waits     = -1; // a generated one, given at this time: counted with the next picture, for its time may still change (Finished); -1: none
	uint64_t   flips = 0;
	bool       hdr   = false;
	Figures    figures;
	DayClock   clock;

	[[nodiscard]] double Ms(double at) const { return (at - began) * 1000; }

	void Count(double now, PictureKind kind) {
		if (const double before = std::exchange(shown, now); before >= 0) {
			judge.Shown(now, now - before, kind);
		}
	}
};
Fed& TheFed() { // made when the overlay is first shown, and then there for good
	static Fed fed;
	return fed;
}
std::mutex                  g_begin;
std::condition_variable_any g_wake;
uint64_t                    g_begun = 0; // under g_begin
ImFont*                     g_font = nullptr;

// Once a second, of the last two: how much of a frame the GPU has work, whoever gave it, as its own status register says (common/hostStats.cpp). Kyty's own count
// (ShadowGfxBusySeconds) knows the title's graphics alone, and would look like room while an upscaler or a generator fills the rest.
class GpuWork {
public:
	void Measure(uint64_t flips, double flipped, std::optional<double> percent, Figures& to) {
		const Seen now {percent, flips, flipped};
		const auto &older = m_seen[m_next], &newer = m_seen[1 - m_next];
		const bool  two   = older.flips != 0;
		if (const auto& then = two ? older : newer; then.flips != 0 && now.flips > then.flips && now.flipped > then.flipped) {
			to.frame_ms = (now.flipped - then.flipped) / static_cast<double>(now.flips - then.flips);
			if (percent) {
				to.gpu_ms = *to.frame_ms * std::clamp((*percent + (two && newer.percent ? *newer.percent : *percent)) / 200, 0.0, 1.0);
			}
		}
		m_seen[m_next] = now;
		m_next         = 1 - m_next;
	}

private:
	struct Seen {
		std::optional<double> percent; // since the one before
		uint64_t              flips   = 0;
		double                flipped = 0;
	};
	Seen   m_seen[2];
	size_t m_next = 0;
};

// What nobody has to ask the present thread for. May take some milliseconds.
class Looker {
public:
	Looker(): m_limits(AskGovernor()) {}

	void Measure(Level level, uint64_t flips, double flipped, double fps, Figures& f, Machine& machine) {
		m_host.SetGpuLoadWanted(level >= Level::Line); // (200 reads a second; the first level shows nothing of it)
		const auto host = m_host.Sample();
		m_gpu.Measure(flips, flipped, host.gpu_percent, f);
		f.gpu_celsius    = host.gpu_temp_c;
		f.gpu_mhz        = host.gpu_clock_mhz;
		f.cpu_percent    = host.system_cpu_percent;
		f.cpu_celsius    = host.cpu_temp_c;
		f.busiest_thread = host.busiest_threads.empty() ? std::nullopt : std::optional(host.busiest_threads[0].cpu_percent);
		for (const double percent: host.core_percent) {
			f.cores.push_back(static_cast<float>(percent / 100));
		}
		for (const auto& thread: host.busiest_threads) {
			f.threads.push_back({thread.name == program_invocation_short_name ? "" : thread.name, thread.cpu_percent}); // (one without a name has the program's)
		}
		f.own_bytes     = host.process_resident;
		const auto seen = Picture::Memory::ReadSystemMemory(level == Level::Full); // (the GPU's side is shown there alone)
		if (seen.gpu >= 0) {
			f.gpu_gb      = static_cast<double>(seen.gpu) / 1024;
			f.gpu_gb_most = static_cast<double>(seen.gpu_limit) / 1024;
		}
		f.stall_percent  = host.memory_full_stall_percent.value_or(0);
		if (host.disk_read_per_s) {
			f.read_mb      = *host.disk_read_per_s / 1e6;
			m_read[m_reads++ % m_read.size()] = *f.read_mb;
			f.read_mb_most = std::ranges::max(m_read);
		}
		if (host.system_memory_total && host.system_memory_used) {
			f.free_bytes = *host.system_memory_total - std::min(*host.system_memory_total, *host.system_memory_used);
		}
		namespace Vrr = VideoOut::Vrr;
		const auto hz = Vrr::DisplayHz();
		f.refresh_hz  = hz;
		f.vrr         = Vrr::InUseOnDisplay();
		f.frame_limit = Vrr::LimitShown(hz, Vrr::FrameLimit(), f.vrr, Vrr::PictureHz());

		const auto stage = NativeUpscaler::FrameGenNow();
		States(stage, f);
		machine.refresh_hz     = f.refresh_hz;
		machine.frame_limit    = f.frame_limit;
		machine.vrr            = f.vrr;
		machine.busiest_thread = f.busiest_thread.value_or(0);
		machine.stall_percent  = f.stall_percent;
		machine.memory_rule    = Picture::Memory::Pressure::Short(seen);
		machine.memory_told    = f.running.upscaler.needs_memory || f.running.frame_generation.needs_memory;
		f.memory               = MemoryWarn(machine);
		f.heat                 = m_heat.Step(m_limits, f.gpu_celsius, f.gpu_mhz, f.gpu_ms && f.frame_ms ? std::optional(100 * *f.gpu_ms / *f.frame_ms) : std::nullopt);

		const bool had = m_had_link;
		f.link         = Link::GetFigures();
		m_had_link     = f.link.has_value();
		if (!had) {
			m_link = {};
		}
		if (f.link) {
			f.link_limit = m_link.Step(*f.link, fps, Config::GetVblankFrequency());
			machine.link = Machine::Link {static_cast<uint32_t>(f.link->dropped.All()), f.link->total ? f.link->total->middle_us / 1000.0 : 0, f.link->headset.has_value()};
		}
	}

private:
	static void States(const Picture::FrameGen::Machine& stage, Figures& f) {
		const auto all  = PC::RunningFallbacks().All();
		const auto find = [&all](const char* row) {
			const auto it = std::ranges::find(all, row, &PC::Fallback::row);
			return it != all.end() ? &*it : nullptr;
		};
		const auto chosen          = NativeUpscaler::FrameGen();
		f.running.frame_generation = FrameGenFeature({chosen, stage, find("framegen"), find("framegen_cadence"), find("framegen_pause"), find("framegen_inputs"), find("framegen_room")});
		f.generator                = ShortName(Picture::FrameGen::Of(chosen).maker);
		if (const auto picture = GameOverlayPicture()) {
			f.running.upscaler = picture->feature;
			f.game_upscaler    = GameUpscalerText(NativeUpscaler::GameUpscalerLabel(), NativeUpscaler::PssrRoute(), find("upscaler"));
			f.upscaler_ms      = picture->upscaler.empty() ? 0 : static_cast<double>(NativeUpscaler::UpscalerMs());
			f.picture          = Figures::Picture {picture->render_h, picture->up_to, picture->upscaler, picture->output_h, picture->stretched, picture->now_h};
		}
	}

	const std::optional<Heat::Limits> m_limits;
	Common::HostStatsSampler          m_host;
	GpuWork                           m_gpu;
	Heat                              m_heat;
	std::array<double, 10>            m_read {}; // a second each
	size_t                            m_reads = 0;
	Link::LimitRule                   m_link;
	bool                              m_had_link = false;
};

// The title is held, by a menu: what was measured of it before stays, as the judge's own does. The machine's goes on.
void KeepTitles(const Figures& before, Figures& now) {
	now.gpu_ms      = before.gpu_ms;
	now.frame_ms    = before.frame_ms;
	now.upscaler_ms = before.upscaler_ms;
	if (now.link && before.link) {
		for (const auto part: {&Link::Figures::total, &Link::Figures::encode, &Link::Figures::network, &Link::Figures::display, &Link::Figures::input}) {
			if (!((*now.link).*part)) {
				(*now.link).*part = (*before.link).*part;
			}
		}
	}
}

// While the overlay is shown: judges four times a second, measures the machine once, and asks for a picture when the title gives none.
void Look(const std::stop_token& stop) {
	std::optional<Looker> looker;
	uint64_t              begun = 0;
	Machine               machine;
	int                   turn = 0;
	auto                  due  = std::chrono::steady_clock::now();
	while (!stop.stop_requested()) {
		{
			std::unique_lock lock(g_begin);
			if (!Common::DebugCounters::Enabled()) {
				looker.reset();
				g_wake.wait(lock, stop, [] { return Common::DebugCounters::Enabled(); });
				due = std::chrono::steady_clock::now();
				continue;
			}
			if (std::exchange(begun, g_begun) != g_begun || !looker) {
				lock.unlock();
				looker.emplace();
				turn = 0;
			}
		}
		auto& fed = TheFed();
		if (turn++ % MEASURES == 0) {
			uint64_t flips   = 0;
			double   flipped = 0, fps = 0;
			{
				std::scoped_lock lock(fed.mutex);
				flips   = fed.flips;
				flipped = fed.flipped;
				fps     = fed.judge.MeasuredRate();
			}
			Figures figures;
			machine = {};
			looker->Measure(static_cast<Level>(PerformanceOverlayMode()), flips, flipped, fps, figures, machine);
			const auto chosen = NativeUpscaler::FrameGen();
			std::scoped_lock lock(fed.mutex);
			if (fed.judge.IsPaused()) {
				KeepTitles(fed.figures, figures);
			}
			fed.figures  = std::move(figures);
			fed.rests_for = Picture::FrameGen::Of(chosen).dynamic ? RESTS_DYNAMIC : RESTS_2X;
		}
		bool repaint = false;
		{
			std::scoped_lock lock(fed.mutex);
			const double     now = fed.Ms(Picture::MonoSec());
			if (now - fed.generated > fed.rests_for) {
				fed.judge.Generates(false);
			}
			fed.judge.Paused(MenuPause::Covers(GameMenuOpen()));
			fed.judge.Tick(now, machine);
			repaint = now - std::max(fed.shown, fed.drawn) >= 1000;
		}
		if (repaint) {
			PerformanceOverlayRepaint();
		}
		due = std::max(due + LOOKS_EVERY, std::chrono::steady_clock::now());
		std::unique_lock lock(g_begin);
		g_wake.wait_until(lock, stop, due, [&] { return begun != g_begun || !Common::DebugCounters::Enabled(); });
	}
}

// "v0.9 · 1a2b3c4d5 · built …": the middle.
std::string BuildName() {
	const std::string          all = KytyBuildInfo();
	constexpr std::string_view DOT = " \xc2\xb7 ";
	const auto                 from = all.find(DOT);
	if (from == std::string::npos) {
		return all;
	}
	const auto to = all.find(DOT, from + DOT.size());
	return all.substr(from + DOT.size(), to == std::string::npos ? to : to - from - DOT.size());
}

// What is only known on the present thread, or changes with the second.
void OfNow(Fed& fed, double now) {
	auto& f = fed.figures;
	static const std::string build = BuildName();
	const auto&              title = RunningTitle();
	std::timespec            t {};
	std::tm                  tm {};
	std::timespec_get(&t, TIME_UTC);
	localtime_r(&t.tv_sec, &tm);
	f.clock = ClockNow();
	f.began = fed.clock.Began(tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec + static_cast<double>(t.tv_nsec) / 1e9, now);
	f.title = title.id.empty() ? "" : title.id + (title.version.empty() ? "" : " v" + title.version);
	f.build = build;
	f.hdr   = fed.hdr;
}

} // namespace

void Begin() {
	{
		auto&            fed = TheFed();
		std::scoped_lock lock(g_begin);
		std::scoped_lock fed_lock(fed.mutex);
		fed.judge            = Judge();
		fed.began            = Picture::MonoSec();
		fed.shown = fed.flipped = -1;
		fed.generated           = -1e9;
		fed.in_a_row            = 0;
		fed.waits               = -1;
		fed.drawn               = 0;
		fed.flips               = 0;
		fed.figures             = {};
		fed.clock               = {};
		g_begun++;
	}
	g_wake.notify_all();
	static std::jthread looker([] {
		std::fprintf(stderr, "performance overlay: the new one (KYTY_OVERLAY_NEW=0: the former)\n"); // (the Decky plugin looks for this text)
		return Look;
	}());
}

void Presented(double at, PictureKind kind, bool hdr) {
	auto&            fed = TheFed();
	std::scoped_lock lock(fed.mutex);
	const double     now = fed.Ms(at);
	if (kind == PictureKind::Generated) {
		fed.in_a_row  = now - fed.generated < 1000 ? fed.in_a_row + 1 : 1;
		fed.generated = now;
		if (fed.in_a_row >= GENERATES_FROM) {
			fed.judge.Generates(true);
		}
	}
	fed.hdr = hdr;
	if (const double generated = std::exchange(fed.waits, kind == PictureKind::Generated ? now : -1); generated >= 0) {
		fed.Count(generated, PictureKind::Generated);
	}
	if (kind != PictureKind::Generated) {
		fed.Count(now, kind);
	}
}

void Finished(double at) {
	auto&            fed = TheFed();
	std::scoped_lock lock(fed.mutex);
	if (fed.waits >= 0) {
		fed.waits = std::max(fed.waits, fed.Ms(at));
	}
}

void Flipped(double at) {
	auto&            fed = TheFed();
	std::scoped_lock lock(fed.mutex);
	const double     now    = fed.Ms(at);
	const double     before = std::exchange(fed.flipped, now);
	fed.flips++;
	if (before >= 0) {
		fed.judge.Frame(now, now - before);
	}
}

void AddFont() {
	for (const char* path: {"/usr/share/fonts/TTF/DejaVuSansCondensed.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed.ttf"}) {
		std::error_code error;
		if (g_font != nullptr || !std::filesystem::is_regular_file(path, error)) {
			continue;
		}
		ImFontConfig config;
		config.Flags = ImFontFlags_NoLoadError;
		g_font       = ImGui::GetIO().Fonts->AddFontFromFileTTF(path, 0.0f, &config);
	}
	if (g_font == nullptr) {
		std::fprintf(stderr, "performance overlay: no DejaVu Sans Condensed: it is drawn in the menu's font, a tenth wider\n");
	}
}

namespace {

// One painting as it was composed last. There are two: the one on the display, and the one for an app that hangs it somewhere else.
struct Kept {
	Painting     painting;
	Rest         rest;
	Level        painted = Level::Off;
	vk::Extent2D size;
	int          sized  = 0;
	Position     placed = Position::TopLeft;
	double       at = -1e9, moved = -1e9, began = 0;
	float        scale = 1; // that it was composed for
};

ImFont* Font() {
	return g_font != nullptr ? g_font : GameMenuFont() != nullptr ? GameMenuFont() : ImGui::GetFont();
}

// Composes it anew when it is time.
void Renew(Kept& kept, ImFont* font, vk::Extent2D extent, Level level, int percent, Position position, bool docked) {
	auto&            fed   = TheFed();
	const float      whole = std::min(static_cast<float>(extent.width) / 1920, static_cast<float>(extent.height) / 1080);
	std::scoped_lock lock(fed.mutex);
	const double     now     = fed.Ms(Picture::MonoSec());
	const Measure    measure = [&](std::string_view text, float em) { return TextWidth(font, text, em * kept.scale) / kept.scale; };
	// Twice a second for what moves in the panels, else once; the graph moves in between.
	if (level != kept.painted || extent != kept.size || percent != kept.sized || position != kept.placed || kept.began != fed.began || now - kept.at >= (level >= Level::Panel ? 500 : 1000)) {
		OfNow(fed, now);
		const bool  apart = Vr::g_headset_app == Vr::HeadsetApp::ForArm;
		const Place place = docked ? DockedPlace(level)
		                           : Place {SizeOf(percent, fed.figures.link && fed.figures.link->headset && !apart), position, static_cast<float>(extent.width) / whole, static_cast<float>(extent.height) / whole, Fkat::On(), apart};
		kept.scale                   = whole * place.size;
		kept.painting                = Compose(fed.judge, fed.figures, level, measure, place);
		kept.painting.arranged.still = kept.rest.Still(TextOf(kept.painting.arranged.head), now);
		kept.painting.off            = docked ? Rest::Off {} : Rest::Wander(now); // (in a headset it does not burn in at a place: it goes with the hand)
		kept.painted                 = level;
		kept.size                    = extent;
		kept.sized                   = percent;
		kept.placed                  = position;
		kept.at = kept.moved = fed.drawn = now;
		kept.began                       = fed.began;
	} else if (now - kept.moved >= GRAPH_EVERY && MoveGraph(kept.painting, fed.judge, measure)) {
		kept.moved = now;
	}
}

} // namespace

Corner Draw(vk::Extent2D extent, Level level, int percent, Position position) {
	static Kept   kept;
	ImFont* const font = Font();
	Renew(kept, font, extent, level, percent, position, false);
	auto* const  list = ImGui::GetBackgroundDrawList();
	const TvOnly mark(list, TvOnly::What::Figures);
	const auto   corner = Paint(list, kept.painting, font, kept.scale);
	return AtBottom(position) ? Corner {} : Corner {corner.x, corner.y};
}

// Into a list that has nothing else, as large as the display.
static ImVec2 PaintAlone(ImDrawList& list, const Kept& kept, ImFont* font, vk::Extent2D extent) {
	list._ResetForNewFrame();
	list.PushTexture(ImGui::GetIO().Fonts->TexRef);
	list.PushClipRect({0, 0}, {static_cast<float>(extent.width), static_cast<float>(extent.height)});
	const auto corner = Paint(&list, kept.painting, font, kept.scale);
	list.PopClipRect();
	list.PopTexture();
	list._PopUnusedDrawCmd();
	return corner;
}

Corner DrawForHeadset(ImDrawList& list, vk::Extent2D extent, Level level, int percent, Position position) {
	static Kept   kept;
	ImFont* const font = Font();
	Renew(kept, font, extent, level, percent, position, false);
	const auto corner = PaintAlone(list, kept, font, extent);
	return AtBottom(position) ? Corner {} : Corner {corner.x, corner.y};
}

Docked DrawDocked(ImDrawList& list, vk::Extent2D extent, Level level, int percent, float mm, float top) {
	static Kept   kept;
	ImFont* const font = Font();
	Renew(kept, font, extent, level, 0, Position::TopLeft, true);
	PaintAlone(list, kept, font, extent);
	const float wide = DockSizeOf(level).width + 2 * Arranged::DOCKED_AT; // (by the level alone: what it says never moves an edge)
	Docked      at {0, top, std::ceil(wide * kept.scale), std::ceil(DockRoom(level) / DOCK_SCALE * kept.scale)};
	at.width_mm = wide * mm * static_cast<float>(percent) / 100;
	for (auto& v: list.VtxBuffer) { // (moved when it is painted: letters outside of what is seen are left out. It stands on whole pixels, and so does this)
		v.pos.y += top;
	}
	for (auto& command: list.CmdBuffer) {
		command.ClipRect = {0, top, at.width, top + at.height};
	}
	return at;
}

} // namespace Libs::Graphics::OverlayLive
