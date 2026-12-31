// Where the translator puts a frame's stamp (graphics/native_gpu/frameLedgerStamp.h): behind the pass that makes the picture, between two
// barriers, with the title's registers back afterwards, and nothing at all without the switch. The upscaler's side of each route is played here.
// Part of frame_ledger_hooks_tests, which runs it with every value of the switch.
#include "FrameLedgerUpscaler.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/native_gpu/nativePassCapture.h"
#include "graphics/native_gpu/nativePm4.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/run/marks.h"
#include "graphics/picture/run/record.h"
#include "picture/fakeKfd.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

using namespace Libs::Graphics::NativeGpu;

TestUpscaler g_up; // what it answers for the dispatch of kTaa, and for a PSSR packet

namespace {
void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "FrameLedgerStampTests: failed: %s\n", what);
		std::exit(1);
	}
}
using Words = std::vector<uint32_t>;
constexpr uint64_t kTaa = 0x1234500, kOther = 0x7654300, kPicture = 0x40000000, kMemory = PictureTests::FakeKfd::kVa;

std::vector<uint64_t> g_first_jobs; // packets, where FSR 3 calls start
uint32_t              g_first_jobs_listed = 0; // how often
bool                  g_by_packet = false; // the game has those, not a TAA
uint64_t              g_marks     = 0;     // where the GPU writes that it is through a frame's work with the upscaler's images; 0: nowhere
uint64_t              g_effects   = 0;     // the table that the next full-screen draw is given; 0: it keeps its own
uint64_t              g_effects_images = 0; // EffectsDraw::images_of
bool                  g_last_pass = false; // a full-screen draw is the last pass, which shows the upscaler's picture

Words Texture(uint32_t w, uint32_t h, uint64_t base = kPicture) { // a plain 2D view, RGBA16F
	Words t(8, 0);
	t[0] = static_cast<uint32_t>(base >> 8u);
	t[1] = static_cast<uint32_t>(base >> 40u) | (71u << 20u) | (((w - 1u) & 3u) << 30u);
	t[2] = ((w - 1u) >> 2u) | ((h - 1u) << 14u);
	t[3] = 0xfacu | (9u << 28u);
	return t;
}
uint32_t Pkt(uint32_t op, uint32_t body, bool compute = false) { return (3u << 30u) | ((body - 1u) << 16u) | (op << 8u) | (compute ? 2u : 0u); }
void     Add(Words& to, const Words& w) { to.insert(to.end(), w.begin(), w.end()); }
Words    Sh(uint32_t reg, const Words& v) {
	Words w {Pkt(0x76, 1u + static_cast<uint32_t>(v.size()), true), reg};
	Add(w, v);
	return w;
}
Words Dispatch(uint64_t shader, uint32_t groups) {
	Words w = Sh(0x20Cu, {static_cast<uint32_t>(shader >> 8u), static_cast<uint32_t>(shader >> 40u)});
	Add(w, Sh(0x240u, {11, 12, 13, 14, 15, 16}));
	Add(w, {Pkt(0x15, 4, true), groups, 1, 1, 0x41});
	return w;
}
Words Pssr() { return {Pkt(0x10, 4) | (0x1Bu << 2u), 1, 2, 3, 4}; } // (pm4.h, R_PSSR)

