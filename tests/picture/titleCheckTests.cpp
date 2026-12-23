#include "graphics/picture/base/base.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/titleCheck.h"
#include "picture/check.h"

#include <cstring>
#include <string>

using namespace Picture;
using namespace Picture::Titles;
using Picture::Facts::TitleProfile;

namespace {
std::string g_line;

// An executable in this test's own memory, and the profile made from it.
struct Fixture {
	uint64_t     record = 0x34333231;
	uint32_t     magic  = 7;
	Size         sizes[16];
	int32_t      held = -1, entry = 0;
	uint64_t     sizes_at = 0;
	Size         now;
	float        scale[2] {};
	TitleProfile title;

	Fixture() {
		for (int i = 0; i < 16; i++) sizes[i] = LevelSize(i);
		title.usable      = true;
		title.title       = "a title";
		title.fingerprint = {{reinterpret_cast<uint64_t>(&record), record, 8}, {reinterpret_cast<uint64_t>(&magic), magic, 4}};
		const auto at      = [](const auto& what) { return reinterpret_cast<uint64_t>(&what); };
		title.render_sizes = {.sizes = at(sizes), .held = at(held), .entry = at(entry), .sizes_at = at(sizes_at), .now = at(now), .scale = at(scale)};
		LogSetSink([](const char* line) { g_line = line; });
	}
	~Fixture() { LogSetSink(nullptr); }
	bool Ours() const { return IsProfiledTitle(title); }
	static bool Said(const char* part) { return g_line.find(part) != std::string::npos; }
};
} // namespace

PICTURE_TEST(TitleCheckFingerprint) {
	Fixture f;
	CHECK(f.Ours() && f.Said("\"ok\":1") && f.Said("a title") && f.Said("0x34333231") && f.Said("\"checks\":2"));
	f.magic = 8;
	CHECK(!f.Ours() && f.Said("\"ok\":0") && f.Said("\"checks\":2")); // another build
	f.magic = 7;
	f.record++; // one is enough, also when the next is right
	CHECK(!f.Ours() && f.Said("\"ok\":0"));
	f.record--;
	f.title.fingerprint[0].va = 0x20000;
	CHECK(!f.Ours() && f.Said("unreadable") && f.Said("0x20000"));
	f.title.usable = false;
	f.title.why    = "no profile for it";
	CHECK(!f.Ours() && f.Said("no profile for it"));
}

PICTURE_TEST(TitleCheckTable) {
	Fixture f;
	f.sizes[15] = LevelSize(20); // Kyty's own, below the table
	CHECK(f.Ours());
	f.sizes[15] = LevelSize(14);
	CHECK(!f.Ours());
	f.sizes[15] = {1920, 1088};
	CHECK(!f.Ours());
	f.sizes[15] = LevelSize(15);
	f.sizes[0].h++;
	CHECK(!f.Ours());
	f.sizes[0].h--;
	f.sizes[14].w += 8;
	CHECK(!f.Ours() && f.Said("\"checks\":2"));
	f.title.render_sizes.reset(); // not mapped: not looked at
	CHECK(f.Ours());
	f.title.render_sizes.emplace().sizes = 0x20000;
	CHECK(!f.Ours() && f.Said("resolution table unreadable"));
	for (uint64_t Facts::RenderSizeTable::*place: {&Facts::RenderSizeTable::held, &Facts::RenderSizeTable::entry, &Facts::RenderSizeTable::sizes_at,
	                                               &Facts::RenderSizeTable::now, &Facts::RenderSizeTable::scale}) {
		Fixture other;
		CHECK(other.Ours());
		(*other.title.render_sizes).*place = 0x20000; // what is there is written to at the next frame
		CHECK(!other.Ours() && other.Said("resolution controller unreadable"));
	}
}
