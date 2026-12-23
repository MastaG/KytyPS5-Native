// Nobody who wants an object waits for a line of its log, or for what it asks of others: while one is written, another thread uses the object, and
// has to come back before the line is through. The objects that take more to set up have such a test beside their others: HdrHud, TierNote.
#include "graphics/picture/adapters/calibration/measurement.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/hud/passFinder.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/adapters/taa/depthDonor.h"
#include "graphics/picture/adapters/taa/diagnostics.h"
#include "graphics/picture/adapters/taa/keepTaa.h"
#include "graphics/picture/adapters/taa/outputPick.h"
#include "graphics/picture/ledger/writerSearch.h"
#include "picture/check.h"
#include "picture/images.h"
#include "picture/meanwhile.h"
#include "picture/shaders.h"

#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace Picture;
using namespace Picture::Adapters;
using namespace PictureTests;

PICTURE_TEST(LogLaterWritesAtItsEnd) {
	static std::vector<std::string> lines;
	LogSetSink([](const char* line) { lines.emplace_back(line); });
	{
		LogLater say;
		say("%d", 1);
		say("%s", "%d");
		CHECK(lines.empty());
	}
	CHECK((lines == std::vector<std::string> {"1", "%d"}));
	lines.clear();
	{
		LogLater first; // (a caller's, with whoever it calls)
		LogJson("a");
		{
			LogLater second;
			second("b");
		}
		first("c");
		LogJson("d");
		std::thread([] { LogJson("another thread's"); }).join();
		CHECK((lines == std::vector<std::string> {"another thread's"}));
	}
	LogJson("e");
	LogSetSink(nullptr);
	CHECK((lines == std::vector<std::string> {"another thread's", "a", "b", "c", "d", "e"}));
}

PICTURE_TEST(QuietLockIsFreeForTheLog) {
	std::mutex mutex;
	Meanwhile  other([&] { std::lock_guard lock(mutex); });
	{
		const QuietLock lock(mutex);
		LogJson("a line of whoever is called under it");
	}
	CHECK(other.AtOnce(1));
}

PICTURE_TEST(LockOfThePacketsIsFreeForTheLog) {
	Pssr::PacketRoute route;
	Meanwhile         other([&] { (void)route.Now(); });
	Pssr::Arrival     packet;
	route.Done(packet, Pssr::Outcome::None, Pssr::Reason::Busy, Pssr::Mode::HlxHdr, 1);
	CapturedFrame frame;
	frame.pssr_pack = 1;
	route.NoteColourWay(packet, frame, nullptr);
	const float projection[16] {};
	route.ProjectionSeen(projection);
	(void)route.FieldOfView(packet, true);
	CHECK(other.AtOnce(3));
}

PICTURE_TEST(LockOfTheTaaIsFreeForTheLog) {
	const Shaders       shaders({{0x1000, 0xa1}, {0x2000, 7}});
	Facts::TitleProfile title;
	title.taa.emplace().shader = 0xa1;
	Calibration::Calibrator calibrator({});
	Taa::Adapter            taa(title, {}, calibrator);
	Meanwhile               other([&] { (void)taa.RoleOf(0x2000); });
	CHECK(taa.RoleOf(0x1000) == Taa::Adapter::Role::Taa && other.AtOnce(1));
}

// The thread that translates leaves a frame's constants there while the pictures are gone through, which takes long and writes lines.
PICTURE_TEST(LockOfTheMeasurementIsFreeForTheConstants) {
	Calibration::Measurement m({.blocks = {}, .jitter_from_image = true});
	Meanwhile                other([&] { m.AddConstants(1, {1920, 1080}, std::nullopt); });
	for (int picture = 0; picture < 120; picture++) (void)m.AddPicture({}); // (the fits after 60 and 120, and how far it is after 120)
	CHECK(other.AtOnce(3));
}

PICTURE_TEST(LockOfTheDepthIsFreeForTheLog) {
	const Shaders   shaders({{0x1000, 0xa1}});
	Taa::DepthDonor donor;
	const auto      depth = Image(1920, 1080, 22, 0x5000000);
	donor.Wrote(0x5000000, {1920, 1080}, 0);
	Meanwhile other([&] { donor.Wrote(0x6000000, {1920, 1080}, 0); });
	donor.Dispatched(0x1000, depth.fields, 0xffu);
	CHECK(other.AtOnce(1));
	(void)donor.For({1920, 1080});
	CHECK(other.AtOnce(2));
}

