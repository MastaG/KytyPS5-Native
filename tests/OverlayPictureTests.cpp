// The performance overlay as it is painted (graphics/presentation/overlayPaint.h), by ImGui and the processor: that it stays within its panel, the display and an eighth of
// it, in every mode and at every size, with real series and made-up figures of the machine.
//   overlay_picture_tests            the tests
//   overlay_picture_tests <folder>   also writes the pictures there (BMP)
#include "graphics/presentation/overlayPaint.h"

#include "MenuPicture.h"
#include "OverlaySeries.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>

namespace {

int     g_failed = 0, g_pictures = 0;
int g_measured = 0;
ImFont* g_font = nullptr;
bool    g_wide = false;

#define CHECK(x, of)                                                                                                    \
	do {                                                                                                                \
		if (!(x)) g_failed++, std::printf("OverlayPictureTests.cpp:%d: failed: %s, %s\n", __LINE__, #x, (of).c_str()); \
	} while (false)

constexpr ImU32 GROUND = IM_COL32(70, 96, 120, 255);

struct Case {
	std::string name;
	Series      series;
	Figures     figures;
};

Feature As(std::string name, State state = State::AsAsked, std::string reason = {}, std::string instead = {}) {
	return {std::move(name), state, std::move(reason), std::move(instead)};
}

// Made up, but for the frames; what a run of PPSA07631 had on the BC-250 is about this.
Figures Usual(const Series& s) {
	Figures f;
	double  ms = 0;
	for (const double frame: s.frames) {
		ms += frame / static_cast<double>(s.frames.size());
	}
	f.frame_ms       = ms;
	f.gpu_ms         = ms * 0.93;
	f.picture        = Figures::Picture {1440, true, "FSR 4 Lite", 2160, false, 1008};
	f.upscaler_ms    = 2.4;
	f.running        = {As("FSR 4"), {}};
	f.generator      = "FSR 3.1";
	f.gpu_celsius    = 78;
	f.gpu_mhz        = 1963;
	f.cpu_percent    = 58;
	f.read_mb        = 412;
	f.read_mb_most   = 1840;
	f.cpu_celsius    = 77;
	f.busiest_thread = s.machine.busiest_thread;
	f.free_bytes     = 2458ull << 20;
	f.cores          = {0.71f, 0.42f, 0.55f, 0.38f, 0.93f, 0.12f, 0.47f, 0.66f, 0.31f, 0.58f, 0.05f, 1.2f};
	f.threads        = {{"RenderThread", s.machine.busiest_thread}, {"guest_gpu", 44}, {"TaskGraph 2", 31}, {"audio", 6}};
	f.own_bytes      = 3277ull << 20;
	f.gpu_gb         = 11.2;
	f.gpu_gb_most    = 14;
	f.refresh_hz     = 120;
	f.frame_limit    = 60;
	f.vrr            = true;
	f.clock          = "21:14";
	f.began          = 21 * 3600 + 14 * 60 + 30 - Length(s) / 1000;
	f.title          = "PPSA00000 v01.000";
	f.build          = "1a2b3c4d5";
	return f;
}

Libs::Link::Figures App(bool weak, bool headset) {
	using Libs::Link::Times;
	Libs::Link::Figures f {.input = Times {8400, 17900}, .encode = Times {1900, 2600}, .network = Times {10800, 12100}, .display = Times {3300, 8100}, .total = Times {24200, 31000}, .kbit = 118000, .quality = 100, .dropped = {}, .dropped_in_all = {}, .headset = {}};
	if (weak) {
		f.total        = Times {61400, 96000};
		f.kbit         = 41000;
		f.quality      = 60;
		f.dropped.lost = 8;
	}
	if (headset) {
		f.headset = {.per_second = 120, .pose = Times {19000, 31000}};
	}
	return f;
}
void Connect(Case& c, bool weak, bool headset) {
	c.figures.link        = App(weak, headset);
	c.figures.link_limit  = weak ? Libs::Link::Limit::Network : Libs::Link::Limit::None;
	c.series.machine.link = Machine::Link {static_cast<uint32_t>(c.figures.link->dropped.All()), c.figures.link->total->middle_us / 1000.0, headset};
}

std::vector<Case> Cases() {
	std::map<std::string, Series> runs;
	for (auto& s: Read(KYTY_OVERLAY_RECORDINGS)) {
		runs[s.name] = s;
	}
	std::vector<Case> cases;
	const auto        add = [&](const char* name, const char* run) -> Case& {
		const auto& s = runs.at(run);
		return cases.emplace_back(name, s, Usual(s));
	};
	add("smooth", "smooth60");
	add("gpu_limited", "gpu_limited").figures.running = {};
	cases.back().figures.picture                       = Figures::Picture {1440, true, "", 2160};
	cases.back().figures.upscaler_ms                   = 0;
	cases.back().figures.game_upscaler                 = "TAA (game)";
	const Running dlss {As("DLSS"), As("2x")};
	add("fg_even", "fg_even").figures.running     = dlss;
	for (auto& thread: cases.back().figures.threads) {
		thread.name.clear();
	}
	add("fg_uneven", "fg_uneven").figures.running = dlss;
	add("reasons", "hard_case").figures.running         = {As("FSR 4", State::Off, "other game version"), As("2x", State::Paused, "can't use picture")}; // (the longest)
	add("reasons_quiet", "smooth60").figures.running = {As("FSR 4", State::Paused, "no 3D scene yet"), As("2x", State::Paused, "upscaler first")};
	auto& hard                                    = add("hard", "hard_case");
	hard.figures.running                          = {As("FSR 4"), As("2x", State::Paused, "needs memory")};
	hard.figures.memory                           = Warn::Near;
	hard.figures.free_bytes                       = 184ull << 20;
	auto& loads                                   = add("loading", "freeze_loading");
	loads.figures.stall_percent                   = 14;
	loads.figures.memory                          = Warn::Hot;
	auto& hot                                     = add("hot", "cpu_limited");
	hot.figures.heat                              = Warn::Hot;
	hot.figures.gpu_celsius                       = 90;
	hot.figures.gpu_mhz                           = 1843;
	hot.figures.running                           = {As("Full", State::Instead, "", "FSR 4 Lite"), As("2x", State::NotNeeded, "limit 60")};
	Connect(add("link", "smooth60"), false, false);
	Connect(add("link_weak", "fg_uneven"), true, false);
	cases.back().figures.running = dlss;
	Connect(add("headset", "smooth60"), false, true);
	Connect(add("headset_weak", "smooth60"), true, true);
	cases.back().figures.running = dlss;
	Connect(add("headset_reasons", "hard_case"), true, true);
	cases.back().figures.running = {As("FSR 4", State::Off, "other game version"), As("2x", State::Paused, "can't use picture")};
	// Nobody knows anything of the machine.
	auto& bare   = add("nothing_known", "smooth60");
	bare.figures = {};
	// Before the first picture.
	auto& none         = add("no_picture", "smooth60");
	none.series.frames = {};
	return cases;
}

constexpr std::array LEVELS {std::pair {Level::Fps, "1-fps"}, std::pair {Level::Line, "2-line"}, std::pair {Level::Bar, "3-bar"}, std::pair {Level::Panel, "4-panel"}, std::pair {Level::Full, "5-full"}};

void Draw(const Case& c, Level level, const char* mode, int width, int height, const std::string& folder, int percent = 100, bool painted = true, Position position = Position::TopLeft, bool marks = false) {
	const std::string of      = c.name + " " + mode + " " + std::to_string(height) + " " + std::to_string(percent) + " % " + PositionKey(position) + (marks ? " fkat" : "");
	const float       larger  = SizeOf(percent, c.figures.link && c.figures.link->headset);
	const float       whole   = std::min(static_cast<float>(width) / 1920, static_cast<float>(height) / 1080);
	const float       scale   = whole * larger;
	const auto        measure = [scale](std::string_view text, float size) { return TextWidth(g_font, text, size * scale) / scale; };
	const double      end     = c.series.frames.empty() ? 1000 : Length(c.series);
	const auto        judge   = Replay(c.series, end);
	const auto        picture = Compose(judge, c.figures, level, measure, {larger, position, static_cast<float>(width) / whole, static_cast<float>(height) / whole, marks});
	const auto&       a       = picture.arranged;

	ImGui::GetIO().DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
	ImGui::NewFrame();
	auto*        list   = ImGui::GetBackgroundDrawList();
	const ImVec2 corner = Paint(list, picture, g_font, scale);
	ImVec2       low {1e9f, 1e9f}, high {0, 0};
	for (const auto& v: list->VtxBuffer) {
		low  = {std::min(low.x, v.pos.x), std::min(low.y, v.pos.y)};
		high = {std::max(high.x, v.pos.x), std::max(high.y, v.pos.y)};
	}
	ImGui::Render();

	const bool right = AtRight(position), center = AtCenter(position), bottom = AtBottom(position);
	const float w = std::min(high.x, static_cast<float>(width)) - std::max(0.0f, low.x), h = std::min(high.y, static_cast<float>(height)) - std::max(0.0f, low.y);
	const bool  headset = c.figures.link && c.figures.link->headset;
	// In its corner to the pixel, or as far from both edges as in the others.
	const float in_x = headset ? std::round(240 * whole) : marks && !right ? 40 * whole : 0, in_y = headset ? std::round(200 * whole) : marks && !bottom ? 60 * whole : 0; // (with KytyLink as without it)
	CHECK(center ? std::abs(static_cast<float>(width) - corner.x - a.x * scale) <= 1.5f : std::abs((right ? static_cast<float>(width) - corner.x : a.x * scale) - in_x) <= (in_x > 0 ? 1.5f : 0.5f), of);
	CHECK(std::abs((bottom ? static_cast<float>(height) - corner.y : a.y * scale) - in_y) <= (in_y > 0 ? 1.5f : 0.5f), of);
	CHECK(a.left == (!right && !center && in_x == 0) && a.right == (right && !headset) && a.top == (!bottom && in_y == 0) && a.bottom == (bottom && !headset), of);
	CHECK(a.round == (headset ? 7.0f : 6.0f), of);
	// The block is at the edge, and its text keeps a little more from the upper or lower one than from a side that is free.
	CHECK(!a.rows.empty() || std::abs(a.height - Arranged::HEAD_HEIGHT - (a.top || a.bottom ? Arranged::EDGE : 0)) < 0.01f, of);
	CHECK(!a.rows.empty() || std::abs(a.TextRight() - a.TextLeft() - WidthOf(a.head, measure)) <= 1.01f, of);
	CHECK(corner.x <= static_cast<float>(width) && corner.y <= static_cast<float>(height), of);
	CHECK(high.x <= corner.x + Arranged::SHADOW * scale + 1.5f && high.y <= corner.y + (Arranged::SHADOW + Arranged::SHADOW_DOWN) * scale + 1.5f, of);
	CHECK(w * h * static_cast<float>(LargestPart(larger)) <= static_cast<float>(width) * static_cast<float>(height), of);
	CHECK(bottom || high.y < static_cast<float>(height), of);
	CHECK(level != Level::Line || g_wide || a.width <= 672, of);
	CHECK(level != Level::Bar || a.width <= (c.figures.link && c.figures.link->headset ? 1440.0f : 1640.0f) / std::max(larger, 1.0f), of);
	if (c.figures.picture && c.figures.picture->upscaler.empty() && (level == Level::Panel || level == Level::Full) && percent <= 125) { // the title's upscaler
		CHECK(std::ranges::any_of(a.rows, [](const Row& row) { return row.label == "Upscaler" && row.values.size() == 1 && row.values[0].text == "TAA (game)"; }), of);
	}
	if (level == Level::Full && c.name == "fg_even" && percent <= 100) {
		CHECK(std::ranges::any_of(a.rows, [](const Row& row) { return row.label == "Threads" && row.values.size() == 3; }), of);
	}
	if ((level == Level::Panel || level == Level::Full) && c.name == "smooth" && percent <= 100) { // the size now, and beside it the most where no row has to go for that
		const auto row = std::ranges::find(a.rows, "Picture", &Row::label);
		CHECK(row != a.rows.end() && row->values[0].text.starts_with("1008p ") && row->values[0].text.ends_with(" → FSR 4 Lite → 4K") && (percent > 75 || row->values[0].text.starts_with("1008p (up to 1440p)")), of);
	}
	if (level == Level::Full && c.name == "smooth" && percent <= 100) { // all of it has room there
		for (const char* label: {"Cores", "Threads", "Kyty", "GPU memory", "1 % low", "Longest", "Build"}) {
			CHECK(std::ranges::any_of(a.rows, [&](const Row& row) { return row.label == label; }), of + " " + label);
		}
	}
	if (!painted) {
		g_measured++;
		return;
	}
	const MenuPicture drawn(width, height, GROUND);
	g_pictures++;
	// The panel's own right edge is free: nothing runs over it.
	const auto ground = [&](float x, float y) { return drawn.At(x, y); };
	for (float y = (a.y > 0 ? a.y + 8 : 1) * scale; y < corner.y - 8 * scale; y++) {
		const auto at = ground(corner.x - 3, y);
		CHECK((at & 255u) < 60 && (at >> 8u & 255u) < 60, of + " at the edge, line " + std::to_string(static_cast<int>(y)));
		if (g_failed > 20) return;
	}
	if (height == 1080 && percent == 100 && position == Position::TopLeft) std::printf("  %-14s %-8s %4.0f x %3.0f  %s\n", c.name.c_str(), mode, a.width, a.height, TextOf(a.head).c_str());
	if (!folder.empty()) {
		MenuPicture save = drawn;
		CHECK(save.Save(folder + "/" + c.name + "-" + mode + "-" + std::to_string(height) + (percent != 100 ? "-" + std::to_string(percent) : "") + (position != Position::TopLeft ? std::string("-") + PositionKey(position) : "") + (marks ? "-fkat" : "") + ".bmp"), of);
	}
}

// For an app that hangs it at a hand or a sleeve: as large as its level is, whatever it has to say, and nothing of it runs into the rest or over the edge.
void DrawDocked(const Case& c, Level level, int width, int height, const std::string& folder) {
	const char*       name    = level == Level::Fps ? "fps" : level == Level::Line ? "line" : level == Level::Bar ? "bar" : level == Level::Panel ? "panel" : "full";
	const std::string of      = c.name + " docked " + name + " " + std::to_string(height);
	const float       whole   = std::min(static_cast<float>(width) / 1920, static_cast<float>(height) / 1080);
	const Place       place   = DockedPlace(level);
	const float       scale   = whole * place.size;
	const auto        measure = [scale](std::string_view text, float size) { return TextWidth(g_font, text, size * scale) / scale; };
	const auto        judge   = Replay(c.series, c.series.frames.empty() ? 1000 : Length(c.series));
	const auto        picture = Compose(judge, c.figures, level, measure, place);
	const auto&       a       = picture.arranged;
	const float       room    = std::ceil(DockRoom(level) * whole);

	ImGui::GetIO().DisplaySize = {static_cast<float>(width), room};
	ImGui::NewFrame();
	auto*        list   = ImGui::GetBackgroundDrawList();
	const ImVec2 corner = Paint(list, picture, g_font, scale);
	ImVec2       low {1e9f, 1e9f}, high {0, 0};
	for (const auto& v: list->VtxBuffer) {
		low  = {std::min(low.x, v.pos.x), std::min(low.y, v.pos.y)};
		high = {std::max(high.x, v.pos.x), std::max(high.y, v.pos.y)};
	}
	ImGui::Render();
	CHECK(low.x >= 0 && low.y >= 0 && high.y <= room && high.x <= static_cast<float>(width) && high.x <= corner.x + Arranged::DOCKED_AT * scale, of);
	CHECK(a.x == Arranged::DOCKED_AT && a.y == Arranged::DOCKED_AT && !a.left && !a.top && !a.right && !a.bottom && a.round == 7, of);
	CHECK(a.width == DockSizeOf(level).width && a.height == DockSizeOf(level).height, of);
	const float across = a.TextRight() - a.TextLeft(), clock = a.corner.empty() ? 0 : measure(a.corner, Arranged::ROW_SIZE) + 10;
	std::array<float, 3> lines {};
	for (const auto& group: a.head) {
		auto& line = lines[static_cast<size_t>(group.line)];
		line += line > 0 ? Arranged::GROUP_GAP : 0;
		for (const auto& piece: group.pieces) {
			line += WidthOf(piece, measure);
		}
	}
	for (const auto& group: a.head) {
		const auto& last = group.pieces.back();
		CHECK(last.kind != Piece::Kind::Rule && last.kind != Piece::Kind::Sign && last.text != "·", of + " ends with what stands before something");
	}
	CHECK(level != Level::Bar || g_wide || !c.figures.free_bytes || TextOf(a.head).find("Free") != std::string::npos, of + " no free memory");
	CHECK(lines[0] <= across - clock + 0.5f && lines[1] <= across + 0.5f && lines[2] <= across + 0.5f, of + " the head");
	CHECK(a.HEAD_HEIGHT - 1 + Arranged::LINE_HEIGHT * (lines[2] > 0 ? 2.0f : lines[1] > 0 ? 1.0f : 0.0f) <= a.height, of + " its lines");
	CHECK(a.rows.empty() == (level < Level::Panel), of);
	// The graph and the machine on the left, all else on the right; no gap at an end of a column.
	bool                 right = false;
	std::array<float, 2> deep {};
	for (size_t i = 0; i < a.rows.size(); i++) {
		const auto& row = a.rows[i];
		CHECK(!right || row.second, of);
		right = row.second;
		deep[right ? 1 : 0] += a.HeightOf(row);
		CHECK(row.kind != Row::Kind::Gap || (i > 0 && i + 1 < a.rows.size() && a.rows[i - 1].second == row.second && a.rows[i + 1].second == row.second && a.rows[i - 1].kind != Row::Kind::Gap), of);
		const float side = right ? across - a.second : a.second - Arranged::BETWEEN;
		if (row.kind == Row::Kind::Trouble) {
			CHECK(24 + measure(row.label, Arranged::ROW_SIZE) + measure(row.at, Arranged::ROW_SIZE) < side, of + " " + row.label);
		}
		if (row.kind != Row::Kind::Fact) continue;
		CHECK(measure(row.label, Arranged::ROW_SIZE) + (row.mark ? 18 : 0) + 6 <= (right ? a.second_values : a.values), of + " " + row.label + " beside its value");
		float end = right ? a.second_values : a.values;
		for (const auto& v: row.values) {
			end += std::max(measure(v.text, Arranged::ROW_SIZE), measure(v.place, Arranged::ROW_SIZE)) + Arranged::VALUE_GAP;
		}
		CHECK(end - Arranged::VALUE_GAP <= side + 0.5f, of + " " + row.label + " " + std::to_string(end) + " of " + std::to_string(side));
	}
	CHECK(a.rows.empty() || std::max(deep[0], deep[1]) <= a.height - Arranged::HEAD_HEIGHT - 9.5f, of + " lower than it is");
	for (const char* label: {"GPU busy", "GPU", "CPU", "Free", "Picture", "FG"}) { // what it is looked at for
		CHECK(a.rows.empty() || c.name == "nothing_known" || c.name == "no_picture" || std::ranges::any_of(a.rows, [&](const Row& row) { return row.label == label; }), of + " " + label);
	}
	const MenuPicture drawn(width, static_cast<int>(room), GROUND);
	g_pictures++;
	if (height == 1080) std::printf("  %-14s docked %-6s %s\n", c.name.c_str(), name, TextOf(a.head).c_str());
	if (!folder.empty()) {
		MenuPicture save = drawn;
		CHECK(save.Save(folder + "/" + c.name + "-docked-" + name + "-" + std::to_string(height) + ".bmp"), of);
	}
}

} // namespace

int main(int argc, char** argv) {
	const std::string folder = argc > 1 ? argv[1] : "";
	if (!folder.empty()) std::filesystem::create_directories(folder);
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	auto& io        = ImGui::GetIO();
	io.IniFilename  = nullptr;
	io.LogFilename  = nullptr;
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	// The narrow font; the menu's, a tenth wider, which stands in for it; and ImGui's own, wider still. The first two only where the computer has them.
	const auto first = [&io](const char* name) -> ImFont* {
		for (const char* where: {"/usr/share/fonts/TTF/", "/usr/share/fonts/truetype/dejavu/"}) {
			if (const std::string path = std::string(where) + name; std::filesystem::exists(path)) return io.Fonts->AddFontFromFileTTF(path.c_str());
		}
		return nullptr;
	};
	ImFont* const narrow = first("DejaVuSansCondensed.ttf");
	ImFont* const wide   = first("DejaVuSans.ttf");
	const auto    cases  = Cases();
	for (ImFont* font: {narrow, wide, io.Fonts->AddFontDefault()}) {
		if (font == nullptr) continue;
		std::printf("  %s\n", font == narrow ? "narrow" : font == wide ? "wide" : "wider");
		g_font = font;
		g_wide = font != narrow;
		for (const auto& c: cases) {
			for (const auto& [width, height]: {std::pair {1920, 1080}, {3840, 2160}, {1280, 800}}) {
				for (const auto level: {Level::Fps, Level::Line, Level::Bar, Level::Panel, Level::Full}) DrawDocked(c, level, width, height, font == narrow && height == 1080 ? folder : "");
			}
			for (const auto& [level, mode]: LEVELS) {
				for (const auto& [width, height]: {std::pair {1920, 1080}, {3840, 2160}, {1280, 720}}) {
					if (height == 1080 || (!g_wide && (c.name == "fg_uneven" || c.name == "headset_weak"))) Draw(c, level, mode, width, height, font == narrow ? folder : "");
				}
				for (int i = 1; i < POSITIONS; i++) {
					const auto position = static_cast<Position>(i);
					const bool shown    = !g_wide && (level == Level::Bar || level == Level::Full) && (c.name == "fg_uneven" || c.name == "headset_weak" || c.name == "link");
					Draw(c, level, mode, 1920, 1080, shown ? folder : "", 100, shown, position);
					for (const auto& [width, height]: {std::pair {3840, 2160}, {1280, 800}, {3440, 1440}, {1366, 768}}) {
						for (const int percent: {75, 100, 150, 200}) Draw(c, level, mode, width, height, "", percent, false, position);
					}
				}
				for (int i = 0; i < POSITIONS; i++) { // beside FKAT's marks
					const auto position = static_cast<Position>(i);
					Draw(c, level, mode, 1920, 1080, c.name == "fg_uneven" && level == Level::Bar && i == 0 && !g_wide ? folder : "", 100, c.name == "fg_uneven" && level == Level::Bar && i == 0 && !g_wide, position, true);
					for (const int percent: {75, 200}) Draw(c, level, mode, 3840, 2160, "", percent, false, position, true);
				}
				for (const int percent: SCALES) {
					if (percent == 100) continue;
					const bool shown = !g_wide && (percent == 75 || percent == 150 || percent == 200) && (c.name == "fg_uneven" || c.name == "headset_weak"); // (the others are measured: painting takes the time)
					Draw(c, level, mode, 1920, 1080, shown ? folder : "", percent, shown);
				}
			}
		}
	}
	std::printf("OverlayPictureTests: %d pictures, %d more measured, %d failed\n", g_pictures, g_measured, g_failed);
	return g_failed != 0 ? 1 : 0;
}
