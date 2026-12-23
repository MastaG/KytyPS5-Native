// The stamp (graphics/picture/ledger/stamp.h): a number survives what lies between the pass that makes a picture and the display, whatever is
// drawn over it is unreadable and not another number, and the comparison counts each case where it belongs.
#include "graphics/picture/ledger/stamp.h"
#include "picture/check.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <random>

using namespace Picture;

namespace {
// A grey picture, values 0 .. 1, on its way to the display.
struct Grey {
	Size               size;
	std::vector<float> v;
	Grey(Size s, float fill): size(s), v(static_cast<size_t>(s.w) * s.h, fill) {}
	float& At(uint32_t x, uint32_t y) { return v[static_cast<size_t>(y) * size.w + x]; }
	void   Stamp(uint8_t number, float white) { // as the program does
		const auto job = StampFor(size, number, white);
		CHECK(job.has_value() && job->table.x + job->grid.w <= size.w && job->table.y + job->grid.h <= size.h);
		for (uint32_t y = 0; y < job->grid.h; y++) {
			for (uint32_t x = 0; x < job->grid.w; x++) At(job->table.x + x, job->table.y + y) = StampTexelOf(*job, x, y);
		}
	}
	Grey To(Size s) { // stretched, nearest and blurred over a few texels as a game's filters do
		Grey out(s, 0);
		for (uint32_t y = 0; y < s.h; y++) {
			for (uint32_t x = 0; x < s.w; x++) {
				float sum = 0;
				for (int d = -2; d <= 2; d++) {
					const auto sx = std::clamp<int64_t>(static_cast<int64_t>(x) * size.w / s.w + d, 0, size.w - 1);
					sum += At(static_cast<uint32_t>(sx), static_cast<uint32_t>(static_cast<uint64_t>(y) * size.h / s.h));
				}
				out.At(x, y) = sum / 5;
			}
		}
		return out;
	}
	void Each(const std::function<float(float, uint32_t, uint32_t)>& f) {
		for (uint32_t y = 0; y < size.h; y++) {
			for (uint32_t x = 0; x < size.w; x++) At(x, y) = f(At(x, y), x, y);
		}
	}
	StampReading Read(StampForm form, uint32_t ways) {
		std::vector<uint8_t> texels;
		const auto           squares = StampSquares(size, ways);
		CHECK(squares.size() == static_cast<size_t>(std::popcount(ways)) * kStampBlocks);
		for (const StampAt& s: squares) {
			for (uint32_t i = 0; i < kStampSide * kStampSide; i++) {
				const float    f = std::clamp(At(s.x + i % kStampSide, s.y + i / kStampSide), 0.0f, 1.0f);
				uint8_t        b[8] {};
				const auto     e = static_cast<uint32_t>(f * 255 + 0.5f), t = static_cast<uint32_t>(f * 1023 + 0.5f);
				const uint32_t w = form == StampForm::Eight ? e | (e << 8u) | (e << 16u) | (255u << 24u) : t | (t << 10u) | (t << 20u) | (3u << 30u);
				std::memcpy(b, &w, 4);
				if (form == StampForm::Half) {
					const auto     h    = f >= 1 ? uint16_t {0x3c00} : f >= 0.5f ? static_cast<uint16_t>(0x3800 + static_cast<uint32_t>((f * 2 - 1) * 1024)) : uint16_t {0};
					const uint16_t c[4] = {h, h, h, 0x3c00};
					std::memcpy(b, c, 8);
				}
				texels.insert(texels.end(), b, b + StampBytes(form));
			}
		}
		return ReadStamp(texels.data(), form, ways);
	}
	bool Is(uint8_t number, StampForm form = StampForm::Ten, uint32_t ways = 15, uint8_t way = 0) {
		const StampReading r = Read(form, ways);
		return r.what == StampReading::What::Number && r.number == number && r.way == way;
	}
};
constexpr Size k4k {3840, 2160}, k1440 {2560, 1440}, k1080 {1920, 1080}, k720 {1280, 720}, kOdd {1706, 960};

Shown        Of(uint64_t frame, bool again = false) { return {static_cast<FrameId>(frame), again}; }
StampReading Number(uint64_t n) { return {StampReading::What::Number, static_cast<uint8_t>(n), 0, 0, 1}; }
std::string  Last(StampCheck& c) {
	std::string line, last;
	while (c.Line(&line)) last = line;
	return last;
}
} // namespace

