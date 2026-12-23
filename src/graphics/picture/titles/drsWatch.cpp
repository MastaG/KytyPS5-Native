#include "graphics/picture/titles/drsWatch.h"

#if defined(__linux__)
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/titles/writeWatch.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace Picture::Titles {

namespace {
using Facts::TitleProfile;

unsigned long long Hex(uint64_t v) { return static_cast<unsigned long long>(v); }
} // namespace

void DrsDiagnostics::Before(const TitleProfile& title) {
	if (switches_.watch && frames_ == 0) {
		std::thread(WatchWrites, *switches_.watch > 0x10000 || !title.render_sizes ? *switches_.watch : title.render_sizes->now).detach();
	}
	if (title.render_sizes) {
		const bool first = frames_ < switches_.dump, sometimes = frames_ % 600 == 0;
		if (first || (sometimes && (switches_.dump != 0 || switches_.scale))) DumpAround(title);
		if (first || (sometimes && switches_.dump != 0)) DumpTable(title);
	}
	frames_++;
}

void DrsDiagnostics::After(const TitleProfile& title) {
	if (!title.render_sizes) return;
	if (switches_.render) {
		const auto wanted = *switches_.render;
		auto*      now    = reinterpret_cast<volatile uint32_t*>(title.render_sizes->now);
		if (now[0] != wanted.w || now[1] != wanted.h) {
			if (frames_ < 4 || frames_ % 600 == 0) {
				LogJson("{\"event\":\"render_forced\",\"n\":%u,\"was\":[%u,%u],\"now\":[%u,%u]}", frames_, now[0], now[1], wanted.w, wanted.h);
			}
			now[0] = wanted.w;
			now[1] = wanted.h;
		}
	}
	if (switches_.scale) {
		auto* scale = reinterpret_cast<volatile float*>(title.render_sizes->scale);
		scale[0]    = switches_.scale->first;
		scale[1]    = switches_.scale->second;
	}
}

// The memory round the render size, as words and floats. A word's name is the end of its address in the title this was written for (the render
// size at ..0f0), so that a dump can be read beside that title's; in another one only the distances hold.
void DrsDiagnostics::DumpAround(const TitleProfile& title) const {
	constexpr unsigned kWords = 48, kSizeAt = 0xb0 / 4; // (the render size is the 44th word)
	const auto*        from   = reinterpret_cast<const volatile uint32_t*>(title.render_sizes->now) - kSizeAt;
	std::string        words;
	for (unsigned i = 0; i < kWords; i++) {
		const uint32_t word = from[i];
		float          f    = 0;
		std::memcpy(&f, &word, sizeof(f));
		char text[64];
		std::snprintf(text, sizeof(text), "%s\"%03x:%08x/%.6g\"", i != 0 ? "," : "", 0x40 + i * 4, word, static_cast<double>(f));
		words += text;
	}
	LogJson("{\"event\":\"drs_region\",\"n\":%u,\"render\":[%u,%u],\"words\":[%s]}", frames_, from[kSizeAt], from[kSizeAt + 1], words.c_str());
}

void DrsDiagnostics::DumpTable(const TitleProfile& title) const {
	const uint64_t table = *reinterpret_cast<const volatile uint64_t*>(title.render_sizes->sizes_at);
	std::string    entries;
	for (unsigned i = 0; table >= 0x10000 && i < 40; i++) {
		uint32_t size[2] {};
		if (!Gpu::Read(table + i * 8, size, sizeof(size))) break;
		char text[32];
		std::snprintf(text, sizeof(text), "%s[%u,%u]", i != 0 ? "," : "", size[0], size[1]);
		entries += text;
	}
	LogJson("{\"event\":\"drs_table\",\"n\":%u,\"table\":\"0x%llx\",\"index\":%d,\"entries\":[%s]}", frames_, Hex(table),
	        *reinterpret_cast<const volatile int32_t*>(title.render_sizes->entry), entries.c_str());
}

void ProbeFloats(uint64_t address) {
	std::thread([address] {
		for (int second = 0; second < 600; second++) {
			float      v[2] {};
			const bool read = Gpu::Read(address, v, sizeof(v));
			LogJson("{\"event\":\"exposure_probe\",\"t\":%d,\"read\":%d,\"value\":[%.6g,%.6g]}", second, read ? 1 : 0, static_cast<double>(v[0]),
			        static_cast<double>(v[1]));
			std::this_thread::sleep_for(std::chrono::seconds(1));
		}
	}).detach();
}

} // namespace Picture::Titles
#endif
