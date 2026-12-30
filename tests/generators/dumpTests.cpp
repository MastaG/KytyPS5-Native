// The generators' diagnostic dumps on disk: no file is written over, and each says what it holds.
#include "generators/fsr3World.h"
#include "generators/makoWorld.h"
#include "picture/check.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

using GeneratorTests::Fsr3World;
using GeneratorTests::MakoWorld;
namespace fs = std::filesystem;

namespace {
struct Folder {
	Folder() {
		path = MakoWorld::Folder() + "/dumps";
		fs::create_directory(path);
	}
	~Folder() { fs::remove_all(path); }
	[[nodiscard]] std::string Text(const std::string& name) const {
		std::ifstream     in(path + "/" + name);
		std::stringstream text;
		text << in.rdbuf();
		return text.str();
	}
	std::string path;
};
} // namespace

// The presenter makes a new generator while the dump time of the one before is still due (30 s): it dumps again, beside the first files.
PICTURE_TEST(Fsr3DumpsKeepTheirFiles) {
	const Folder                             folder;
	Picture::FrameGen::Fsr3::Settings settings;
	settings.dump = {.dir = folder.path, .at_seconds = {0.0}, .frames = 2};
	Fsr3World w(settings);
	w.size = w.hudless = {320, 180};
	w.guides           = {64, 64};
	for (int i = 0; i < 4; i++) (void)w.Fixed();
	CHECK(w.dumps == 2);
	w.Remake();
	for (int i = 0; i < 4; i++) (void)w.Fixed();
	CHECK(w.dumps == 4);
	const auto lines = [&] { // (written by threads of their own)
		const std::string text = folder.Text("fg-dump.jsonl");
		return std::count(text.begin(), text.end(), '\n');
	};
	for (int i = 0; i < 2000 && lines() < 4; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	CHECK(lines() == 4);
	for (int n = 0; n < 4; n++) {
		CHECK(fs::file_size(folder.path + "/fg-00" + std::to_string(n) + ".bin") > 0);
		CHECK(folder.Text("fg-dump.jsonl").find("{\"n\":" + std::to_string(n) + ",") != std::string::npos);
	}
}

// At a working height the picture without HUD is there at the frame's size, at the small one, or both: a dump holds this frame's at the
// frame's size, or none.
void DumpsWithoutHud(bool own_queue) {
	const Folder                      folder;
	Picture::FrameGen::Fsr3::Settings settings;
	settings.dump           = {.dir = folder.path, .at_seconds = {0.0}, .frames = 3};
	settings.working_height = 720;
	settings.own_queue      = own_queue;
	{
		Fsr3World w(settings);
		w.size   = {1920, 1080};
		w.guides = {64, 64};
		w.hudless = {1920, 1080};
		CHECK(!w.Fixed() && w.Fixed() && w.dumps == 1);
		w.hudless = {1280, 720}; // the one of the frame before is still there at the full size
		CHECK(w.Fixed() && w.dumps == 2);
		w.hud_free = false;
		CHECK(w.Fixed() && w.dumps == 3);
	}
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
	const auto lines = [&] { return folder.Text("fg-dump.jsonl"); };
	const auto done  = [&] {
		const std::string text = lines();
		return std::count(text.begin(), text.end(), '\n') == 3;
	};
	for (int i = 0; i < 2000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	CHECK(done());
	std::istringstream in(lines());
	for (std::string line; std::getline(in, line);) CHECK(line.ends_with(line.starts_with("{\"n\":0,") ? "\"hudless\":1}" : "\"hudless\":0}"));
}
PICTURE_TEST(Fsr3DumpsWithoutHudAtItsSize) {
	for (const bool own_queue: {false, true}) DumpsWithoutHud(own_queue);
}

void MakoDumps(bool own_queue) {
	const Folder                         folder;
	Picture::FrameGen::Mako::RuntimeSettings settings;
	settings.dump      = {.dir = folder.path, .at = {0.0}, .frames = 1};
	settings.own_queue = own_queue;
	for (int life = 0; life < 2; life++) {
		MakoWorld w(settings);
		w.size   = {320, 180};
		w.guides = {64, 64};
		for (int i = 0; i < 6; i++) (void)w.Fixed();
	}
	CHECK(folder.Text("mako-000.txt") == "frame 320 180 format 64 flow 64 64 t 0.5 hud 1 holdout 0\n");
	CHECK(folder.Text("mako-001.txt") == folder.Text("mako-000.txt") && !fs::exists(folder.path + "/mako-002.txt"));
	CHECK(fs::file_size(folder.path + "/mako-001-gen.raw") == 320u * 180 * 4 && fs::file_size(folder.path + "/mako-001-flow.raw") == 64u * 64 * 32);
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
}
PICTURE_TEST(MakoDumpsKeepTheirFiles) {
	for (const bool own_queue: {false, true}) MakoDumps(own_queue);
}

// At the dynamic cadence a frame lies anywhere between its two.
PICTURE_TEST(MakoDumpsSayTheTime) {
	const Folder                         folder;
	Picture::FrameGen::Mako::RuntimeSettings settings;
	settings.dump = {.dir = folder.path, .at = {0.0}, .frames = 1};
	{
		MakoWorld w(settings);
		w.size   = {320, 180};
		w.guides = {64, 64};
		for (int i = 0; i < 2; i++) (void)w.Dynamic(0.25f);
	}
	CHECK(folder.Text("mako-000.txt") == "frame 320 180 format 64 flow 64 64 t 0.25 hud 1 holdout 0\n");
}
