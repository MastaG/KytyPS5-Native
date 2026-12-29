// LSFG as a generator, against a stand-in for its library, which counts the timeline as the real one does and has nothing of LSFG in it: in ordinary play, when
// the library refuses or its GPU is late, and what is left behind.
#include "generators/makoWorld.h"
#include "graphics/picture/framegen/lsfg/memoryNeed.h"
#include "picture/check.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

using GeneratorTests::MakoWorld;
namespace Lsfg = GeneratorTests::Lsfg;

namespace {

struct Library {
	std::string refuse_model, refuse_frames, refuse_a_frame;
	bool        hdr = true, late = false; // late: the GPU does not finish

	int               models = 0, contexts = 0; // living
	uint64_t          next   = 1;               // the timeline's value of the next source
	std::vector<bool> primes;                   // each request
	int               width = 0, height = 0, encoding = -1, performance = -1;
	float             flow = 0;
};
Library g_library;

int Refuse(const std::string& why, char* err, int len) {
	std::snprintf(err, static_cast<size_t>(len), "%s", why.c_str());
	return 0;
}
void* Create(const Lsfg::Host* host, const char*, int, char* err, int len) {
	CHECK(host->lock != nullptr && host->unlock != nullptr);
	if (!g_library.refuse_model.empty()) return Refuse(g_library.refuse_model, err, len), nullptr;
	g_library.models++;
	return &g_library;
}
int Open(void*, int source0, int source1, int output, int timeline, uint32_t width, uint32_t height, int encoding, float flow, int performance, int, float* applied,
         char* err, int len) {
	for (const int fd: {source0, source1, output, timeline}) CHECK(::close(fd) == 0); // (its own, whatever comes of it)
	if (!g_library.refuse_frames.empty()) return Refuse(g_library.refuse_frames, err, len);
	g_library.contexts++;
	g_library.next        = 1;
	g_library.width       = static_cast<int>(width);
	g_library.height      = static_cast<int>(height);
	g_library.encoding    = encoding;
	g_library.performance = performance;
	g_library.flow = *applied = flow;
	return 1;
}
int Schedule(void*, int64_t, char* err, int len) {
	if (!g_library.refuse_a_frame.empty()) return Refuse(g_library.refuse_a_frame, err, len);
	g_library.primes.push_back(false);
	if (!g_library.late) FakeVulkan::Signal(g_library.next + 1);
	g_library.next += 2;
	return 1;
}
int History(void*, int64_t, char*, int) {
	g_library.primes.push_back(true);
	g_library.next += 1;
	return 1;
}

constexpr Lsfg::Api kApi {.abi_version  = [] { return Lsfg::Api::kVersion; },
                          .create       = Create,
                          .packed_hdr10 = [](void*) { return g_library.hdr ? 1 : 0; },
                          .open         = Open,
                          .schedule     = Schedule,
                          .history      = History,
                          .profile      = [](void*, double*, double*) { return 0; },
                          .close        = [](void*) { g_library.contexts--; },
                          .destroy      = [](void*) { g_library.models--; }};

void CheckNothingLeft() {
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
	if (FakeVulkan::Living() != 0) std::fprintf(stderr, "left: %s\n", FakeVulkan::Inventory().c_str());
	CHECK(FakeVulkan::Living() == 0 && g_library.models == 0 && g_library.contexts == 0);
}

struct PasteConstants { // as makoHudPaste.comp has them
	int32_t w, h;
	float   lo, hi;
};
// The passes since the last call, by the size of their constants: 12 a copy, 28 the picture without HUD, 16 the HUD put back.
std::vector<size_t> Passes(PasteConstants* paste = nullptr) {
	std::vector<size_t> sizes;
	for (const auto& push: FakeVulkan::TakePushes()) {
		sizes.push_back(push.constants.size());
		if (paste != nullptr && push.constants.size() == sizeof(*paste)) std::memcpy(paste, push.constants.data(), sizeof(*paste));
	}
	return sizes;
}

} // namespace

PICTURE_TEST(LsfgRuns) {
	for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm}) {
		for (const bool hudless: {false, true}) {
			g_library = {};
			{
				MakoWorld w({}, &kApi, hudless);
				w.format = format;
				CHECK(!w.Get().CanDynamic() && !w.Fixed() && w.Fixed() && w.Fixed());
				CHECK(g_library.width == 3840 && g_library.height == 2160 && g_library.encoding == (format == vk::Format::eR8G8B8A8Unorm ? 0 : 1));
				CHECK(g_library.performance == 1 && g_library.flow == 0.5f); // the usual settings
				w.Pause();
				CHECK(!w.Fixed() && w.Fixed());
				w.size = {2560, 1440};
				CHECK(!w.Fixed() && w.Fixed() && g_library.width == 2560 && g_library.contexts == 1 && !w.Get().Failed());
				CHECK((g_library.primes == std::vector<bool> {true, false, false, true, false, true, false}));
			}
			CheckNothingLeft();
		}
	}
}

