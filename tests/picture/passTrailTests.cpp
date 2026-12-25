// Looking back from a flip for the dispatch that stored into its buffer: PassTrail alone, and the flip ledger with it.
#include "graphics/picture/gpu/codeCreated.h"
#include "graphics/picture/ledger/flipLedger.h"
#include "graphics/picture/ledger/passTrail.h"
#include "picture/check.h"
#include "picture/images.h"

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace Picture;
using namespace PictureTests;

namespace {
constexpr uint64_t A = 0x1125f00000, B = 0x1127ee0000, kBytes = 0xf00000, kElsewhere = 0x116fa20000;
constexpr uint64_t kCompose = 0x4000, kBlur = 0x5000, kSkin = 0x6000, kHidden = 0x7000; // shaders: through [12, 288]; the same; stores nothing; origin not shown

struct Game {
	std::map<uint64_t, std::vector<uint32_t>> tables; // one for each pass
	std::map<uint64_t, ShaderStores>          shaders;
	uint32_t                                  reads = 0, decodes = 0;
	bool                                      busy  = false;
};
Game* g_game;
size_t ReadGame(uint64_t va, void* dst, size_t n) {
	g_game->reads++;
	for (const auto& [at, words]: g_game->tables) {
		if (g_game->busy || va < at || va + n > at + words.size() * 4) continue;
		std::memcpy(dst, reinterpret_cast<const uint8_t*>(words.data()) + (va - at), n);
		return n;
	}
	return 0;
}
bool StoresGame(uint64_t shader, ShaderStores* out) {
	g_game->decodes++;
	const auto it = g_game->shaders.find(shader);
	if (it == g_game->shaders.end()) return false;
	*out = it->second;
	return true;
}
struct World {
	Game     game;
	uint64_t next = 0x10000000;
	World() {
		g_game                 = &game;
		const DescriptorPath p = {.ud = 12, .depth = 1, .off = {288, 0}};
		game.shaders[kCompose] = {.hash = 1, .images = 1, .through = {p}};
		game.shaders[kBlur]    = {.hash = 2, .images = 1, .through = {p}};
		game.shaders[kSkin]    = {.hash = 3, .raw = 1, .through = {}};
		game.shaders[kHidden]  = {.hash = 4, .images = 1, .unknown = 1, .through = {}};
	}
	StoringPass Pass(uint64_t shader, uint64_t image) { // it stores into an image at that address
		auto& t = game.tables[next];
		t.assign(80, 0);
		std::memcpy(t.data() + 72, Image(2560, 1440, 50, image).fields, 32);
		StoringPass p {.shader = shader};
		p.ud[12] = static_cast<uint32_t>(next), p.ud[13] = static_cast<uint32_t>(next >> 32u);
		next += 0x1000;
		return p;
	}
	static PassTrail::Outside Outside() { return {.read = ReadGame, .stores = StoresGame}; }
};
constexpr FrameId F(uint64_t i) { return static_cast<FrameId>(i); }
} // namespace

PICTURE_TEST(PassTrailFindsTheLastWriter) {
	World     w;
	PassTrail t;
	t.Add(w.Pass(kCompose, A), F(1));
	CHECK(!t.Writer(A, kBytes, 0, F(0))); // nobody to read with
	t.ReadsWith(World::Outside());
	CHECK(t.Writer(A, kBytes, 0, F(0)) == F(1));
	t.Add(w.Pass(kCompose, A + 0x100), F(2)), t.Add(w.Pass(kBlur, kElsewhere), F(3)), t.Add(w.Pass(kSkin, A), F(3)), t.Add(w.Pass(kCompose, B), F(3));
	CHECK(t.Writer(A, kBytes, 0, F(0)) == F(2) && t.Writer(B, kBytes, 0, F(0)) == F(3) && !t.Writer(kElsewhere + kBytes, kBytes, 0, F(0)));
	CHECK(!t.Writer(A, kBytes, 0, F(2))); // a draw of frame 2 was seen: nothing newer
	CHECK(t.Writer(A, kBytes, 0, F(1)) == F(2));
	CHECK(!t.Writer(A, kBytes, 2, F(0)) && t.Writer(A, kBytes, 1, F(0)) == F(2)); // only since the buffer's last flip
	CHECK(w.game.decodes == 3); // each shader once
	const auto c = t.Count();
	CHECK(c.asked == 8 && c.found == 5 && c.cut == 0 && c.unread == 0);
}

