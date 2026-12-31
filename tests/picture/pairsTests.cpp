// Which pairs a generator gets (pairs.h), and what is said of it all (shownCounts.h, paceLog.h, the switches).
#include "graphics/picture/control/cadenceSwitches.h"
#include "graphics/picture/framegen/paceLog.h"
#include "graphics/picture/framegen/pairs.h"
#include "graphics/picture/framegen/shownCounts.h"
#include "picture/check.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <thread>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <utility>

using namespace Picture::FrameGen;

namespace {
constexpr uint64_t kA = 11, kB = 12, kC = 13; // three frames
constexpr Look kLook {{3840, 2160}, 64, 4};

PairFrame F(uint64_t id, bool guides = true, Look look = kLook) {
	return {id, look, guides};
}
std::string FileText(const std::string& path) {
	std::ifstream in(path);
	return {std::istreambuf_iterator<char>(in), {}};
}
} // namespace

PICTURE_TEST(PairsInOrder) {
	PairChain  chain;
	const auto a = F(kA), b = F(kB), c = F(kC);
	CHECK(chain.Judge(true, a, nullptr) == Pairing::Alone);
	CHECK(chain.Judge(true, a, &b) == Pairing::StartsOver); // the first pair
	chain.Given(kA, kB);
	CHECK(chain.Judge(true, a, &b) == Pairing::Held);
	CHECK(chain.Judge(true, b, &c) == Pairing::Follows);
	CHECK(chain.Judge(true, a, &c) == Pairing::StartsOver); // the frame between was given up
	chain.Given(kB, kC);
	CHECK(chain.Judge(true, a, &b) == Pairing::StartsOver && chain.Judge(true, b, &c) == Pairing::Held);
	chain.Forget();
	CHECK(chain.Judge(true, b, &c) == Pairing::StartsOver && chain.Judge(true, c, &a) == Pairing::StartsOver);
	CHECK(MustBeGiven(Pairing::Follows) && MustBeGiven(Pairing::StartsOver) && !MustBeGiven(Pairing::Held) && !MustBeGiven(Pairing::NoGuides));
}

PICTURE_TEST(PairsKnownByNumber) { // the pool hands out an object again: the frame in it is another one, and frames between are missing
	PairChain chain;
	chain.Given(kA, kB);
	const auto again = F(kB + 40), next = F(kB + 41);
	CHECK(chain.Judge(true, again, &next) == Pairing::StartsOver);
}

PICTURE_TEST(PairsRefused) {
	PairChain  chain;
	const auto a = F(kA);
	const auto unlike = [&](Look look) {
		const auto b = F(kB, true, look);
		return chain.Judge(true, a, &b) == Pairing::Unlike;
	};
	CHECK(unlike({{1920, 2160}, 64, 4}) && unlike({{3840, 1080}, 64, 4}) && unlike({{3840, 2160}, 37, 4}) && unlike({{3840, 2160}, 64, 0}) && !unlike(kLook));
	const auto bare = F(kB, false);
	CHECK(chain.Judge(true, a, &bare) == Pairing::NoGuides);
	const auto bare_a = F(kA, false), b = F(kB);
	CHECK(chain.Judge(true, bare_a, &b) == Pairing::StartsOver); // only the second frame's guides are read
	CHECK(chain.Judge(false, a, &b) == Pairing::NoGenerator);
	chain.Given(kA, kB);
	CHECK(chain.Judge(true, a, &bare) == Pairing::Held && chain.Judge(false, a, &b) == Pairing::NoGenerator); // its guides went with the pair
}

PICTURE_TEST(PairsAsBefore) { // the old conditions, for every state there is
	constexpr uint64_t ids[] = {kA, kB, kC, 0};
	for (int n = 0; n < 4 * 4 * 3 * 3 * 16; n++) {
		const uint64_t pair_a = ids[n % 4], pair_b = ids[n / 4 % 4], a = ids[n / 16 % 3], b = ids[n / 48 % 3];
		const int  bits = n / 144;
		const bool generator = bits & 1, has_b = bits & 2, guides = bits & 4, alike = bits & 8;
		PairChain  chain;
		chain.Given(pair_a, pair_b);
		const PairFrame first {a, kLook, true}, second {b, alike ? kLook : Look {}, guides};
		const Pairing   p = chain.Judge(generator, first, has_b ? &second : nullptr);

		const bool usable = generator && has_b && alike;
		const bool ready  = has_b && pair_a == a && pair_b == b;
		CHECK((p == Pairing::NoGuides) == (usable && !ready && !guides));
		CHECK(MustBeGiven(p) == (usable && !ready && guides));
		CHECK((p == Pairing::Held) == (usable && ready));
		CHECK(!MustBeGiven(p) || (p == Pairing::Follows) == (pair_b == a));
	}
}

