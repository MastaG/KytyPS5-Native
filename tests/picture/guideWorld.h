// A control page and a guide buffer on ordinary memory, for the tests of what frame generation reads. Both are at FakeKfd::kVa; nothing is
// written to the guide buffer, only its addresses go into the commands.
#pragma once
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/gpu/controlPage.h"
#include "picture/check.h"
#include "picture/fakeKfd.h"

#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace PictureTests {

inline std::vector<std::string> g_lines; // the log since KeepLog

struct KeepLog {
	KeepLog() {
		g_lines.clear();
		Picture::LogSetSink([](const char* line) { g_lines.emplace_back(line); });
	}
	~KeepLog() { Picture::LogSetSink(nullptr); }
	KeepLog(const KeepLog&)            = delete;
	KeepLog& operator=(const KeepLog&) = delete;
	[[nodiscard]] static int Count(const char* part) {
		int n = 0;
		for (const auto& line: g_lines) n += line.find(part) != std::string::npos ? 1 : 0;
		return n;
	}
};

template <class Done>
bool Soon(Done done) { // (a buffer is made on a thread of its own)
	for (int i = 0; i < 2000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return done();
}

constexpr Picture::FrameGen::GuideAsk kAsk {
    .render = {3840, 2160}, .lines = 720, .sets = Picture::FrameGen::kSets, .planes = 4, .without_hud = {3840, 2160}};

struct GuideWorld {
	KeepLog                       log;
	Picture::Gpu::ControlPage     page;
	Picture::FrameGen::RoleImages images;

	explicit GuideWorld(const Picture::FrameGen::GuideAsk& ask = kAsk) {
		FakeKfd::Install();
		CHECK(page.Open({}));
		images.MakeSoon(ask, nullptr);
		CHECK(Soon([&] { return images.Ready(); }));
		g_lines.clear();
	}
	// A frame has its guides, so its picture without HUD is the next one wanted.
	void FrameWithGuides(uint64_t id) {
		const int set = images.sets.Reserve(id);
		CHECK(set >= 0);
		images.sets.Record({.seq = id, .set = set}, {});
		images.sets.Drop(set);
	}
	[[nodiscard]] uint32_t Word(Picture::Gpu::SetId set, uint32_t entry, uint32_t i) const { return page.Table(set, entry)[i]; }
	[[nodiscard]] bool     Holds(Picture::Gpu::SetId set, uint32_t entry, uint32_t from, const uint32_t* words, uint32_t n) const {
		for (uint32_t i = 0; i < n; i++) {
			if (Word(set, entry, from + i) != words[i]) return false;
		}
		return true;
	}
};

// The T# of a tiled 2D image.
inline Picture::Gpu::Texture Tiled(uint32_t w, uint32_t h, uint32_t format, uint64_t at) {
	Picture::Gpu::Texture t = Picture::Gpu::LinearTexture(at, w, h, format);
	t.fields[3] |= 27u << 20u;
	return t;
}

// What a list of words holds: the dispatches of a program, by its address on the page, and the table each reads.
struct Ran {
	uint64_t table = 0;
	uint32_t w = 0, h = 0, s4 = 0, s5 = 0;
	bool     compute_ring = false;
};
inline std::vector<Ran> Runs(const std::vector<uint32_t>& words, const Picture::Gpu::ControlPage& page, Picture::Gpu::ProgramId program) {
	std::vector<Ran> out;
	uint32_t         code = 0;
	for (size_t i = 0; i < words.size();) {
		const uint32_t        body = ((words[i] >> 16u) & 0x3fffu) + 1u, op = (words[i] >> 8u) & 0xffu;
		const uint32_t* const p = &words[i];
		CHECK((words[i] >> 30u) == 3u && i + body < words.size());
		if (op == 0x76u && p[1] == 0x20cu) code = p[2];
		if (op == 0x76u && p[1] == 0x240u && code == static_cast<uint32_t>(page.Code(program) >> 8u)) {
			out.push_back({p[2] | (static_cast<uint64_t>(p[3]) << 32u), p[4], p[5], p[6], body == 7 ? p[7] : 0});
		}
		if (op == 0x15u && !out.empty() && code == static_cast<uint32_t>(page.Code(program) >> 8u)) out.back().compute_ring = (words[i] & 2u) != 0;
		i += 1 + body;
	}
	return out;
}

} // namespace PictureTests