PICTURE_TEST(PassTrailTakenBack) {
	World     w;
	PassTrail t;
	t.ReadsWith(World::Outside());
	t.Add(w.Pass(kCompose, A), F(1)), t.Commit();
	t.Add(w.Pass(kCompose, A), F(2)), t.Abandon();
	CHECK(t.Head() == 1 && t.Writer(A, kBytes, 0, F(0)) == F(1));
	t.Add(w.Pass(kCompose, B), F(2)), t.Clear(), t.Abandon(); // commands ran unseen: none of the older counts, though the part is taken back
	CHECK(!t.Writer(A, kBytes, 0, F(0)) && !t.Writer(B, kBytes, 0, F(0)));
	t.Add(w.Pass(kCompose, A), F(3));
	CHECK(t.Writer(A, kBytes, 0, F(0)) == F(3));
}

PICTURE_TEST(PassTrailSaysWhatItCouldNotSee) {
	World     w;
	PassTrail t;
	t.ReadsWith(World::Outside());
	t.Add(w.Pass(kCompose, A), F(1));
	t.Add(w.Pass(0x9000, A), F(1)); // its code cannot be read
	t.Add(w.Pass(kHidden, A), F(1));
	StoringPass none {.shader = kCompose};
	t.Add(none, F(1)); // no pointer
	CHECK(t.Writer(A, kBytes, 0, F(0)) == F(1));
	CHECK(t.Count().unread == 2 && t.Count().unknown == 1 && w.game.reads == 1);
	w.game.busy = true;
	CHECK(!t.Writer(A, kBytes, 0, F(0)));
	w.game.busy = false;
	CHECK(t.Writer(A, kBytes, 0, F(0)) == F(1)); // (and another time it can)
}

PICTURE_TEST(PassTrailIsBounded) {
	World     w;
	PassTrail t;
	t.ReadsWith(World::Outside());
	t.Add(w.Pass(kCompose, A), F(1));
	const auto blur = w.Pass(kBlur, kElsewhere);
	for (uint32_t i = 1; i < PassTrail::kBack; i++) t.Add(blur, F(1));
	CHECK(t.Writer(A, kBytes, 0, F(0)) == F(1) && t.Count().cut == 0);
	t.Add(blur, F(1));
	CHECK(!t.Writer(A, kBytes, 0, F(0)) && t.Count().cut == 1);
	t.Add(w.Pass(kCompose, A), F(2));
	for (size_t i = 1; i < PassTrail::kPasses; i++) t.Add(blur, F(2));
	CHECK(t.Count().looked == 2ull * PassTrail::kBack);
	// New shaders: a few for one flip, and none behind an unknown one is believed.
	const uint64_t since = t.Head();
	t.Add(w.Pass(kCompose, A), F(3));
	for (uint32_t i = 0; i < 2 * PassTrail::kDecodes; i++) {
		w.game.shaders[0x100000 + i] = {.hash = i, .images = 1, .through = {}};
		t.Add(w.Pass(0x100000 + i, kElsewhere), F(3));
	}
	CHECK(!t.Writer(A, kBytes, since, F(0)) && t.Count().cut == 2 && t.Writer(A, kBytes, since, F(0)) == F(3));
}