PICTURE_TEST(LockOfTheOutputsIsFreeForTheLog) {
	for (const uint64_t others: {1, 2}) { // the history is always the first of the two, or either in turn
		Taa::OutputPick outputs;
		Meanwhile       other([&] { outputs.Observe({1, 2}, 0); });
		for (uint64_t run = 0; run < 40; run++) outputs.Observe({1, 2}, 1 + run % others);
		CHECK(outputs.Decided() == (others == 1) && other.AtOnce(1));
	}
}

PICTURE_TEST(LockOfThePassesThatKeepTheTaaIsFreeForTheLog) {
	const Shaders shaders({{0x1000, 0xa1}, {0x2000, 0xb2}});
	Taa::KeepTaa  keep({.passes = {0xa1}, .log = true});
	keep.Saw(0x2000, true, {});
	Meanwhile other([&] { keep.Saw(0x2000, true, {}); });
	keep.Saw(0x1000, true, {});
	CHECK(other.AtOnce(1));
}

PICTURE_TEST(LockOfTheLastPassIsFreeForTheLog) {
	const Shaders              shaders({});
	Composite::LastPassShaders passes;
	for (uint64_t i = 1; i <= 4097; i++) Shaders::All()[i << 8u] = i;
	for (uint64_t i = 1; i <= 4096; i++) (void)passes.Of(i << 8u, {});
	Meanwhile other([&] { (void)passes.Of(0x100, {}); });
	(void)passes.Of(4097u << 8u, {}); // more than it remembers
	CHECK(other.AtOnce(1));
}

// Which passes reach an image: a line for each, and at most 512.
PICTURE_TEST(LockOfTheDiagnosticsIsFreeForTheLog) {
	const auto       image = Image(64, 64, kR32f, 0x5000000);
	const auto       pass  = [&](uint64_t shader) { return Taa::Pass {.shader = shader, .ud = image.fields, .have = 0xffu}; };
	const Shaders    shaders({});
	Taa::Diagnostics find({.find_image = 0x5000000});
	Meanwhile        other([&] { find.OtherPass(pass(0x100)); }); // (that shader is known by then)
	for (uint64_t i = 1; i <= 600; i++) find.OtherPass(pass(i << 8u));
	CHECK(other.AtOnce(512));
}

PICTURE_TEST(LockOfThePassFinderIsFreeForWhomItTells) {
	const Shaders       shaders({{0x1000, 0xa1}, {0x2000, 7}});
	Facts::TitleProfile title;
	title.framegen.without_hud.emplace().composite = 0xa1;
	static Hud::PassFinder* asked = nullptr;
	Hud::PassFinder         finder(Hud::CompositeOf, [](const Facts::TitleProfile&, uint64_t, uint64_t, Hud::Pass) { Meanwhile::The()->Use(); });
	asked = &finder;
	Meanwhile other([&] { (void)asked->Of(title, 0x2000); });
	CHECK(finder.Of(title, 0x1000) == Hud::Pass::Composite && other.AtOnce(1));
}

// The thread that shows pictures starts and ends the search, and never waits for a pass that is looked at.
PICTURE_TEST(WriterSearchNeverHoldsUpAFlip) {
	static WriterSearch* asked = nullptr;
	WriterSearch         search({.read = [](uint64_t, void*, size_t) -> size_t { return 0; },
	                             .stores =
	                                 [](uint64_t, ShaderStores*) { // (a shader is read)
		                                 Meanwhile::The()->Use();
		                                 return false;
	                                 }});
	asked = &search;
	Meanwhile other([] {
		(void)asked->Flip(false);
		asked->Begin({{0x1000000, 0x1000}});
	});
	search.Begin({{0x1000000, 0x1000}});
	search.Look({.shader = 0x1000});
	CHECK(other.AtOnce(1));
}
PICTURE_TEST(WriterSearchSaysItAfterItsLock) {
	WriterSearch search({.read = [](uint64_t, void*, size_t) -> size_t { return 0; }, .stores = [](uint64_t, ShaderStores*) { return false; }});
	Meanwhile    other([&] { search.Copy(true, 0, 4); });
	search.Begin({{0x1000000, 0x1000}});
	for (uint32_t i = 0; i < WriterSearch::kFlips; i++) (void)search.Flip(false);
	CHECK(!search.Looks() && other.AtOnce(1));
}
