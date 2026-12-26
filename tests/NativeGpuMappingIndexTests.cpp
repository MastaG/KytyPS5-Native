#include "graphics/native_gpu/gpuMappingIndex.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <random>
#include <thread>

using Libs::Graphics::NativeGpu::GpuMappingIndex;
using Kind = GpuMappingIndex::Kind;
using namespace std::chrono_literals;

static void Check(bool ok, const char *message) {
  if (!ok) {
    std::fprintf(stderr, "NativeGpuMappingIndexTests: %s\n", message);
    std::abort();
  }
}

// KYTY_GEM_LOCKFREE_READ (ours, from 6068915c8): a direct range carries its backing offset, and a split keeps each
// tail's own offset; external ranges are not direct views.
static void TestLookupDirect() {
  GpuMappingIndex index;
  index.Replace(Kind::External, {0, 1000, true});
  index.Replace(Kind::Direct, {100, 400, true, 0, 0x5000});
  Check(!index.LookupDirect(50).backed, "lookup direct: an external range is no view");
  const auto a = index.LookupDirect(250);
  Check(a.backed && a.begin == 100 && a.end == 400 && a.backing == 0x5000, "lookup direct: range and backing offset");
  index.Erase(Kind::Direct, 200, 300);
  const auto lo = index.LookupDirect(150), hi = index.LookupDirect(350);
  Check(lo.backed && lo.end == 200 && lo.backing == 0x5000, "lookup direct: lower tail keeps its offset");
  Check(hi.backed && hi.begin == 300 && hi.backing == 0x5000 + 200, "lookup direct: upper tail's offset moves with it");
  Check(!index.LookupDirect(250).backed, "lookup direct: the hole has no view");
}

// What a thread keeps of its last answers changes none of them: random mappings against a table with a slot for every address.
static void TestKeptAnswers(int mode) {
  GpuMappingIndex::SetKeep(mode);
  constexpr uint64_t kSpace = 256;
  struct Slot { int range = 0; bool writable = false; uint64_t point = 0; };
  std::mt19937 rng(7);
  const auto pick = [&rng](uint64_t n) { return static_cast<uint64_t>(rng()) % n; };
  for (int round = 0; round < 40; round++) {
    GpuMappingIndex index; // (at the same address each round: the answers of the one before are not its own)
    std::array<Slot, kSpace> direct{}, external{};
    uint64_t confirmed = 0;
    int number = 0;
    for (int step = 0; step < 2000; step++) {
      if (pick(20) == 0) {
        const uint64_t lo = pick(kSpace), hi = std::min(kSpace, lo + 1 + pick(60));
        const bool is_direct = pick(2) == 0, erase = pick(3) == 0, writable = pick(2) == 0;
        const uint64_t point = pick(2) == 0 ? 0 : confirmed + pick(3);
        number++;
        for (uint64_t i = lo; i < hi; i++) (is_direct ? direct : external)[i] = erase ? Slot{} : Slot{number, writable, point};
        if (erase) index.Erase(is_direct ? Kind::Direct : Kind::External, lo, hi);
        else index.Replace(is_direct ? Kind::Direct : Kind::External, {lo, hi, writable, point});
      }
      if (pick(50) == 0) index.Confirm(++confirmed);
      const uint64_t at = pick(kSpace);
      const auto a = index.Lookup(at);
      const Slot &d = direct[at], &e = external[at];
      const Slot &s = d.range != 0 ? d : e;
      Check(a.mapped == (s.range != 0) && a.backed == (d.range != 0), "kept answers: which kind");
      if (s.range == 0) continue;
      Check(a.writable == s.writable && a.wait_point == s.point, "kept answers: the range's own");
      Check(a.ready == ((s.writable || d.range == 0) && s.point <= confirmed), "kept answers: ready as of now");
      Check(a.begin <= at && at < a.end, "kept answers: the range holds the address");
    }
  }
  {
    GpuMappingIndex index;
    index.Replace(Kind::Direct, {100, 200, true});
    const uint64_t before = index.Generation();
    index.Erase(Kind::Direct, 300, 400);
    Check(index.Generation() > before, "an erase moves the generation even when nothing of it was published");
  }
  // Once Erase is back, no thread finds the range, whatever it had kept.
  GpuMappingIndex index;
  std::atomic<uint64_t> gone{0};
  std::atomic<bool> stop{false}, bad{false};
  std::array<std::thread, 3> readers;
  for (auto &r : readers)
    r = std::thread([&] {
      while (!stop.load()) {
        const uint64_t before = gone.load();
        const auto a = index.Lookup(500);
        if (a.mapped && a.begin <= before) bad = true; // (range n is [n, 100000): the ones up to `gone` were erased)
      }
    });
  for (uint64_t n = 1; n <= 400; n++) {
    index.Replace(Kind::Direct, {n, 100000, true});
    if (n % 16 == 0) std::this_thread::yield();
    index.Erase(Kind::Direct, 0, 200000);
    gone = n;
  }
  stop = true;
  for (auto &r : readers) r.join();
  Check(!bad.load(), "kept answers: an erased range is found by no thread");
}