PICTURE_TEST(ShownCountsLine) {
	ShownCounts c;
	CHECK(c.Shown(true, 100.0).empty()); // the first one starts the time
	for (int i = 0; i < 9; i++) CHECK(c.Shown(i % 2 == 0, 100.0 + 0.5 * i).empty());
	CHECK(c.Shown(false, 104.999).empty());
	CHECK(c.Shown(true, 105.0) == "[frame generation] 5.0 s: 7 generated + 5 real presents (1.4 + 1.0 per second)\n");
	c.dynamic = {.vblanks = 1, .between = 2, .wanted = 3, .apart = {90, 4, 5, 6, 7}, .pairs = 8, .started_over = 9, .refused = 10, .no_guides = 11, .not_shown = 12, .frames = 13, .unknown = 14};
	CHECK(c.Shown(true, 109.9).empty() && c.dynamic.vblanks == 1);
	CHECK(c.Shown(false, 115.0) == "[frame generation] 10.0 s: 1 generated + 1 real presents (0.1 + 0.1 per second)\n"
	                               "[frame generation] dynamic: 1 ticks, 2 between frames (3 wanted), gaps 1:4 2:5 3:6 4+:7; 8 advances (9 resets, 10 failed), "
	                               "11 without guides, 12 priming; 13 frames, 14 untagged\n");
	CHECK(c.dynamic.vblanks == 0 && c.dynamic.unknown == 0);
	CHECK(c.Shown(true, 120.0) == "[frame generation] 5.0 s: 1 generated + 0 real presents (0.2 + 0.0 per second)\n"); // both counted anew
}

PICTURE_TEST(ShownIntervals) {
	ShownCounts c;
	const auto  line = [&c](double now) { // the second one, if there are two
		const std::string text = c.Shown(true, now);
		const size_t      end  = text.find('\n') + 1;
		return text.substr(end);
	};
	CHECK(line(100.0).empty());
	double t = 100;
	c.At(t);
	for (int i = 0; i < 40; i++) c.At(t += i % 2 == 0 ? 0.030 : 0.002); // the real frame right before the next generated one
	CHECK(line(105.0) == "[frame generation] pacing: 16.0 ms between pictures (90 % within 2.0-30.0)\n");
	for (int i = 0; i < 38; i++) c.At(t += 0.016);
	c.At(t += 0.020);
	c.At(t += 0.012); // one in twenty at either end does not count
	c.At(t += 0.3);   // a pause
	c.Break();
	c.At(t += 0.1);   // another picture was between
	c.At(t += 0.016);
	c.pace = {.on_time = 18, .early = 1, .late = 2, .latency = 0.0054, .lead = 0.0005};
	CHECK(line(110.0) == "[frame generation] pacing: 16.0 ms between pictures (90 % within 16.0-16.0), real frames: 18 at their time, 1 early (the next flip "
	                     "came first), 2 late (over 1 ms); a generated one done 5.4 ms after its flip, lead 0.50 ms\n");
	CHECK(line(115.0).empty() && c.pace.on_time == 0); // all counted anew
	c.pace.early = 3;
	CHECK(line(120.0) == "[frame generation] pacing: real frames: 0 at their time, 3 early (the next flip came first), 0 late (over 1 ms); a generated one "
	                     "done 0.0 ms after its flip, lead 0.00 ms\n");
	for (int i = 0; i < 5000; i++) c.At(t += 0.001); // bounded: the rest is left out
	for (int i = 0; i < 5000; i++) c.At(t += 0.002);
	CHECK(line(125.0).starts_with("[frame generation] pacing: 1.0 ms between pictures (90 % within 1.0-1.0)"));
}