PICTURE_TEST(StampEveryNumber) { // as written, each of the 256
	for (uint32_t n = 0; n < 256; n++) {
		Grey p(k720, 0.3f);
		p.Stamp(static_cast<uint8_t>(n), 1);
		CHECK(p.Is(static_cast<uint8_t>(n)));
	}
}
PICTURE_TEST(StampOtherSizes) { // the game composes at one size and shows at another
	for (const Size from: {k4k, k1440, kOdd, k720}) {
		for (const Size to: {k4k, k1080, k720}) {
			Grey p(from, 0.2f);
			p.Stamp(0xa5, 1);
			CHECK(p.To(to).Is(0xa5, StampForm::Eight));
			CHECK(p.To(to).Is(0xa5, StampForm::Half));
		}
	}
}
PICTURE_TEST(StampThroughPostProcessing) { // a tone curve, bloom that lifts the blacks, a vignette at the left edge, grain
	std::mt19937                    random(7);
	std::normal_distribution<float> grain(0, 0.08f);
	for (const float white: {4.0f, 0.8f}) {
		Grey p(k1440, 0.5f);
		p.Stamp(0x3c, white);
		p.Each([&](float v, uint32_t x, uint32_t) {
			const float curve = v / (v + 0.6f), bloom = 0.08f + 0.9f * curve, edge = 0.55f + 0.45f * std::min(1.0f, static_cast<float>(x) / 500.0f);
			return std::pow(bloom * edge, 1 / 2.2f) + grain(random);
		});
		CHECK(p.To(k4k).Is(0x3c));
	}
}
PICTURE_TEST(StampMirrored) { // a picture drawn mirrored, upside down or both is read as well, and then only that way
	for (uint8_t way = 0; way < 4; way++) {
		Grey p(k720, 0.4f), q(k720, 0);
		p.Stamp(0x91, 1);
		q.Each([&](float, uint32_t x, uint32_t y) { return p.At((way & 1) != 0 ? k720.w - 1 - x : x, (way & 2) != 0 ? k720.h - 1 - y : y); });
		CHECK(q.Is(0x91, StampForm::Ten, 15, way) && q.Is(0x91, StampForm::Eight, 1u << way, way));
	}
}
PICTURE_TEST(StampCoveredIsNotAnotherNumber) { // whatever is drawn over a part of it: the number, or none
	const auto job = StampFor(k720, 0x5a, 1);
	int        read = 0, covered = 0;
	for (uint32_t x = 0; x < job->grid.w; x += 7) {
		for (const float ink: {0.0f, 0.5f, 1.0f}) {
			for (const uint32_t width: {8u, 40u, 200u}) {
				Grey p(k720, 0.3f);
				p.Stamp(0x5a, 1);
				for (uint32_t y = 0; y < k720.h; y++) {
					for (uint32_t i = job->table.x + x; i < std::min(k720.w, job->table.x + x + width); i++) p.At(i, y) = ink;
				}
				const StampReading r = p.Read(StampForm::Ten, 15);
				CHECK(r.what != StampReading::What::Number || r.number == 0x5a);
				(r.what == StampReading::What::Number ? read : covered)++;
			}
		}
	}
	CHECK(read > 0 && covered > 0);
}
PICTURE_TEST(StampNothingThere) { // no stamp: a flat picture is dim, noise is nothing
	std::mt19937                          random(3);
	std::uniform_real_distribution<float> any(0, 1);
	Grey                                  flat(k720, 0.7f);
	CHECK(flat.Read(StampForm::Ten, 15).what == StampReading::What::Dim);
	for (int i = 0; i < 40; i++) {
		Grey noise(k720, 0);
		noise.Each([&](float, uint32_t, uint32_t) { return any(random); });
		CHECK(noise.Read(StampForm::Ten, 15).what != StampReading::What::Number);
	}
	CHECK(!StampFor({320, 180}, 1, 1) && StampSquares({320, 180}, 15).empty());
	const uint8_t none[kStampBlocks * kStampSide * kStampSide * 8] = {}; // (half floats that are no number count as black)
	CHECK(ReadStamp(none, StampForm::Half, 1).what == StampReading::What::Dim && ReadStamp(none, StampForm::Half, 0).what == StampReading::What::Dim);
}

