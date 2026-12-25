#include "graphics/picture/titles/drsWatch.h"
#include "picture/check.h"

#include <string>
#include <vector>

using namespace Picture;
using namespace Picture::Titles;

namespace {
std::vector<std::string> g_lines;
int                      Lines(const char* event) {
	int n = 0;
	for (const auto& line: g_lines) n += line.find(event) != std::string::npos ? 1 : 0;
	return n;
}

// The controller's memory: the render size at word 44, its scale at 29.
struct Fixture {
	uint32_t                               region[48] {};
	Size                                   table[16];
	uint64_t                               table_at = reinterpret_cast<uint64_t>(table);
	int32_t                                entry    = 3;
	float                                  scale[2] {0.5f, 1.0f};
	Facts::TitleProfile                    title;

	Fixture() {
		region[44] = 2560;
		region[45] = 1440;
		for (uint32_t i = 0; i < 16; i++) table[i] = {i, i};
		title.render_sizes = {.entry    = reinterpret_cast<uint64_t>(&entry),
		                      .sizes_at = reinterpret_cast<uint64_t>(&table_at),
		                      .now      = reinterpret_cast<uint64_t>(&region[44]),
		                      .scale    = reinterpret_cast<uint64_t>(scale)};
		g_lines.clear();
		LogSetSink([](const char* line) { g_lines.emplace_back(line); });
	}
	~Fixture() { LogSetSink(nullptr); }
	void Frames(DrsDiagnostics& d, int n) const {
		for (int i = 0; i < n; i++) {
			d.Before(title);
			d.After(title);
		}
	}
};
} // namespace

PICTURE_TEST(DrsDiagnosticsOff) {
	const Fixture  f;
	DrsDiagnostics d({});
	f.Frames(d, 601);
	CHECK(g_lines.empty() && f.region[44] == 2560 && f.scale[0] == 0.5f);
}

PICTURE_TEST(DrsDiagnosticsDump) {
	Fixture        f;
	DrsDiagnostics d({.watch = {}, .dump = 2, .scale = {}, .render = {}});
	f.Frames(d, 600);
	CHECK(Lines("drs_region") == 2 && Lines("drs_table") == 2);
	CHECK(g_lines[0].find("\"render\":[2560,1440]") != std::string::npos && g_lines[0].find("\"0f0:00000a00") != std::string::npos);
	CHECK(g_lines[1].find("\"index\":3,\"entries\":[[0,0],[1,1],") != std::string::npos);
	f.Frames(d, 1);
	CHECK(Lines("drs_region") == 3 && Lines("drs_table") == 3);
	f.title.render_sizes.reset(); // not mapped: there is nothing to read
	DrsDiagnostics other({.watch = {}, .dump = 2, .scale = {}, .render = {}});
	f.Frames(other, 2);
	CHECK(Lines("drs_region") == 3);
}

PICTURE_TEST(DrsDiagnosticsByHand) {
	Fixture        f;
	DrsDiagnostics d({.watch = {}, .dump = 0, .scale = std::pair {0.6f, 0.7f}, .render = Size {1280, 720}});
	f.Frames(d, 1);
	CHECK(f.region[44] == 1280 && f.region[45] == 720 && f.scale[0] == 0.6f && f.scale[1] == 0.7f);
	f.Frames(d, 5);
	CHECK(Lines("render_forced") == 1 && Lines("drs_region") == 1 && Lines("drs_table") == 0); // (written once: the game did not write again)
	f.region[44] = 2560; // now it does, each of the two alone
	f.Frames(d, 1);
	f.region[45] = 1440;
	f.Frames(d, 1);
	CHECK(f.region[44] == 1280 && f.region[45] == 720);
}