struct Oracle: LabelOracle {
	bool GpuWritable(uint64_t) override { return true; }
	Plan PlanWait(const WaitCond&) override { return Plan::Split; }
};
// What the GPU gets for `dcb`, as a list of dispatches, barriers and writes of the registers a stamp borrows.
struct Step {
	enum Kind { Group, Barrier, Drain } kind;
	uint64_t                       shader = 0;
	std::array<uint32_t, 6>        data {};    // user data at the dispatch
	std::array<uint32_t, 3>        groups {};
};
struct Result {
	std::vector<Step>             steps;
	std::array<uint32_t, 6>       data {};  // user data at the end
	uint64_t                      shader = 0;
	Words                         ib;
	[[nodiscard]] std::vector<Step> Groups() const {
		std::vector<Step> g;
		for (const Step& s: steps) {
			if (s.kind == Step::Group) g.push_back(s);
		}
		return g;
	}
};
Result Translate(const Words& dcb, bool compute_queue = false, bool accept = true, bool fence = true) {
	Pm4Translator t;
	Oracle        o;
	t.SetNativeLabels(&o, 0x400000fff410ull);
	if (fence) t.SetFenceAddress(0x2000001000ull);
	t.SetSource({SourcePiece {0, static_cast<uint32_t>(dcb.size()), 0x10000}});
	Result r;
	{
		Picture::LedgerPart part(!compute_queue);
		const auto          out = t.Translate(dcb);
		Check(out.ok, "translated");
		r.ib = out.ib;
		if (accept) part.Accept();
	}
	std::array<uint32_t, 0x400> sh {};
	for (size_t i = 0; i < r.ib.size();) {
		const uint32_t h = r.ib[i], op = (h >> 8u) & 0xffu, n = ((h >> 16u) & 0x3fffu) + 1u;
		if ((h & 0x3fffff00u) == 0x3fff1000u) { // a NOP of one word
			i++;
			continue;
		}
		const uint32_t* b = &r.ib[i + 1];
		if (op == 0x76) {
			for (uint32_t k = 1; k < n; k++) sh[(b[0] & 0x3ffu) + k - 1u] = b[k];
		} else if (op == 0x15) {
			Step s {Step::Group, (static_cast<uint64_t>(sh[0x20C]) << 8u) | (static_cast<uint64_t>(sh[0x20D]) << 40u), {}, {b[0], b[1], b[2]}};
			std::memcpy(s.data.data(), &sh[0x240], sizeof(s.data));
			r.steps.push_back(s);
		} else if (op == 0x49 && (b[0] & 0x3fu) == 0x14u) {
			r.steps.push_back({Step::Barrier, 0, {}, {}});
		} else if (op == 0x46 && (b[0] & 0x3fu) == 7u) {
			r.steps.push_back({Step::Drain, 0, {}, {}});
		}
		i += 1u + n;
	}
	std::memcpy(r.data.data(), &sh[0x240], sizeof(r.data));
	r.shader = (static_cast<uint64_t>(sh[0x20C]) << 8u) | (static_cast<uint64_t>(sh[0x20D]) << 40u);
	return r;
}
Picture::Gpu::ControlPage g_page;

// The one stamp of `r`: a drained, visible picture before it, a drained and visible one after it.
const Step* Stamp(const std::vector<Step>& steps, size_t* at) {
	const Step* found = nullptr;
	for (size_t i = 0; i < steps.size(); i++) {
		if (steps[i].kind != Step::Group || steps[i].shader < kMemory) continue;
		Check(found == nullptr, "one stamp");
		Check(i >= 2 && steps[i - 2].kind == Step::Drain && steps[i - 1].kind == Step::Barrier, "the picture is made and visible before it");
		Check(i + 2 < steps.size() && steps[i + 1].kind == Step::Drain && steps[i + 2].kind == Step::Barrier, "it is done and visible after it");
		found = &steps[i];
		*at   = i;
	}
	return found;
}
void Goes(const Result& r, uint64_t frame, uint32_t w, uint32_t h) { // the stamp has this frame's number, for a picture of this size
	size_t      at = 0;
	const Step* s  = Stamp(r.steps, &at);
	Check(s != nullptr, "a stamp");
	Picture::StampTable table;
	const uint64_t      va = s->data[0] | (static_cast<uint64_t>(s->data[1]) << 32u);
	const auto&         set = Get(Picture::Gpu::SetId::FrameStamp);
	Check(va == kMemory + set.at + frame % set.count * sizeof(table) && s->shader == g_page.Code(Picture::Gpu::ProgramId::Stamp), "its table and its program");
	std::memcpy(&table, g_page.Cpu() + (va - kMemory), sizeof(table));
	const auto job = Picture::StampFor({w, h}, static_cast<uint8_t>(frame), Picture::FrameStamp().White());
	Check(job.has_value() && table.top == job->table.top && table.x == job->table.x && table.y == job->table.y && table.white == job->table.white, "this frame's");
	Check(s->data[2] == job->grid.w && s->data[3] == job->grid.h && s->groups[0] == (job->grid.w + 7) / 8 && s->groups[1] == (job->grid.h + 7) / 8, "the grid");
	Check(std::memcmp(table.picture, g_up.picture.data(), sizeof(table.picture)) == 0, "into the picture");
}
uint64_t Frame() {
	Picture::LedgerPart part(true);
	return Picture::TheFlipLedger().Frame();
}
size_t Stamps(const Result& r) {
	size_t n = 0;
	for (const Step& s: r.steps) n += s.kind == Step::Group && s.shader >= kMemory ? 1 : 0;
	return n;
}
} // namespace