PICTURE_TEST(StampCheckAgrees) { // the answer first or the reading first; past the low byte; every 600th flip a line
	StampCheck c;
	for (uint64_t i = 1; i <= StampCheck::kEvery; i++) {
		c.Wrote(1000 + i);
		if (i % 2 != 0) c.Names(i, Of(1000 + i)), c.Reads(i, Number(1000 + i));
		if (i % 2 == 0) c.Reads(i, Number(1000 + i)), c.Names(i, Of(1000 + i));
	}
	CHECK(c.Count().agree == StampCheck::kEvery && c.Count().differ == 0 && c.Count().flips == StampCheck::kEvery);
	const std::string line = Last(c);
	CHECK(line.find("\"flips\":600,\"agree\":600,\"differ\":0") != std::string::npos && line.find("\"way\":\"upright\"") != std::string::npos);
}
PICTURE_TEST(StampCheckDiffers) { // by how much, across the byte's end; the first six are told; also for a frame without a stamp of its own
	StampCheck c;
	for (uint64_t f = 1; f <= 300; f++) c.Wrote(f);
	c.Names(1, Of(256)), c.Reads(1, Number(255));
	c.Names(2, Of(255)), c.Reads(2, Number(256));
	c.Names(3, Of(100)), c.Reads(3, Number(97));
	c.Names(4, Of(900)), c.Reads(4, Number(899));
	std::string line;
	CHECK(c.Line(&line) && line.find("\"flip\":1,\"ledger\":256,\"ledger_number\":0,\"picture_number\":255,\"by\":-1") != std::string::npos);
	const auto n = c.Count();
	CHECK(n.differ == 4 && n.older == 2 && n.newer == 1 && n.agree == 0);
	for (uint64_t i = 5; i < 20; i++) c.Names(i, Of(10)), c.Reads(i, Number(11));
	int told = 1;
	while (c.Line(&line)) told++;
	CHECK(told == 6);
}
PICTURE_TEST(StampCheckNoAnswer) { // each reason in its count
	StampCheck         c;
	const StampReading dim, blocks {StampReading::What::Blocks, 0, 0, 0, 1};
	c.Wrote(1), c.Wrote(2);
	c.Names(1, Of(1)), c.Reads(1, dim);
	c.Names(2, Of(2)), c.Reads(2, blocks);
	c.Names(3, Of(3)), c.Reads(3, dim);
	c.Names(4, {NoFrame::WriterNotSeen, false}), c.Reads(4, dim);
	c.Names(5, {NoFrame::NoCall, false}), c.Reads(5, Number(9));
	c.Reads(7, Number(1)); // (a flip that was cancelled: nobody asks)
	c.Names(7 + 64, Of(1));
	const auto n = c.Count();
	CHECK(n.dim == 1 && n.blocks == 1 && n.unstamped == 1 && n.unnamed == 2 && n.unnamed_read == 1 && n.flips == 5);
	CHECK(n.agree == 0 && n.differ == 0);
}
PICTURE_TEST(StampCheckNotRead) { // why a flip was not read: each reason in its count, whichever comes first, and once
	StampCheck c;
	uint64_t   flip = 0;
	const auto not_read = [&](StampCopy why) { return c.Count().not_read[static_cast<size_t>(why)]; };
	for (const StampCopy why: {StampCopy::Format, StampCopy::Small, StampCopy::NoBuffer, StampCopy::NoMemory}) {
		c.Names(++flip, Of(1)), c.Copies(flip, why);
		c.Copies(++flip, why), c.Names(flip, Of(1)); // (a copy ahead of the flip)
		CHECK(not_read(why) == 2);
	}
	CHECK(c.Count().flips == 8);
	c.Names(++flip, Of(1));                                    // nobody asked for a copy
	c.Names(++flip, Of(1)), c.Copies(flip, StampCopy::Recorded); // copied, and the reading never comes
	c.Wrote(3), c.Copies(++flip, StampCopy::Recorded), c.Reads(flip, Number(3)), c.Names(flip, Of(3));
	CHECK(not_read(StampCopy::NotAsked) == 0 && not_read(StampCopy::Recorded) == 0);
	for (uint64_t i = 9; i <= 11; i++) c.Names(64 + i, Of(1));
	CHECK(not_read(StampCopy::NotAsked) == 1 && not_read(StampCopy::Recorded) == 1 && c.Count().agree == 1 && c.Count().recorded == 2);
	while (c.Count().flips < StampCheck::kEvery) c.Names(++flip + 1000, Of(1)), c.Copies(flip + 1000, StampCopy::NoBuffer);
	const std::string line = Last(c);
	CHECK(line.find("\"copied\":2,\"not_read\":{\"not_asked\":") != std::string::npos && line.find("\"format\":2,\"small\":2,\"no_buffer\":") != std::string::npos);
}
PICTURE_TEST(StampReadsWithoutHelp) { // nothing but the next flip comes by: every copy is read all the same, once, when the GPU is past it
	StampReads            r;
	std::vector<uint64_t> read;
	uint64_t              gpu = 0;
	const auto            collect = [&] {
        r.Collect([&](uint64_t tick) { return tick <= gpu; }, [&](size_t, const StampReads::Read& x) { read.push_back(x.request); });
	};
	for (uint64_t flip = 1; flip <= 100; flip++) {
		collect();
		const auto free = r.Free();
		CHECK(free.has_value());
		r.Put(*free, flip, flip, StampForm::Ten, 1);
		gpu = flip > 2 ? flip - 2 : 0; // (two flips behind)
	}
	CHECK(read.size() == 97 && std::is_sorted(read.begin(), read.end()) && read.back() == 97);
	for (uint64_t flip = 101; const auto free = r.Free(); flip++) r.Put(*free, flip, flip, StampForm::Ten, 1); // the GPU stands: a bound
	collect();
	gpu = 1000;
	collect();
	CHECK(read.size() == 105 && r.Free().has_value()); // (one was read by the first collect, eight by the second)
}
PICTURE_TEST(StampCheckWhite) { // a white the game makes dark: brighter ones in turn, then a darker one, until one is read; that one is kept longer
	StampCheck c;
	uint64_t   flip  = 0;
	const auto shows = [&](const StampReading& r) { flip++, c.Wrote(flip), c.Names(flip, Of(flip)), c.Reads(flip, r); };
	const auto tries = [&](uint32_t n) {
		for (uint32_t i = 0; i < n; i++) shows({});
		return c.White();
	};
	CHECK(tries(StampCheck::kTry - 1) == 4 && tries(1) == 32 && tries(StampCheck::kTry) == 256);
	CHECK(tries(StampCheck::kTry) == 2048 && tries(StampCheck::kTry) == 16384 && tries(StampCheck::kTry) == 0.5f && tries(StampCheck::kTry) == 4);
	CHECK(c.Ways() == 15);
	shows({StampReading::What::Number, static_cast<uint8_t>(flip + 1), 1, 0, 1});
	CHECK(c.Ways() == 2 && c.Count().agree == 1);
	CHECK(tries(StampCheck::kTry - 1) == 4 && c.Ways() == 2 && tries(1) == 4 && c.Ways() == 15);
	CHECK(tries(StampCheck::kHold - StampCheck::kTry - 1) == 4 && tries(1) == 32);
}
