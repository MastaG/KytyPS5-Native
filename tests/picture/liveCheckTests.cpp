#include "graphics/picture/adapters/liveCheck.h"
#include "picture/check.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <unistd.h>

using namespace Picture;
using namespace Picture::Adapters;
using Failure = LiveCheck::Failure;

namespace {
Gpu::Texture Image(uint32_t w, uint32_t h, uint64_t address, uint32_t format = 71) {
	Gpu::Texture t {};
	t.fields[0] = static_cast<uint32_t>(address >> 8u);
	t.fields[1] = static_cast<uint32_t>(address >> 40u) | (((w - 1u) & 3u) << 30u) | (format << 20u);
	t.fields[2] = ((w - 1u) >> 2u) | ((h - 1u) << 14u);
	t.fields[3] = (9u << 28u) | (27u << 20u) | 0xfacu;
	return t;
}
// 1920x1080 in images of 2560x1440, to 3840x2160.
std::unique_ptr<CapturedFrame> Good() {
	auto f = std::make_unique<CapturedFrame>();
	for (unsigned i = 0; i < kSourceCount; i++) {
		f->res[i].present = true;
		f->res[i].t       = Image(2560, 1440, 0x100000000ull + i * 0x10000000ull);
	}
	f->res[kOutput].t = Image(3840, 2160, 0x200000000ull);
	f->n.render       = {1920, 1080};
	f->n.output       = {3840, 2160};
	return f;
}
std::string Why(const std::unique_ptr<CapturedFrame>& f, const CheckRules& rules = {}) { return Unfit(*f, rules); }

int  g_passed = 0, g_gave_up = 0;
void CountPassed() { g_passed++; }
void CountGaveUp() { g_gave_up++; }
struct Quiet {
	Quiet() {
		LogSetSink([](const char*) {});
		g_passed = g_gave_up = 0;
	}
	~Quiet() { LogSetSink(nullptr); }
};
const LiveCheck::Events kCount {.passed = CountPassed, .gave_up = CountGaveUp};
} // namespace

PICTURE_TEST(LiveCheckImages) {
	CHECK(Why(Good()).empty() && Why(Good(), {.taa = true}).empty());
	for (const unsigned i: {kColor, kDepth, kMotion, kReactive, kComposition, kOutput}) {
		auto f            = Good();
		f->res[i].present = false;
		CHECK(Why(f) == std::string(kNames[i]) + " not supplied");
		CHECK(Why(f, {.taa = true}).empty() == (i == kReactive || i == kComposition)); // a TAA has no masks
	}
	auto f                  = Good();
	f->res[kExposure].present = false; // the game may leave it out
	CHECK(Why(f).empty());
	f->res[kDepth].t = Image(2560, 1440, 0x110000000ull, 133); // compressed
	CHECK(Why(f).find("r_input_depth is not a plain 2D image in a handled format (format 133)") == 0);
	f                 = Good();
	f->res[kMotion].t = Image(2560, 1440, 0x120000000ull, 133);
	CHECK(!Why(f).empty() && Why(f, {.motion_rebuilt = true}).empty());
	f->res[kDepth].t = Image(2560, 1440, 0x110000000ull, 133);
	CHECK(Why(f, {.motion_rebuilt = true}).find("r_input_depth is not") == 0); // the motion alone is
}

PICTURE_TEST(LiveCheckSizes) {
	auto f       = Good();
	f->n.render  = {2560, 1440}; // the whole image
	CHECK(Why(f).empty());
	f->n.render.w++;
	CHECK(Why(f) == "render size outside the colour input");
	for (const Size render: {Size {1920, 0}, Size {0, 1080}, Size {1920, 1441}}) {
		f->n.render = render;
		CHECK(Why(f) == "render size outside the colour input");
	}
	f             = Good();
	f->n.output.h = 2159;
	CHECK(Why(f) == "output size differs from the output image");
	const auto to = [](Size output) { // from 1920x1080
		auto good            = Good();
		good->res[kOutput].t = Image(output.w, output.h, 0x200000000ull);
		good->n.output       = output;
		return Why(good);
	};
	for (const Size fine: {Size {1920, 1080}, Size {8192, 8192}}) CHECK(to(fine).empty());
	for (const Size bad: {Size {1919, 1080}, Size {1920, 1079}, Size {8193, 4320}, Size {3840, 8193}}) CHECK(to(bad) == "implausible output size");
	f                 = Good();
	f->res[kColor].t  = f->res[kOutput].t; // a pass in place: only a TAA can be one
	CHECK(Why(f).empty() && Why(f, {.taa = true}).find("output is its colour input") == 0);
}