// ---- What the translator asks: the upscaler of this test, and nothing of the rest.
namespace NativePassCapture {
bool Active() { return false; }
void Submit(const Pass&) {}
} // namespace NativePassCapture
namespace Libs::Graphics::NativeGpu {
bool CmdTrapOn() { return false; }
void CmdTrapNote(uint64_t, uint64_t) {}
bool WwatchOn() { return false; }
bool WwatchArmed() { return false; }
void WwatchArm(uint64_t) {}
void WwatchGpuWrite(uint64_t, uint64_t, uint64_t, bool, bool) {}
} // namespace Libs::Graphics::NativeGpu
namespace Picture::Run {
bool Enabled() { return true; }
bool TaaWanted() { return true; }
bool     StartsUpscaleCall(uint64_t shader) { return shader == kTaa; }
uint32_t UpscaleCallPackets(uint64_t* packets, uint32_t room) {
	uint32_t n = 0;
	while (n < room && n < g_first_jobs.size()) packets[n] = g_first_jobs[n], n++;
	return n;
}
void TaaCapture(uint64_t packet, uint64_t shader, const uint32_t*, uint32_t, bool) { // (as Taa::Adapter)
	if (!g_by_packet && shader == kTaa) Picture::LedgerCallBegan(packet);
}
uint32_t     UpscaleCallCount() { return g_first_jobs_listed; }
UpscaleCalls UpscaleCallsBy() { return g_by_packet ? UpscaleCalls::ByPacket : UpscaleCalls::ByShader; }
bool TakeBoundary(uint64_t, uint64_t shader, bool, Boundary* out) {
	if (shader != kTaa) return false;
	Picture::StampMade(g_up.picture.data(), g_up.w, g_up.h); // (as picture/run/frames.cpp: whatever comes of it)
	if (g_up.hit) *out = g_up.boundary;
	return g_up.hit;
}
bool PssrPacket(uint64_t, const uint32_t*, uint32_t, bool, bool, bool, Boundary* out) {
	uint32_t output[8];
	std::copy(g_up.picture.begin(), g_up.picture.end(), output);
	if (g_up.hit) Picture::LedgerOutputWritten(output), Picture::StampMade(output); // (as Pssr::PacketRoute)
	*out = g_up.boundary;
	return g_up.hit;
}
bool     TaaBoundaryBeforeDispatch() { return g_up.raster_taa != 0; }
bool     TaaRasterShaderMatch(uint64_t shader) { return shader != 0 && shader == g_up.raster_taa; }
bool     TaaRasterConsumerMatch(uint64_t) { return false; }
void     TaaRasterCapture(uint64_t, const uint32_t*, uint32_t, uint64_t) {}
bool     TakeRasterBoundary(uint64_t, uint64_t, const uint32_t*, uint32_t, uint64_t, uint64_t, uint32_t, uint32_t, Boundary*) { return false; }
bool     TakeComposite(uint64_t, uint64_t, const uint32_t*, uint32_t, Boundary* out, uint64_t* ud) {
	if (g_last_pass) *out = g_up.boundary, *ud = out->gate != 0 ? 0x7000000 : 0;
	if (g_up.last_pass != 0) *out = g_up.boundary, *ud = g_up.last_pass, g_up.asked++;
	return g_last_pass || g_up.last_pass != 0;
}
bool     TakeEffectsPass(uint64_t, const uint32_t* ud, uint32_t have, EffectsDraw* out) {
	if (g_effects == 0) return false;
	Check((have & 0xcu) == 0xcu && ud[2] == 23 && ud[3] == 24, "what the draw reads its table by");
	*out = {.user_data = 2, .table = std::exchange(g_effects, 0), .images_of = g_effects_images};
	return true;
}
bool     SkipFsr3Dispatch(uint64_t) { return false; }
void     TaaNoteIndirect(uint64_t, bool) {}
void     NoteKeepTaaShader(uint64_t, bool) {}
bool     DepthTargetWanted() { return false; }
void     NoteDepthTarget(uint64_t, uint32_t, uint32_t, uint32_t) {}
bool     CompositeDrawCount(uint32_t) { return g_last_pass || g_up.last_pass != 0; }
uint32_t CompositeUserData() { return 0; }
void     PssrObserveDispatch(uint64_t, uint64_t) {}
bool     ToneCurveWanted() { return false; }
bool     TakeToneTable(uint64_t, const uint32_t*, uint32_t, ToneDispatch*) { return false; }
void     OutputComplete(uint64_t, bool) {}
uint64_t StallStampAddr(uint64_t, unsigned) { return 0; }
uint64_t RefDoneAddr(uint64_t id) { return g_up.images_done != 0 ? g_up.images_done : g_marks != 0 ? g_marks + id * 4 : 0; }
uint64_t EarlyCopiesDoneAddr(uint64_t id) { return g_marks != 0 ? g_marks + 0x1000 + id * 4 : 0; }
uint64_t EffectsDrawDoneAddr(uint64_t id) { return g_marks != 0 ? g_marks + 0x2000 + id * 4 : 0; }
bool     FgDisplayRecorded() { return false; }
bool     FgWatchDisplay() { return false; }
bool     FgNoteDisplayWrite(uint64_t) { return false; }
void     FgPssrDisplayDraw(uint64_t, uint64_t, uint32_t) {}
bool     FgHudlessWanted() { return false; }
bool     FgHudlessShaderMatch(uint64_t) { return false; }
bool     FgHudlessDraw(uint64_t, const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
bool     FgHudlessReplayDraw(uint64_t, const Picture::Adapters::Hud::DisplayTarget&, const uint32_t*, uint32_t, std::vector<uint32_t>&, uint32_t*) { return false; }
bool     FgHudlessDisplayWanted(uint64_t) { return false; }
bool     FgHudlessDisplayCopy(const Picture::Adapters::Hud::DisplayTarget&, std::vector<uint32_t>&) { return false; }
bool     FgHdrReplayWanted() { return false; }
bool     FgHdrUiSnapshot(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, bool, std::vector<uint32_t>&) { return false; }
bool     FgHdrUiBlendReplay(const uint32_t*, uint32_t, std::vector<uint32_t>&, uint64_t*) { return false; }
bool     FgHdrReplayDraw(const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
} // namespace Picture::Run

// The end of each route's work with the upscaler's shared images: the frame's id goes to its place behind all of it, once. What frees the images goes by that alone
// (upscale/sharedImages.h).
void ImagesDoneTests() {
	constexpr uint64_t kWork = 0x999900, kId = 9, kMarks = 0x5550000;
	const Words        draw  = {Pkt(0x2D, 2), 3, 2}; // (DRAW_INDEX_AUTO)
	const auto         marks = [&](const Words& ib, uint64_t at, bool draw_reads) { // how often the id is written there, all behind the last piece of the work
		size_t work = 0, last = 0;
		int    n    = 0;
		bool   ours = false;
		for (size_t i = 0, next = 0; i < ib.size(); i = next) {
			const bool one_word = (ib[i] & 0x3fffff00u) == 0x3fff1000u; // (a NOP)
			next                = i + (one_word ? 1u : 2u + ((ib[i] >> 16u) & 0x3fffu));
			if (one_word) continue;
			const uint32_t op = (ib[i] >> 8u) & 0xffu;
			if (op == 0x76 && ib[i + 1] == 0x20Cu) ours = ib[i + 2] == static_cast<uint32_t>(kWork >> 8u);
			if ((op == 0x15 && ours) || (op == 0x2D && draw_reads)) work = i;
			if (op == 0x49 && ib[i + 3] == static_cast<uint32_t>(at) && ib[i + 4] == static_cast<uint32_t>(at >> 32u)) {
				Check(ib[i + 5] == kId, "the frame's id");
				last = i, n++;
			}
		}
		Check(n == 0 || last > work, "behind the last of its work");
		return n;
	};
	alignas(8) static uint32_t gate = 0;
	struct Route {
		const char* name;
		Words       dcb;
		bool        ring, gated, reads_images, reads_later;
		uint64_t    early;
	};
	const Route routes[] = {
	    {"in place of the game's passes", Dispatch(kTaa, 100), false, true, false, false, 0},
	    {"the same on a compute queue", Dispatch(kTaa, 100), true, true, false, false, 0},
	    {"a PSSR packet", Pssr(), false, true, false, false, 0},
	    {"copies at the TAA for a last pass", Dispatch(kTaa, 100), false, false, false, false, kId},
	    {"the last pass", draw, false, true, false, true, 0},
	    {"the last pass with frame generation's copies alone", draw, false, false, true, false, 0},
	    {"frame generation's copies of the game's images", Dispatch(kTaa, 100), false, false, false, false, 0},
	};
	Picture::LogSetSink([](const char*) {});
	for (const Route& r: routes) {
		for (const bool on: {false, true}) {
			g_marks               = on ? kMarks : 0;
			g_last_pass           = r.reads_later || r.reads_images;
			g_up                  = {};
			g_up.hit              = true;
			g_up.boundary.id      = r.early != 0 ? 0 : kId;
			g_up.boundary.before  = Dispatch(kWork, 50);
			g_up.boundary.after   = r.gated ? Dispatch(kWork, 60) : Words {};
			g_up.boundary.gate    = r.gated ? reinterpret_cast<uint64_t>(&gate) : 0;
			g_up.boundary.gate_ref     = 1;
			g_up.boundary.reads_images = r.reads_images;
			g_up.boundary.reads_later  = r.reads_later;
			g_up.boundary.early_copies = r.early;
			const Words ib    = Translate(r.dcb, r.ring).ib;
			const bool  uses  = r.gated || r.reads_images;
			const int   frame = marks(ib, kMarks + kId * 4, r.reads_later), early = marks(ib, kMarks + 0x1000 + kId * 4, false);
			if (frame != (on && uses ? 1 : 0) || early != (on && r.early != 0 ? 1 : 0)) std::fprintf(stderr, "%s: %d, %d\n", r.name, frame, early);
			Check(frame == (on && uses ? 1 : 0) && early == (on && r.early != 0 ? 1 : 0), "one mark where the images are used, none elsewhere");
		}
	}
	g_marks = 0, g_last_pass = false, g_up = {};
	Picture::LogSetSink(nullptr);
}

// The pass that puts scene and effects together: one draw reads another table, and the next one the game's again.
void EffectsPassTests() {
	Words dcb {Pkt(0x76, 5), 0x00Cu, 21, 22, 23, 24};
	for (int i = 0; i < 2; i++) Add(dcb, {Pkt(0x2D, 2), 3, 2});
	const auto pairs = [](const Words& ib) { // user data 2 and 3 at each draw, and at the end
		std::array<uint32_t, 0x400> sh {};
		std::vector<uint64_t>       at;
		const auto                  pair = [&] { return sh[0x00E] | static_cast<uint64_t>(sh[0x00F]) << 32u; };
		for (size_t i = 0; i < ib.size();) {
			const uint32_t h = ib[i], op = (h >> 8u) & 0xffu, n = ((h >> 16u) & 0x3fffu) + 1u;
			if ((h & 0x3fffff00u) == 0x3fff1000u) {
				i++;
				continue;
			}
			if (op == 0x76) {
				for (uint32_t k = 1; k < n; k++) sh[(ib[i + 1] & 0x3ffu) + k - 1u] = ib[i + 1 + k];
			}
			if (op == 0x2D) at.push_back(pair());
			i += 1u + n;
		}
		at.push_back(pair());
		return at;
	};
	constexpr uint64_t kGame = 23 | 24ull << 32u, kTable = 0x123456789000ull;
	Picture::LogSetSink([](const char*) {});
	const Words plain = Translate(dcb).ib;
	Check(pairs(plain) == std::vector<uint64_t> {kGame, kGame, kGame}, "the game's table");
	g_effects = kTable;
	Check(pairs(Translate(dcb).ib) == std::vector<uint64_t> {kTable, kGame, kGame}, "one draw with the other table");
	Check(g_effects == 0 && Translate(dcb).ib == plain, "word for word the game's when it is not that pass");
	const auto releases = [](const Words& ib, uint64_t address, uint32_t value) { // end marks there, and how many draws come before the first
		size_t n = 0, draws = 0, before = 0;
		for (size_t i = 0; i < ib.size(); i++) {
			if (((ib[i] >> 8u) & 0xffu) == 0x2D && (ib[i] >> 30u) == 3u) draws++;
			if (((ib[i] >> 8u) & 0xffu) == 0x49 && (ib[i] >> 30u) == 3u && i + 5 < ib.size() && (ib[i + 3] | static_cast<uint64_t>(ib[i + 4]) << 32u) == address &&
			    ib[i + 5] == value && n++ == 0) before = draws;
		}
		return std::pair(n, before);
	};
	g_marks = 0x5000000, g_effects = kTable, g_effects_images = 7;
	Check(releases(Translate(dcb).ib, g_marks + 0x2000 + 7 * 4, 7) == std::pair<size_t, size_t>(1, 1), "a draw that reads the upscaler's image marks its end, behind it");
	g_marks = 0, g_effects_images = 0;
	Picture::LogSetSink(nullptr);
}

void StampTests() {
	ImagesDoneTests();
	EffectsPassTests();
	Picture::LogSetSink([](const char*) {});
	const bool on    = Picture::LedgerStampOn();
	const auto title = [](const Result& r) { return r.shader == kOther && r.data == std::array<uint32_t, 6> {11, 12, 13, 14, 15, 16}; };
	Words      frame = Dispatch(kTaa, 100); // the game: its TAA, then a pass that reads the picture
	Add(frame, Dispatch(kOther, 7));
	g_up = {}, g_up.picture = Texture(2560, 1440);
	const Words plain = Translate(frame).ib;
	Check(Stamps(Translate(frame)) == 0, "nothing without the memory for it");
	(void)PictureTests::FakeKfd::Install();
	Check(g_page.Open({}), "the control buffer");
	Picture::StampInstall(&g_page);
	{ // The game's own TAA, nothing on: behind it, before its reader, and the reader runs with the title's registers.
		const Result r = Translate(frame);
		const auto   g = r.Groups();
		Check(Stamps(r) == (on ? 1u : 0u) && g.size() == (on ? 3u : 2u) && title(r), "the title's own passes");
		Check(g.front().shader == kTaa && g.front().groups[0] == 100 && g.back().shader == kOther && g.back().groups[0] == 7, "in their order");
		if (on) Goes(r, Frame(), 2560, 1440);
		if (!on) Check(r.ib == plain, "word for word the same without the switch");
	}
	{ // The last pass of a buffer: nothing sets its registers again behind the stamp but the stamp's own way back.
		const Result r = Translate(Dispatch(kTaa, 100));
		Check(r.shader == kTaa && r.data == std::array<uint32_t, 6> {11, 12, 13, 14, 15, 16}, "the title's values are back");
		Check(Stamps(r) == (on ? 1u : 0u), "stamped");
	}
	{ // No fence address: the barriers around the upscaler's passes would be empty, so nothing of it goes in and the title's pass stays.
		g_up.hit                    = true;
		g_up.boundary.id            = 5;
		g_up.boundary.skip_dispatch = true;
		g_up.boundary.after         = Dispatch(0x999900, 50);
		const auto g                = Translate(frame, false, true, false).Groups();
		Check(g.size() == 2 && g[0].shader == kTaa && g[1].shader == kOther, "no upscaler without a fence address");
		g_up.hit = false, g_up.boundary = {};
	}
	if (Picture::LedgerOn()) { // An FSR 3 call is known by its first packet: in this buffer, once, and again when the buffer is translated again.
		g_up.picture = Words(8, 0);
		Words two    = Dispatch(kOther, 1);
		Add(two, Dispatch(kOther, 2));
		const auto     size  = static_cast<uint32_t>(two.size() / 2);
		const uint64_t start = 0x10000 + 4ull * (two.size() - 5); // the second dispatch's packet
		const auto     list  = [](std::vector<uint64_t> packets) { g_first_jobs = std::move(packets), g_first_jobs_listed++; };
		const uint64_t f     = Frame();
		g_by_packet          = true;
		Check(size == 17 && (Translate(two), Frame()) == f, "no call is listed");
		list({0x90000, start + 4, start - 4});
		Check((Translate(two), Frame()) == f, "none in this buffer");
		list({0x90000, start});
		Check((Translate(two), Frame()) == f + 1, "one call, at its packet");
		Translate(two, false, false); // refused; its snapshot is gone when the buffer comes again
		list({});
		Check((Translate(two), Frame()) == f + 3, "known again by its packet");
		Check((Translate(two), Frame()) == f + 3, "and not a third time");
		g_up.picture = Texture(2560, 1440);
		g_by_packet  = false;
	}
	if (!on) {
		Picture::LogSetSink(nullptr);
		return;
	}
	{ // Only a part of the image is in use; and every frame its own number.
		g_up.w = 1920, g_up.h = 1080;
		for (int i = 0; i < 3; i++) {
			const Result r = Translate(frame);
			Goes(r, Frame(), 1920, 1080);
		}
		g_up.w = g_up.h = 0;
	}
	{ // An upscaler in its place: the pass is dropped, the write-back comes, then the stamp.
		g_up.hit                    = true;
		g_up.boundary.id            = 5;
		g_up.boundary.skip_dispatch = true;
		g_up.boundary.after         = Dispatch(0x999900, 50);
		const Result r              = Translate(frame);
		const auto   g              = r.Groups();
		Check(g.size() == 3 && g[0].shader == 0x999900 && g[1].shader >= kMemory && g[2].shader == kOther && title(r), "behind the write-back");
		Goes(r, Frame(), 2560, 1440);
	}
	{ // Frame generation's copies alone: the title's pass runs, then the copies and the stamp.
		g_up.boundary.skip_dispatch = false;
		g_up.boundary.after.clear();
		g_up.boundary.before = Dispatch(0x999900, 50);
		const auto g         = Translate(frame).Groups();
		Check(g.size() == 4 && g[0].shader == kTaa && g[1].shader == 0x999900 && g[2].shader >= kMemory && g[3].shader == kOther, "behind both");
	}
	{ // A boundary without a number: the composite route, whose picture is made later. The image named here is forgotten, not stamped later.
		g_up.boundary.id = 0;
		Check(Stamps(Translate(frame)) == 0, "not into an image that is upscaled later");
		g_up.hit = false;
		Check(Stamps(Translate(Dispatch(kOther, 7))) == 0, "and not at the next pass");
	}
	{ // A PSSR packet that was written, by the upscaler or by the spatial write (no number), and one that was not.
		for (const uint64_t id: {uint64_t {7}, uint64_t {0}}) {
			g_up.hit            = true;
			g_up.boundary       = {};
			g_up.boundary.id    = id;
			g_up.boundary.after = Dispatch(0x999900, 50);
			Words dcb           = Pssr();
			Add(dcb, Dispatch(kOther, 7));
			const Result r = Translate(dcb);
			const auto   g = r.Groups();
			Check(g.size() == 3 && g[0].shader == 0x999900 && g[1].shader >= kMemory && g[2].shader == kOther && title(r), "behind the write-back");
			Goes(r, Frame(), 2560, 1440);
		}
		g_up.hit = false;
		Check(Stamps(Translate(Pssr())) == 0, "nothing was written");
	}
	{ // Images that are not stamped: too small, compressed and not written so, another kind of view. A compute queue's pass is not either.
		g_up = {}, g_up.picture = Texture(320, 180);
		Check(Stamps(Translate(frame)) == 0, "too small");
		g_up.picture = Texture(2560, 1440);
		g_up.picture[6] |= 1u << 21u;
		Check(Stamps(Translate(frame)) == 0, "read compressed, not written so");
		g_up.picture[6] |= 1u << 20u;
		Check(Stamps(Translate(frame)) == 1, "written compressed");
		g_up.picture    = Texture(2560, 1440);
		g_up.picture[3] = 13u << 28u;
		Check(Stamps(Translate(frame)) == 0, "an array");
		g_up.picture = Texture(2560, 1440);
		Check(Stamps(Translate(frame, true)) == 0, "another ring's");
	}
	Picture::LogSetSink(nullptr);
}
