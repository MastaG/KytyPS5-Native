// Each place where the translator tells the frame ledger something: a made-up buffer goes through the real translator with a real ledger, and
// what counts is the answer for its flip, with the thing in question and without it. Part of frame_ledger_hooks_tests.
#include "FrameLedgerUpscaler.h"
#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/nativePm4.h"
#include "graphics/picture/base/base.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace Libs::Graphics::NativeGpu;
using Picture::FlipFrame;
using Picture::NoFrame;

namespace {
void Check(bool ok, const std::string& what) {
	if (!ok) {
		std::fprintf(stderr, "FrameLedgerTranslatorTests: failed: %s\n", what.c_str());
		std::exit(1);
	}
}
using Words = std::vector<uint32_t>;
constexpr uint64_t A = 0x90000000, B = 0x94000000, kBytes = 32u << 20u, kElsewhere = 0x20000000, kSource = 0x10000, kSpan = 0x3000000;
constexpr uint64_t kTaa = 0x1234500, kPixel = 0x5555500; // (kTaa: the test upscaler's)

uint32_t Pkt(uint32_t op, uint32_t body, bool compute = false) { return (3u << 30u) | ((body - 1u) << 16u) | (op << 8u) | (compute ? 2u : 0u); }
Words    Cat(std::initializer_list<Words> parts) {
	Words all;
	for (const Words& p: parts) all.insert(all.end(), p.begin(), p.end());
	return all;
}
Words Sh(uint32_t reg, uint64_t shader, bool compute) {
	return {Pkt(0x76, 3, compute), reg, static_cast<uint32_t>(shader >> 8u), static_cast<uint32_t>(shader >> 40u)};
}
Words Call() { return Cat({Sh(0x20C, kTaa, true), {Pkt(0x15, 4, true), 8, 8, 1, 0x41}}); } // the game's TAA
Words Target(uint64_t base) {
	return {Pkt(0x69, 2), 0x318, static_cast<uint32_t>(base >> 8u), Pkt(0x69, 2), 0x390, static_cast<uint32_t>(base >> 40u), Pkt(0x69, 2), 0x31C, 9u << 2u};
}
Words Mask(uint32_t mask) { return {Pkt(0x69, 2), 0x08E, mask}; }
Words Draw() { return {Pkt(0x2D, 2), 6, 2}; }
Words Store(uint64_t to) { return {Pkt(0x37, 4), 5u << 8u, static_cast<uint32_t>(to), static_cast<uint32_t>(to >> 32u), 1}; }
Words Copy(uint64_t to, uint32_t bytes) {
	return {Pkt(0x50, 6), 1u << 31u, static_cast<uint32_t>(kElsewhere), 0, static_cast<uint32_t>(to), static_cast<uint32_t>(to >> 32u), bytes};
}
Words Pssr() { return {Pkt(0x10, 4) | (0x1Bu << 2u), 1, 2, 3, 4}; }

struct Oracle: LabelOracle {
	bool GpuWritable(uint64_t) override { return true; }
	Plan PlanWait(const WaitCond&) override { return Plan::Split; }
};
uint64_t g_request = 20000;

// `dcb`, then a flip of `buffer`; the answer for that flip. `spans`: stretches that run as written, by their place in `dcb`.
struct Run {
	uint64_t                buffer = A;
	std::vector<DirectSpan> spans {};
	bool                    graphics = true;
};
FlipFrame Flip(const Words& dcb, Run run = {}) {
	const uint64_t request = ++g_request;
	const uint32_t ctx     = 0x08000000u | static_cast<uint32_t>(request & 0xffu);
	Words          all     = Cat({dcb, {Pkt(0x49, 7), 0x28u | (5u << 8u), 2u << 24u, 0x70000000, 0, 0, 0, ctx}});
	auto&          ledger  = Picture::TheFlipLedger();
	ledger.Reserve(ctx, request, run.buffer);
	Pm4Translator t;
	Oracle        o;
	t.SetNativeLabels(&o, 0x400000fff410ull);
	t.SetFenceAddress(0x2000001000ull);
	t.SetSource({SourcePiece {0, static_cast<uint32_t>(all.size()), kSource}});
	if (!run.spans.empty()) t.SetDirectSpans(run.spans, {}, {}, {});
	{
		Picture::LedgerPart part(run.graphics);
		const auto          out = t.Translate(all);
		Check(out.ok && out.direct_refused == DirectRefusal::None, "translated");
		part.Accept();
	}
	Picture::t_ledger_passed = true;
	Picture::t_ledger_from   = run.graphics ? Picture::FlipFrom::Graphics : Picture::FlipFrom::Compute;
	Picture::LedgerTake(ctx, request);
	Picture::t_ledger_from = Picture::FlipFrom::Graphics;
	return Picture::LedgerCompare(request, run.buffer, 0);
}
// A shader that stores through the descriptor at 288 of the table in user data 12, and the table.
constexpr uint64_t kCompose = 0x6666600, kTable = 0x7000000;
bool StoresOfShader(uint64_t shader, Picture::ShaderStores* out) {
	*out = {};
	if (shader == kCompose) out->images = 1, out->through = {{.ud = 12, .depth = 1, .off = {288, 0}}};
	return true;
}
size_t ReadTable(uint64_t va, void* dst, size_t n) {
	const uint32_t image[4] = {static_cast<uint32_t>((A + 0x100) >> 8u), 0, 0, 9u << 28u};
	if (va != kTable + 288 || n != sizeof(image)) return 0;
	std::memcpy(dst, image, n);
	return n;
}
uint64_t FrameOf(const FlipFrame& f) {
	const auto* const id = std::get_if<Picture::FrameId>(&f.shown.frame);
	return id != nullptr && !f.shown.again ? static_cast<uint64_t>(*id) : 0;
}
bool None(const FlipFrame& f, NoFrame why) {
	const auto* const w = std::get_if<NoFrame>(&f.shown.frame);
	return w != nullptr && *w == why;
}
// Nothing was seen to write the buffer since its last flip: no frame, or the one it had, when that was the last flip shown.
bool Nothing(const FlipFrame& f) { return None(f, NoFrame::UnseenWriter) || f.shown.again; }
// With `what` after an upscale call the flip shows that call's frame; without it nothing new.
uint64_t Writes(const char* name, const Words& what, uint64_t buffer = A) {
	Check(Nothing(Flip(Call(), {.buffer = buffer})), std::string("nothing written before: ") + name);
	const uint64_t frame = FrameOf(Flip(Cat({Call(), what}), {.buffer = buffer}));
	Check(frame != 0, name);
	return frame;
}
void WritesNothing(const char* name, const Words& what) { Check(Nothing(Flip(Cat({Call(), what}))), name); }
} // namespace