int main() {
  TestLookupDirect();
  for (const int mode : {0, 1, 2}) TestKeptAnswers(mode);
  GpuMappingIndex::SetKeep(1);
  GpuMappingIndex index;
  index.Replace(Kind::External, {100, 300, true});
  index.Replace(Kind::Direct, {150, 250, false});
  Check(index.Lookup(149).writable && !index.Lookup(149).backed,
        "external range");
  Check(index.Lookup(150).mapped && index.Lookup(150).backed &&
            !index.Lookup(150).writable,
        "CPU view precedence");
  const auto generation = index.Generation();
  index.Replace(Kind::Direct, {150, 250, true});
  Check(index.Generation() > generation && index.Lookup(150).writable,
        "bind invalidates cached protection");
  index.Erase(Kind::Direct, 180, 220);
  Check(index.Lookup(179).end == 180 && index.Lookup(220).begin == 220,
        "split preserves both tails");
  Check(!index.Lookup(180).backed && index.Lookup(180).writable,
        "hole exposes external range");
  Check(!index.Lookup(300).mapped && !index.Lookup(99).mapped,
        "half-open endpoints");
  index.Erase(Kind::External, 0, 1000);
  Check(!index.Lookup(180).mapped && index.Lookup(179).backed,
        "independent mapping kinds");

  // Differential coverage against byte-addressed state exercises overlapping
  // replacements, holes, boundary queries and split tails without duplicating
  // the interval implementation.
  GpuMappingIndex random_index;
  std::array<std::array<int, 256>, 2> expected{};
  std::mt19937 rng(73);
  for (int step = 0; step < 4000; ++step) {
    const auto kind = rng() % 2;
    const auto begin = rng() % 256;
    const auto end = begin + 1 + rng() % (256 - begin);
    const int value =
        static_cast<int>(rng() % 3); // absent, read-only, writable
    if (value == 0) {
      random_index.Erase(kind == 0 ? Kind::Direct : Kind::External, begin, end);
    } else {
      random_index.Replace(kind == 0 ? Kind::Direct : Kind::External,
                           {begin, end, value == 2});
    }
    for (auto a = begin; a < end; ++a) {
      expected[kind][a] = value;
    }
    for (uint64_t a = 0; a < 256; ++a) {
      const auto result = random_index.Lookup(a);
      const int wanted = expected[0][a] ? expected[0][a] : expected[1][a];
      Check(result.mapped == (wanted != 0) &&
                result.writable == (wanted == 2) &&
                result.backed == (expected[0][a] != 0),
            "randomized range coverage");
      if (result.mapped) {
        Check(result.begin <= a && a < result.end,
              "answer contains queried address");
      }
    }
  }

  // Hold a writer's simulated GPU fence until the reader completes. This tests
  // progress during the wait (not merely eventual success after a timeout),
  // plus publication ordering.
  GpuMappingIndex concurrent;
  concurrent.Replace(Kind::Direct, {0x1000, 0x2000, true});
  concurrent.Replace(Kind::External, {0x3000, 0x4000, true});
  std::promise<void> pending, release_fence;
  auto released = release_fence.get_future();
  std::thread writer([&] {
    concurrent.Erase(Kind::External, 0x3000, 0x4000);
    pending.set_value();
    released.wait();
    concurrent.Replace(Kind::External, {0x3000, 0x4000, false});
  });
  pending.get_future().wait();
  auto reader = std::async(std::launch::async, [&] {
    for (int i = 0; i < 10000; ++i) {
      Check(concurrent.Lookup(0x1100).writable,
            "unrelated mapping remains usable during fence wait");
      Check(!concurrent.Lookup(0x3100).mapped,
            "replacement remains unpublished until fence wait completes");
    }
  });
  Check(reader.wait_for(2s) == std::future_status::ready,
        "reader must complete before fence is released");
  reader.get();
  release_fence.set_value();
  writer.join();
  Check(concurrent.Lookup(0x3100).mapped && !concurrent.Lookup(0x3100).writable,
        "new protection published after wait");
  std::puts("NativeGpuMappingIndexTests: passed");
}