// The game loads another shader to an address that is known: what the old one stored through says nothing about it.
PICTURE_TEST(PassTrailForgetsReplacedCode) {
	World     w;
	PassTrail t;
	t.ReadsWith(World::Outside());
	t.Add(w.Pass(kCompose, A), F(1)), t.Add(w.Pass(kSkin, A), F(1));
	CHECK(t.Writer(A, kBytes, 0, F(0)) == F(1) && w.game.decodes == 2);
	std::swap(w.game.shaders[kCompose], w.game.shaders[kSkin]);
	Gpu::CodeCreated(kCompose), Gpu::CodeCreated(kSkin);
	const uint64_t since = t.Head();
	t.Add(w.Pass(kSkin, A), F(2)), t.Add(w.Pass(kCompose, A), F(3));
	CHECK(t.Writer(A, kBytes, since, F(0)) == F(2) && t.Writer(A, kBytes, since, F(0)) == F(2) && w.game.decodes == 4);
	t.Add(w.Pass(kBlur, A), F(4));
	CHECK(t.Writer(A, kBytes, since, F(0)) == F(4) && w.game.decodes == 5);
	for (uint64_t i = 0; i < 1025; i++) Gpu::CodeCreated(0x1000000 + i * 0x100); // more than are kept: all are looked at again
	CHECK(t.Writer(A, kBytes, since, F(0)) == F(4) && w.game.decodes == 6);
}

namespace {
constexpr uint32_t Ctx(uint64_t request) { return 0x08000000u | static_cast<uint32_t>(request & 0xffu); }
struct Beside: World {
	std::unique_ptr<FlipLedger> s = std::make_unique<FlipLedger>();
	char                        line[2048] = "";
	uint64_t                    request = 0;
	Beside() { s->AddSurface(A, kBytes), s->AddSurface(B, kBytes), s->ReadsPassesWith(World::Outside()); }
	void Call(uint64_t id) { s->Call(true), s->Named(id); }
	void Draw(uint64_t target) {
		const uint64_t targets[8] = {target};
		s->Draw(targets);
	}
	void Flip(uint64_t buffer) { request++, s->Reserve(Ctx(request), request, buffer), s->Flip(Ctx(request)); }
	FlipFrame Answer(uint64_t of) {
		FlipFrame f;
		s->Take(Ctx(of), of, true), (void)s->Compare(of, A, 0, line, sizeof(line), &f);
		return f;
	}
};
} // namespace

PICTURE_TEST(LedgerDispatchWritesTheBuffer) { // a game whose last pass is a compute shader
	Beside b;
	b.Call(10), b.s->Pass(b.Pass(kCompose, A)), b.Flip(A);
	b.Call(11), b.s->Pass(b.Pass(kCompose, B)), b.s->Pass(b.Pass(kBlur, kElsewhere)), b.Flip(B);
	b.Flip(B); // nothing new
	b.s->End(true);
	CHECK(b.Answer(1).id == 10 && b.Answer(2).id == 11);
	const auto again = b.Answer(3);
	CHECK(again.id == 11 && again.shown.again);
}

PICTURE_TEST(LedgerDispatchOverAClear) { // the case that gave a wrong frame: a draw clears the buffer before the call, a dispatch composes after it
	Beside b;
	b.Call(10), b.Draw(B), b.Flip(B);
	b.Draw(A), b.Call(11), b.s->Pass(b.Pass(kCompose, A)), b.Flip(A);
	b.Draw(B), b.Call(12), b.s->Pass(b.Pass(kCompose, kElsewhere)), b.Flip(B); // (nobody composes: the frame of the draw, as before)
	b.Call(13), b.Draw(A), b.Flip(A);
	const uint32_t reads = b.game.reads;
	b.s->End(true);
	CHECK(b.Answer(2).id == 11 && b.Answer(3).id == 11 && b.Answer(4).id == 13);
	CHECK(std::string(b.line).empty() && reads == 2); // (the last flip was sure of itself: nothing was read for it)
}

PICTURE_TEST(LedgerDispatchThatIsTheCall) { // an upscaler that writes the display buffer itself: its own frame, not the one before
	Beside b;
	b.Call(10), b.Draw(A), b.Flip(A);
	b.s->Pass(b.Pass(kCompose, B)), b.Call(11), b.Flip(B);
	b.s->End(true);
	CHECK(b.Answer(2).id == 11);
}

