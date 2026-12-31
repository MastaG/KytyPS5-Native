#include "graphics/native_gpu/busyTime.h"
#include "graphics/native_gpu/gpuTurns.h"
#include "graphics/native_gpu/ringPoints.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <random>
#include <vector>

using Libs::Graphics::NativeGpu::RingPoints;

namespace {

void Check(bool ok, const char* message) {
	if (!ok) {
		std::fprintf(stderr, "NativeGpuRingPointsTests: %s\n", message);
		std::exit(1);
	}
}

struct Point {
	uint32_t             ring = 0;
	uint64_t             seq  = 0;
	std::shared_ptr<int> held;
};

// Against one list of all points that is walked from the front, a ring being closed by its first point not passed.
void TestAgainstOneList() {
	std::mt19937              rng(7);
	RingPoints<Point>         points;
	std::deque<Point>         list;
	std::array<uint64_t, 64>  pushed {}, at {};
	const auto                passed = [&at](const Point& p) { return at[p.ring] >= p.seq; };
	const auto                used   = std::make_shared<int>(0);
	for (int step = 0; step < 20000; step++) {
		for (uint32_t n = rng() % 6; n > 0; n--) {
			const uint32_t ring = rng() % 3 == 0 ? rng() % 64 : rng() % 3;
			const uint64_t seq  = pushed[ring] += rng() % 2; // points that share a packet share its number
			points.Push(ring, {ring, seq, used});
			list.push_back({ring, seq, used});
		}
		for (uint32_t n = rng() % 5; n > 0; n--) {
			const uint32_t ring = rng() % 3 == 0 ? rng() % 64 : rng() % 3;
			at[ring] += at[ring] < pushed[ring] ? 1 + rng() % (pushed[ring] - at[ring]) : 0;
		}
		std::vector<Point> out, want;
		points.Take(passed, &out);
		uint64_t blocked = 0;
		for (auto it = list.begin(); it != list.end();) {
			if (((blocked >> it->ring) & 1u) == 0 && passed(*it)) {
				want.push_back(*it);
				it = list.erase(it);
			} else {
				blocked |= 1ull << it->ring;
				++it;
			}
		}
		Check(out.size() == want.size(), "as many points as the list gives");
		for (size_t i = 0; i < out.size(); i++) {
			Check(out[i].ring == want[i].ring && out[i].seq == want[i].seq && out[i].held == used, "the points of the list, in its order");
		}
		Check(points.Empty() == list.empty(), "empty when the list is");
		const Point* first = points.First();
		Check((first == nullptr) == list.empty() && (first == nullptr || (first->ring == list.front().ring && first->seq == list.front().seq)),
		      "First: the front of the list");
		std::array<size_t, 64> counts {};
		for (const Point& p: list) {
			counts[p.ring]++;
		}
		size_t rings = 0;
		points.ForEachRing([&](uint32_t ring, size_t count, const Point& p) {
			rings++;
			Check(count == counts[ring] && p.ring == ring && points.First(ring) == &p, "ForEachRing: a ring's count and first point");
		});
		for (uint32_t ring = 0; ring < 64; ring++) {
			rings -= counts[ring] != 0 ? 1u : 0u;
			Check((points.First(ring) != nullptr) == (counts[ring] != 0), "First of a ring: null without points");
		}
		Check(rings == 0, "ForEachRing: every ring with points");
	}
	at = pushed;
	std::vector<Point> rest;
	points.Take(passed, &rest);
	rest.clear();
	list.clear();
	Check(points.Empty() && used.use_count() == 1, "what was taken is not held any more");
}

} // namespace

int main() {
	TestAgainstOneList();
	{ // how long a ring was at work: from the first thing to do until none is left, however many came in between
		Libs::Graphics::NativeGpu::BusyTime busy;
		Check(busy.Total(5) == 0, "nothing was done yet");
		busy.Begin(10);
		busy.Begin(11);
		Check(busy.Total(12) == 2, "it is at work, since the first");
		busy.End(14);
		busy.End(15);
		Check(busy.Total(20) == 4, "it rests");
		busy.Begin(21);
		busy.End(22);
		Check(busy.Total(30) == 5, "and again");
	}
	{ // where a job ends: a piece that waits keeps the note only where that is allowed; without, it is as if there were no such piece
		using namespace Libs::Graphics::NativeGpu;
		Check(WhereJobEnds(true, true, true) == JobEnd::Piece && WhereJobEnds(true, true, false) == JobEnd::Piece, "behind a held piece: noted at the piece");
		Check(WhereJobEnds(true, false, true) == JobEnd::Stream && WhereJobEnds(true, false, false) == JobEnd::No, "with none held: the stream ends, if one is open");
		Check(WhereJobEnds(false, true, true) == JobEnd::Stream && WhereJobEnds(false, true, false) == JobEnd::No, "not allowed: a held piece changes nothing");
	}
	{ // a title's frame of 180 edges is cut into about eight parts, wherever its flips come; and never when it is not wanted
		using Libs::Graphics::NativeGpu::TurnsFor;
		static_assert(TurnsFor(-1, true, false) == 16 && TurnsFor(-1, true, true) == 0 && TurnsFor(-1, false, false) == 0); // (cut only while a picture waits for the frame)
		static_assert(TurnsFor(16, true, true) == 16 && TurnsFor(0, true, false) == 0 && TurnsFor(1000, true, false) == 64 && TurnsFor(16, false, false) == 0);
		Libs::Graphics::NativeGpu::GpuTurns turns;
		uint32_t                            flips = 5;
		const auto                          work  = [&](uint32_t parts, int edges) {
            int cuts = 0;
            for (int i = 0; i < edges; i++) cuts += turns.Edge(parts, flips) ? 1 : 0;
            flips++;
            return cuts;
		};
		Check(work(8, 70) == 0 && work(8, 180) == 0, "nothing is known before a whole frame is over");
		int cuts = 0;
		for (int i = 0; i < 100; i++) cuts += work(8, 180);
		Check(cuts >= 780 && cuts <= 820, "a frame has about as many parts as wanted");
		cuts = 0;
		for (int i = 0; i < 100; i++) cuts += work(8, 60) + work(8, 60) + work(8, 420); // (flips in a clump: the same work)
		Check(cuts >= 2100 && cuts <= 2700, "also when the flips come unevenly");
		{ // edges of unlike work: a cut comes after as much of it, not after as many edges
			Libs::Graphics::NativeGpu::GpuTurns uneven;
			uint32_t                            n = 0, heavy = 0;
			for (uint32_t f = 0; f < 50; f++) {
				for (int i = 0; i < 40; i++) n += uneven.Edge(8, f, 1) ? 1u : 0u;
				for (int i = 0; i < 8; i++) heavy += uneven.Edge(8, f, 100) ? 1u : 0u;
			}
			Check(n <= 50 && heavy >= 150, "a frame's heavy part has most of the cuts"); // (two of its edges are as much as a part)
		}
		Check(work(0, 180) == 0 && work(1, 180) == 0, "a frame that is not to be cut is not");
		flips += 3; // (work of four frames at once)
		Check(work(8, 720) <= 40, "flips that come together count each");
	}
	std::puts("NativeGpuRingPointsTests: passed");
	return 0;
}