void LedgerTranslatorTests() {
	if (!Picture::LedgerOn() || Picture::LedgerStampOn()) return;
	Picture::LogSetSink([](const char*) {});
	auto& ledger = Picture::TheFlipLedger();
	ledger.AddSurface(A, kBytes), ledger.AddSurface(B, kBytes);
	g_up = {};
	// ---- what writes a buffer ----
	const uint64_t first = Writes("a draw", Cat({Target(A), Mask(0xf), Draw()}));
	Check(Writes("a WRITE_DATA", Store(A + 0x40)) == first + 2, "each call is a frame of its own");
	Writes("a DMA_DATA", Copy(A, 64));
	Writes("a DMA_DATA of 8 MiB that ends in it", Copy(A - (6u << 20u), 8u << 20u)); // (a length of 21 bits would be 0)
	WritesNothing("a draw that is masked off", Cat({Target(A), Mask(0xf0), Draw()}));
	WritesNothing("a draw elsewhere", Cat({Target(kElsewhere), Mask(0xf), Draw()}));
	WritesNothing("a copy elsewhere", Cat({Store(kElsewhere), Copy(kElsewhere + 0x1000, 64)}));
	{ // Its frame's number: the boundary's, when the upscaler took the call.
		const Words picture = Cat({Call(), Target(B), Mask(0xf), Draw()});
		Check(Flip(picture, {.buffer = B}).id == 0, "a call without a boundary has no number");
		g_up.hit = true, g_up.boundary.id = 77;
		Check(Flip(picture, {.buffer = B}).id == 77, "the boundary's number");
		g_up = {};
	}
	// ---- what is a call ----
	const Words    drawn = Cat({Target(A), Mask(0xf), Draw()});
	const uint64_t last  = FrameOf(Flip(Cat({Call(), drawn})));
	Check(FrameOf(Flip(Cat({Pssr(), drawn}))) == last + 1, "a PSSR packet");
	g_up.raster_taa = kPixel;
	Check(FrameOf(Flip(Cat({Target(kElsewhere), Mask(0xf), Sh(0x008, kPixel, false), Draw(), Sh(0x008, kPixel + 0x100, false), drawn}))) == last + 2, "a TAA that is a draw");
	g_up = {};
	{ // The output of a PSSR packet is a display buffer itself: no draw follows.
		g_up.hit        = true;
		g_up.picture[0] = static_cast<uint32_t>(A >> 8u), g_up.picture[3] = 9u << 28u;
		Check(FrameOf(Flip(Pssr())) == last + 3, "PSSR into the display buffer");
		g_up.hit = false;
		Check(Nothing(Flip(Pssr())), "a PSSR packet that nothing answers");
		g_up = {};
	}
	// ---- a buffer that runs as written: the scan's notes, placed by the translator ----
	const uint64_t targets[8] = {A};
	const auto     noted      = [&](uint64_t va, bool copy) {
		ledger.ScanBegins();
		copy ? ledger.ScanCopy(va, 0, A, A + 64) : ledger.ScanDraw(va, 0, targets);
		ledger.RunsAsWritten();
	};
	const auto stretch = [](const Words& before) { return std::vector<DirectSpan> {{.dw = static_cast<uint32_t>(before.size()), .guest_dw = 64, .va = kSpan}}; };
	noted(kSpan + 0x20, false);
	Check(FrameOf(Flip(Call(), {.spans = stretch(Call())})) != 0, "a draw in a stretch");
	noted(kSpan + 0x20, true);
	Check(FrameOf(Flip(Call(), {.spans = stretch(Call())})) != 0, "a copy in a stretch");
	noted(kSpan + 0x100, false);
	Check(Nothing(Flip(Call(), {.spans = stretch(Call())})), "a draw behind the stretch");
	noted(kSource + 4 * Call().size(), false);
	Check(FrameOf(Flip(Cat({Call(), Draw()}))) != 0, "a draw the translator walks, by the scan's target");
	noted(kSource + 4 * Call().size(), true);
	Check(FrameOf(Flip(Cat({Call(), Copy(kElsewhere, 64)}))) != 0, "a copy the translator walks, by the scan's note");
	noted(kSource + 4 * Call().size() + 4, false);
	Check(Nothing(Flip(Cat({Call(), Draw()}))), "a draw the scan did not note");
	{ // A dispatch that stores into the display buffer: found from the flip, wherever it was told.
		ledger.ReadsPassesWith({.read = ReadTable, .stores = StoresOfShader});
		const Words    compose = Cat({Sh(0x20C, kCompose, true), {Pkt(0x76, 3, true), 0x24C, static_cast<uint32_t>(kTable), 0, Pkt(0x15, 4, true), 8, 8, 1, 0x41}});
		const Words    other   = Cat({Sh(0x20C, kCompose + 0x100, true), {Pkt(0x15, 4, true), 8, 8, 1, 0x41}});
		const uint64_t from    = Writes("a dispatch", Cat({compose, other}));
		Check(FrameOf(Flip(Cat({Call(), Sh(0x20C, kCompose, true), {Pkt(0x76, 3, true), 0x24C, static_cast<uint32_t>(kTable), 0, Pkt(0x16, 2, true), 0, 0x41}}))) > from, "a dispatch whose size the GPU decides");
		WritesNothing("a dispatch that stores elsewhere", other);
		const uint64_t before = FrameOf(Flip(Cat({Call(), drawn})));
		Check(FrameOf(Flip(Cat({drawn, Call(), compose}))) == before + 1, "over a clear from before the call");
		uint32_t ud[16] {};
		ud[12] = static_cast<uint32_t>(kTable);
		ledger.ScanBegins(), ledger.ScanPass(kSpan + 0x20, 0, kCompose, ud), ledger.RunsAsWritten();
		Check(FrameOf(Flip(Call(), {.spans = stretch(Call())})) != 0, "a dispatch in a stretch");
		ledger.ScanBegins(), ledger.ScanPass(kSource + 4 * Call().size(), 0, kCompose, ud), ledger.RunsAsWritten();
		Check(FrameOf(Flip(Cat({Call(), {Pkt(0x15, 4, true), 8, 8, 1, 0x41}}))) != 0, "a dispatch the translator walks, by the scan's note");
		ledger.ReadsPassesWith({});
	}
	// ---- another ring ----
	(void)Flip(Cat({Call(), drawn}));
	Check(None(Flip(Cat({Call(), drawn}), {.graphics = false}), NoFrame::FromCompute), "a compute queue's flip");
	Check(None(Flip(drawn), NoFrame::Lost), "after a call there, which frame this ring draws is not known");
	Check(FrameOf(Flip(Cat({Call(), drawn}))) != 0, "until its own next call");
	ledger.RemoveSurface(A), ledger.RemoveSurface(B);
	Picture::LogSetSink(nullptr);
}