PICTURE_TEST(LedgerDispatchesOfTheScan) { // in stretches that run as written, and one the translator walks; in a part that is refused and comes again
	Beside     b;
	const auto part = [&](bool accepted) {
		const auto one = b.Pass(kCompose, A), two = b.Pass(kCompose, B), other = b.Pass(kBlur, kElsewhere);
		b.s->ScanBegins();
		b.s->ScanPass(0x104, 0, other.shader, other.ud.data()), b.s->ScanPass(0x110, 0, one.shader, one.ud.data()), b.s->ScanPass(0x300, 0, two.shader, two.ud.data());
		b.s->RunsAsWritten();
		b.Call(b.request * 10 + 1), b.s->Span(0x100, 0x100), b.Flip(A);
		CHECK(b.s->CutWaits() && b.s->CutAt(0x300));
		b.s->Cut(0x300), b.Call(b.request * 10 + 2), b.s->Span(0x400, 0x100), b.Flip(B); // (the call begins with it)
		b.s->End(accepted);
	};
	part(true);
	CHECK(b.Answer(1).id == 1 && b.Answer(2).id == 12);
	part(false);
	part(true);
	CHECK(b.Answer(5).id == 41 && b.Answer(6).id == 52);
}

PICTURE_TEST(LedgerDispatchesLost) { // commands that ran unseen: what was kept before them says nothing about the buffer now
	Beside b;
	b.Call(10), b.s->Pass(b.Pass(kCompose, A)), b.s->End(true);
	b.s->Lost();
	b.Flip(A), b.s->End(true);
	const auto lost = b.Answer(1);
	CHECK(lost.id == 0 && std::get<NoFrame>(lost.shown.frame) == NoFrame::Lost);
	b.Call(11), b.Flip(A), b.s->End(true);
	CHECK(b.Answer(2).id == 0);
	b.Call(12), b.s->Pass(b.Pass(kCompose, A)), b.Flip(A), b.s->End(true);
	CHECK(b.Answer(3).id == 12);
}

PICTURE_TEST(LedgerDispatchesThatDoNotCount) {
	Beside b;
	b.Call(10), b.s->Pass(b.Pass(kCompose, A)), b.s->End(false); // refused: it does not run
	b.Call(11), b.Flip(A), b.s->End(true);
	CHECK(std::get<NoFrame>(b.Answer(1).shown.frame) == NoFrame::UnseenWriter);
	b.Call(12), b.s->Pass(b.Pass(kCompose, A)), b.s->End(true);
	b.s->Lost(); // and what ran after it may have written over it
	b.Call(13), b.Flip(A), b.s->End(true);
	CHECK(std::get<NoFrame>(b.Answer(2).shown.frame) == NoFrame::UnseenWriter);
	b.Call(14), b.s->Pass(b.Pass(kCompose, A)), b.Flip(A);
	b.Call(15), b.s->Pass(b.Pass(kCompose, B)), b.Flip(B);
	b.Call(16), b.Flip(A), b.s->End(true); // shown before already: nothing seen has written it since, as with a draw
	CHECK(b.Answer(3).id == 14 && b.Answer(4).id == 15 && std::get<NoFrame>(b.Answer(5).shown.frame) == NoFrame::UnseenWriter);
}

PICTURE_TEST(LedgerManyDispatches) { // a buffer with more dispatches than are kept still has its draws
	Beside b;
	b.s->ScanBegins();
	const auto     blur       = b.Pass(kBlur, kElsewhere);
	const uint64_t targets[8] = {A};
	for (size_t i = 0; i < 2 * FlipLedger::kNotes; i++) b.s->ScanPass(0x100, 0, blur.shader, blur.ud.data());
	b.s->ScanDraw(0x200, 0, targets);
	b.s->RunsAsWritten();
	b.Call(10), b.s->Span(0x100, 0x200), b.Flip(A), b.s->End(true);
	CHECK(b.Answer(1).id == 10);
}