PICTURE_TEST(ShownRefreshes) {
	ShownCounts c;
	double      now = 100;
	int64_t     at  = 0;
	const auto  held = [&](std::initializer_list<int> row, bool real_first, int times) { // refreshes from each picture to the next, generated and real in turn
		bool generated = !real_first;
		for (int i = 0; i < times; i++) {
			for (const int n: row) {
				c.At(now += 0.008 * n);
				c.Held(at, generated);
				at += n;
				generated = !generated;
			}
		}
		const std::string text = c.Shown(true, now += 6);
		const size_t      from = text.find("; refreshes held");
		return from == std::string::npos ? std::string() : text.substr(from, text.find('\n', from) - from);
	};
	(void)c.Shown(true, now);
	CHECK(held({2, 2}, false, 50) == "; refreshes held (generated/real): 2/2 100 %");
	c.Break();
	CHECK(held({1, 2, 1, 2, 1, 1}, false, 20) == "; refreshes held (generated/real): 1/2 68 %, 1/1 32 %");
	c.Break();
	for (int i = 0; i < 30; i++) { // the game's frames alone
		c.At(now += 0.016);
		c.Held(at += i % 3 == 0 ? 4 : 2, false);
	}
	const std::string alone = c.Shown(false, now += 6);
	CHECK(alone.find("; refreshes held (generated/real): 2 69 %, 4 31 %\n") != std::string::npos);
	c.Break();
	c.At(now);
	c.Held(at + 1, true);
	c.Held(at + 2, true); // two generated ones between two frames
	c.Held(at + 3, false);
	c.Held(at + 40, false); // a pause
	c.At(now + 0.01);
	CHECK(c.Shown(false, now + 6).find("held (generated/real): 1 100 %") != std::string::npos);
}

PICTURE_TEST(PaceLogLines) {
	const std::string path  = std::filesystem::temp_directory_path() / ("kyty-pace-" + std::to_string(::getpid()));
	const auto        lines = [&path] {
		const std::string text = FileText(path);
		return static_cast<uint64_t>(std::count(text.begin(), text.end(), '\n'));
	};
	{
		PaceLog off("");
		off.Line('F', 1);
		PaceLog log(path);
		CHECK(!std::filesystem::exists(path)); // made with the first line
		log.Line('F', 12.3456789);
		log.Line('R', 12.5, 0);
		log.Line('C', -1.25, 2);
	}
	CHECK(FileText(path) == "F 12.345679\nR 12.500000 0\nC -1.250000 2\n");
	{
		PaceLog log(path);
		for (int i = 0; i < 256; i++) log.Line('T', i);
		CHECK(FileText(path).ends_with("T 255.000000\n")); // on disk already
		for (uint64_t i = 256; i < PaceLog::kLines + 10; i++) log.Line('T', 1);
		CHECK(lines() == PaceLog::kLines); // the last one is on disk too
	}
	CHECK(lines() == PaceLog::kLines); // and there is no other
	std::filesystem::remove(path);
	{
		PaceLog few(path, 3); // from several threads (FKAT)
		few.Words('N', "%d real %s", 7, "x");
		std::thread other([&few] { few.Words('V', "%d", 7); });
		other.join();
		few.Line('F', 1);
		few.Words('V', "%d", 8);
	}
	const std::string text = FileText(path);
	double            at   = 0;
	CHECK(lines() == 3 && std::sscanf(text.c_str(), "N %lf 7 real x\nV ", &at) == 1 && std::abs(at - Picture::MonoSec()) < 60 && text.ends_with(" 7\nF 1.000000\n"));
	std::filesystem::remove(path);
	{ // what was written is on the disk soon, also when no more than that comes for a while and then the process is killed
		PaceLog slow(path);
		slow.Line('F', 1);
		slow.Line('F', 2);
		std::this_thread::sleep_for(std::chrono::duration<double>(PaceLog::kFlushSec * 1.1));
		slow.Line('F', 3);
		CHECK(lines() == 3);
	}
	std::filesystem::remove(path);
	{ // a title that is left: quick_exit, with threads that still write
		const pid_t child = ::fork();
		if (child == 0) {
			auto* const log = new PaceLog(path);
			log->KeepToTheEnd();
			for (int i = 0; i < 300; i++) log->Line('F', i);
			std::quick_exit(0);
		}
		int status = -1;
		CHECK(child > 0 && ::waitpid(child, &status, 0) == child && status == 0);
		CHECK(lines() == 300 && FileText(path).ends_with("F 299.000000\n"));
	}
	std::filesystem::remove(path);
	PaceLog nowhere("/nonexistent/directory/log");
	nowhere.Line('F', 1);
	nowhere.Line('F', 1);
}

PICTURE_TEST(CadenceSwitchValues) {
	using Picture::Control::DynamicClockSmoothFrom;
	CHECK(DynamicClockSmoothFrom(nullptr) && DynamicClockSmoothFrom("") && DynamicClockSmoothFrom("smooth") && !DynamicClockSmoothFrom("tick"));
	using Picture::Control::DynamicEveryRealFrom;
	CHECK(DynamicEveryRealFrom(nullptr) && DynamicEveryRealFrom("") && DynamicEveryRealFrom("1") && !DynamicEveryRealFrom("0"));
}