// The model gets the picture without the HUD, and the HUD is put back from the frame itself, from 1.5 steps of the format on. A frame that comes without such
// a picture goes in as it is; no frame is made between one with the HUD and one without.
PICTURE_TEST(LsfgKeepsTheHudOutOfTheModel) {
	g_library = {};
	{
		MakoWorld w({}, &kApi, true);
		w.format = vk::Format::eR8G8B8A8Unorm;
		CHECK(!w.Fixed() && w.Fixed());
		PasteConstants paste {};
		(void)Passes();
		CHECK(w.Fixed() && w.Get().OutputReadsReal());
		CHECK((Passes(&paste) == std::vector<size_t> {28, 12, 16}) && paste.w == 3840 && paste.h == 2160 && paste.lo == 1.5f / 255 && paste.hi == 3.0f / 255);
		w.hud_free = false;
		CHECK(!w.Fixed() && w.Fixed() && !w.Get().OutputReadsReal());
		CHECK((Passes() == std::vector<size_t> {12, 12, 12}));
		w.hud_free = true;
		CHECK(!w.Fixed() && w.Fixed() && (Passes() == std::vector<size_t> {28, 28, 12, 16}));
		w.has_guides = false; // (none at all: it goes on without)
		CHECK(!w.Fixed() && w.Fixed() && w.Fixed() && w.unusable.empty() && !w.Get().Failed());
	}
	CheckNothingLeft();
	Lsfg::Settings off;
	off.hud.on = false;
	{
		MakoWorld w(off, &kApi, true);
		CHECK(!w.Fixed() && w.Fixed() && (Passes() == std::vector<size_t> {12, 12, 12}));
	}
	CheckNothingLeft();
}

PICTURE_TEST(LsfgTellsOfAFormat) {
	g_library = {};
	{
		MakoWorld w({}, &kApi);
		CHECK(!w.Fixed() && w.Fixed());
		const auto usual = std::exchange(w.format, vk::Format::eB8G8R8A8Unorm);
		CHECK(!w.Fixed() && w.unusable.size() == 1 && !w.Get().Failed());
		w.format = usual;
		CHECK(!w.Fixed() && w.Fixed() && w.unusable.size() == 1);
	}
	CheckNothingLeft();
}

// A GPU that is behind: the game's frames go on alone, and a new history begins once it is done.
PICTURE_TEST(LsfgWaitsForALateFrameNoLongerThanAMoment) {
	g_library = {};
	{
		MakoWorld w({}, &kApi);
		CHECK(!w.Fixed() && w.Fixed());
		w.at_once      = true; // (nobody looks whether the GPU is done)
		g_library.late = true;
		CHECK(w.Fixed() && !w.Fixed() && !w.Fixed() && !w.Get().Failed());
		g_library.late = false;
		FakeVulkan::Signal(g_library.next - 1);
		CHECK(!w.Fixed() && w.Fixed() && !w.Get().Failed());
	}
	CheckNothingLeft();
}

// One that never comes: the watch lets PRESENT's queue go.
PICTURE_TEST(LsfgThatHangsIsGivenUp) {
	g_library = {};
	{
		MakoWorld w({}, &kApi);
		CHECK(!w.Fixed() && w.Fixed());
		w.at_once      = true;
		g_library.late = true;
		CHECK(w.Fixed());
		for (int i = 0; i < 100 && !w.Get().Failed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		CHECK(w.Get().Failed() && !w.Fixed());
	}
	CheckNothingLeft();
}

PICTURE_TEST(LsfgThatRefuses) {
	const auto off = [](Library library, bool starts) {
		g_library = std::move(library);
		{
			MakoWorld w({}, &kApi);
			w.Settle();
			CHECK(w.Get().Failed() != starts);
			CHECK(!w.Fixed() && !w.Fixed() && w.Get().Failed());
		}
		CheckNothingLeft();
	};
	off({.refuse_model = "no model"}, false);
	off({.refuse_frames = "no memory"}, true);
	off({.refuse_a_frame = "lost"}, true);
	off({.hdr = false}, true); // (the frames are HDR10)
	{
		MakoWorld w({}, nullptr); // (no library is named)
		w.Settle();
		CHECK(w.Get().Failed());
	}
	CheckNothingLeft();
}

PICTURE_TEST(LsfgFailedStartLeavesNothing) {
	long calls = 0;
	for (long fail_at = 1; calls == 0 || fail_at <= calls; fail_at++) {
		g_library = {};
		{
			MakoWorld w({}, &kApi, false, fail_at);
			(void)w.Fixed();
			(void)w.Fixed();
			CHECK(w.Get().Failed());
			w.Drop();
		}
		CheckNothingLeft();
		if (calls != 0) continue;
		MakoWorld w({}, &kApi);
		CHECK(!w.Fixed() && w.Fixed());
		calls = FakeVulkan::Calls();
	}
}

// (What the model takes for itself is not seen here: lsfg/memoryNeed.h.)
PICTURE_TEST(LsfgSharesWhatItSays) {
	for (const auto size: {vk::Extent2D {3840, 2160}, vk::Extent2D {1920, 1080}, vk::Extent2D {3439, 1441}}) {
		g_library = {};
		MakoWorld w({}, &kApi);
		w.size = size;
		CHECK(!w.Fixed() && w.Fixed());
		const uint64_t said = Lsfg::SharedBytes({size.width, size.height}), took = FakeVulkan::Bytes();
		CHECK(said >= took && said - took < (1u << 20u));
	}
}
