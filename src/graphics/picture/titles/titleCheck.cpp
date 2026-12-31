#include "graphics/picture/titles/titleCheck.h"

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/titles/renderSize.h"

#include <array>

namespace Picture::Titles {

namespace {
using Facts::TitleProfile;

constexpr int kEntries = 16;

bool Refused(const char* why) {
	LogJson("{\"event\":\"fingerprint\",\"ok\":0,\"why\":\"%s\"}", why);
	return false;
}

// The levels Kyty asks for are entries of this table. The last may be a smaller one: it is the entry Kyty itself rewrites.
bool IsLevelTable(const std::array<Size, kEntries>& table) {
	for (int level = 0; level < kEntries - 1; level++) {
		if (table[static_cast<size_t>(level)] != LevelSize(level)) return false;
	}
	const int last = LevelOfSize(table.back());
	return last >= kEntries - 1 && last <= kLevelLowest;
}
} // namespace

bool IsProfiledTitle(const TitleProfile& title) {
	if (!title.usable) return Refused(title.why.c_str());
	bool     same   = true;
	uint64_t record = 0; // the first value that is not 0, for the log
	for (const auto& check: title.fingerprint) {
		uint64_t value = 0;
		if (!Gpu::Read(check.va, &value, check.bytes)) {
			LogJson("{\"event\":\"fingerprint\",\"ok\":0,\"why\":\"unreadable\",\"va\":\"0x%llx\"}", static_cast<unsigned long long>(check.va));
			return false;
		}
		same   = same && value == check.value;
		record = record == 0 ? value : record;
	}
	if (const auto& at = title.render_sizes) {
		std::array<Size, kEntries> table {};
		if (!Gpu::Read(at->sizes, table.data(), sizeof(table))) return Refused("resolution table unreadable");
		same = same && IsLevelTable(table);
		// The rest is read and written at every frame, straight through pointers. (Eight bytes each: a size, a pointer, two floats; an entry's four.)
		for (const uint64_t place: {at->held, at->entry, at->sizes_at, at->now, at->scale}) {
			uint32_t words[2] {};
			if (!Gpu::Read(place, words, place == at->held || place == at->entry ? 4 : 8)) return Refused("resolution controller unreadable");
		}
	}
	LogJson("{\"event\":\"fingerprint\",\"ok\":%d,\"profile\":\"%s\",\"record\":\"0x%llx\",\"checks\":%zu}", same ? 1 : 0, title.title.c_str(),
	        static_cast<unsigned long long>(record), title.fingerprint.size());
	return same;
}

} // namespace Picture::Titles