namespace {
std::map<std::string, std::string> g_pace_env;
Picture::Control::PaceVariables    Pace(std::map<std::string, std::string> env) {
	g_pace_env = std::move(env);
	return Picture::Control::PaceVariablesFrom([](const char* name) -> const char* {
		const auto it = g_pace_env.find(name);
		return it == g_pace_env.end() ? nullptr : it->second.c_str();
	});
}
} // namespace

PICTURE_TEST(FkatSwitch) {
	CHECK(!Pace({}).fkat && !Pace({{"KYTY_FKAT", "0"}}).fkat && !Pace({{"KYTY_FKAT", ""}}).fkat && Pace({{"KYTY_FKAT", "1"}}).fkat);
	CHECK(!Pace({{"KYTY_FKAT", "1"}}).fkat_pass && !Pace({{"KYTY_FKAT_PASS", "0"}}).fkat_pass && Pace({{"KYTY_FKAT_PASS", "1"}}).fkat_pass);
	const std::string log = std::filesystem::temp_directory_path() / ("kyty-fkat-" + std::to_string(::getpid()) + ".log");
	CHECK(Picture::Control::FkatFileBeside(log).empty() && Picture::Control::FkatFileBeside("").empty() && Picture::Control::FkatFileBeside("/dev/null").empty() && Picture::Control::FkatFileBeside("pipe:[12]").empty());
	std::ofstream(log) << "x";
	CHECK(Picture::Control::FkatFileBeside(log) == log.substr(0, log.size() - 4) + ".fkat.txt");
	std::filesystem::remove(log);
}

PICTURE_TEST(PaceSwitches) {
	using Picture::FrameGen::PaceMode;
	using Picture::FrameGen::PaceSettings;
	const auto usual = Pace({});
	CHECK(usual.settings == PaceSettings {} && usual.settings.On() && usual.log_file.empty() && usual.former.empty());
	CHECK(usual.settings.mode == PaceMode::Midway && usual.settings.lead && usual.settings.draw_ahead && usual.settings.hold);
	CHECK(!Pace({{"KYTY_FRAMEGEN_HOLD", "0"}}).settings.hold && Pace({{"KYTY_FRAMEGEN_HOLD", "1"}}).settings.hold && Pace({{"KYTY_MAKO_FG_HOLD", "0"}}).settings.hold);
	// Each means the same under its name and under the former one, which counts only without the other, and is told.
	for (const bool former: {false, true}) {
		const std::string begins = former ? "KYTY_MAKO_FG_" : "KYTY_FRAMEGEN_", other = former ? "KYTY_FRAMEGEN_" : "KYTY_MAKO_FG_";
		const auto        is     = [&](const char* name, const char* value) {
			const auto p = Pace({{begins + name, value}});
			CHECK(p.former == (former && value[0] != '\0' ? " " + begins + name : ""));
			return p;
		};
		CHECK(is("PACE", "").settings.mode == PaceMode::Midway && is("PACE", "0").settings.mode == PaceMode::Off);
		CHECK(is("PACE", "1").settings.mode == PaceMode::Halfway && is("PACE", "2").settings.mode == PaceMode::Midway);
		for (const char* name: {"PACE_LEAD", "DRAW_AHEAD"}) {
			const auto on = [&](const char* value) {
				const auto s = is(name, value).settings;
				CHECK(s.mode == PaceMode::Midway && (std::string(name) == "PACE_LEAD" ? s.draw_ahead : s.lead)); // that one alone
				return std::string(name) == "PACE_LEAD" ? s.lead : s.draw_ahead;
			};
			CHECK(on("") && on("1") && !on("0") && !on("off"));
		}
		CHECK(is("PACE_LOG", "/a").log_file == "/a" && is("PACE_LOG", "/a").settings == PaceSettings {});
		CHECK(!is("PACE_LOG", "/a").fkat);
		const auto both = Pace({{"KYTY_FRAMEGEN_PACE", "1"}, {"KYTY_MAKO_FG_PACE", "0"}});
		CHECK(both.settings.mode == PaceMode::Halfway && both.former.empty());
		CHECK(Pace({{other + "PACE", ""}, {begins + "PACE", "0"}}).settings.mode == PaceMode::Off); // an empty one is not set
	}
	CHECK(Pace({{"KYTY_MAKO_FG_PACE", "0"}, {"KYTY_MAKO_FG_DRAW_AHEAD", "0"}}).former == " KYTY_MAKO_FG_PACE KYTY_MAKO_FG_DRAW_AHEAD"); // one line for all
}