PICTURE_TEST(LiveCheckPasses) {
	const Quiet quiet;
	LiveCheck   check(kCount);
	const auto  good = Good();
	auto        bad  = Good();
	bad->n.render    = {};
	for (int i = 0; i < 59; i++) check.Frame(*good, {});
	check.Frame(*bad, {}); // neither helps nor starts it anew
	CHECK(!check.Passed() && g_passed == 0);
	check.Frame(*good, {});
	CHECK(check.Passed() && g_passed == 1 && check.GoodFrames() == 60);
	for (int i = 0; i < 700; i++) {
		check.Frame(*good, {});
		check.Frame(*bad, {});
	}
	CHECK(g_passed == 1 && g_gave_up == 0 && !check.GaveUp()); // once is enough
	const auto r = check.Result();
	CHECK(r.passed && r.good == 760 && r.refused == 701 && r.mismatched == 0);
	CHECK((r.render == Size {1920, 1080}) && (r.output == Size {3840, 2160}) && r.formats[kColor] == 71);
}

PICTURE_TEST(LiveCheckGivesUp) {
	const Quiet quiet;
	LiveCheck   check(kCount);
	for (int i = 0; i < 599; i++) check.Failed(i % 2 != 0 ? Failure::Mismatch : Failure::Refused, "reason " + std::to_string(i));
	CHECK(!check.GaveUp() && g_gave_up == 0);
	check.Failed(Failure::Refused, "the last one");
	CHECK(check.GaveUp() && g_gave_up == 1);
	check.Failed(Failure::Refused, "one more");
	CHECK(check.GaveUp() && g_gave_up == 1 && check.Result().reason == "one more");
	CHECK(check.Result().refused == 302 && check.Result().mismatched == 299);
	const auto good = Good();
	for (int i = 0; i < 60; i++) check.Frame(*good, {});
	CHECK(check.Passed() && g_passed == 1); // another scene can still pass
}

PICTURE_TEST(LiveCheckJitter) {
	const Quiet quiet;
	LiveCheck   check(kCount);
	check.JitterRefused(3.5f, -0.25f, 1.0f);
	for (int i = 0; i < 118; i++) check.JitterRefused(9, 9, 1);
	CHECK(!check.JitterIsRefused());
	check.JitterRefused(9, 9, 1);
	CHECK(check.JitterIsRefused() && check.Result().reason == "the jitter read is 3.5, -0.25 pixels, more than 1"); // the first of the row
	check.JitterFine();
	CHECK(!check.JitterIsRefused());
	check.JitterRefused(2, 0, 1);
	CHECK(check.Result().reason == "the jitter read is 2, 0 pixels, more than 1");
}

PICTURE_TEST(LiveCheckResultFile) {
	CHECK(CheckResultPath("") == "" && CheckResultPath("/p/a.json") == "/p/a.runtime.json" && CheckResultPath("/p/a") == "/p/a.runtime.json");
	CHECK(CheckResultPath("/p/profile") == "/p/profile.runtime.json");
	const std::string path = "/tmp/picture_live_check." + std::to_string(getpid()) + ".json";
	const auto        read = [&path] {
		std::ifstream in(path);
		return nlohmann::json::parse(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
	};
	CheckResult r;
	r.reason           = "no colour";
	r.refused          = 600;
	r.formats[kOutput] = 71;
	r.render           = {1920, 1080};
	WriteCheckResult(path, {"5a", "a title"}, r);
	auto j = read();
	CHECK(j["schema"] == "kyty-upscaler-runtime" && j["schema_version"] == 1 && j["sha256"] == "5a" && j["title"] == "a title");
	CHECK(j["runtime_bindings_verified"] == false && j["reason"] == "no colour" && j["rejected_invocations"] == 600);
	CHECK(j["formats"].size() == kSourceCount && j["formats"]["rw_upscaled_output"] == 71 && j["render_size"] == nlohmann::json({1920, 1080}));
	CHECK(!j.contains("last_failure") && j["at"].get<std::string>().size() == 20);

	r.passed = true;
	WriteCheckResult(path, {"5a", "a title"}, r);
	j = read();
	CHECK(j["runtime_bindings_verified"] == true && j["reason"] == "");
	r.passed = false;
	r.reason = "another scene";
	WriteCheckResult(path, {"5a", "a title"}, r);
	j = read();
	CHECK(j["runtime_bindings_verified"] == true && j["reason"] == "" && j["last_failure"] == "another scene"); // a pass stays

	std::ofstream(path) << R"({"runtime_bindings_verified":true,"at":"then"})";
	WriteCheckResult(path, {"5a", "a title"}, r);
	CHECK(read()["at"] == "then"); // with the time it was made
	for (const char* no_time: {R"({"runtime_bindings_verified":true})", R"({"runtime_bindings_verified":true,"at":5})"}) {
		std::ofstream(path) << no_time;
		WriteCheckResult(path, {"5a", "a title"}, r);
		j = read();
		CHECK(j["runtime_bindings_verified"] == true && j["at"] == "");
	}
	for (const char* no_pass: {"not json", "[]", "{}", R"({"runtime_bindings_verified":"yes"})", R"({"runtime_bindings_verified":false})"}) {
		std::ofstream(path) << no_pass;
		WriteCheckResult(path, {"5a", "a title"}, r);
		j = read();
		CHECK(j["runtime_bindings_verified"] == false && j["reason"] == "another scene");
	}
	std::remove(path.c_str());
	WriteCheckResult("", {}, r); // nowhere
}
