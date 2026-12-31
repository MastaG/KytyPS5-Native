// The TAA adapter on made-up runs: which pass is which, what it reads, and why it takes a frame or not.
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/adapters/taa/readAhead.h"

#include "picture/check.h"
#include "picture/fakeShaders.h"
#include "picture/images.h"
#include "picture/takenLock.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

using namespace Picture;
using namespace Picture::Adapters;
using namespace Picture::Adapters::Taa;
using namespace PictureTests;
using Calibration::Calibrator;
using Calibration::Findings;
using Calibration::Units;
using Facts::TitleProfile;
using Role = Adapter::Role;

namespace {
constexpr uint64_t kTaaHash = 0x7aa, kConverterHash = 0xc0, kReaderHash = 0x4ead;
constexpr Size     kRender {2560, 1440}, kOutputSize {3840, 2160};

// The pass's memory: a table of descriptors in user data 2, two buffers behind it.
struct Memory {
	alignas(16) uint32_t table[256] {}, constants[256] {}, more[256] {};

	Memory() {
		Put(table, 0, Image(kRender.w, kRender.h, kRgba16f, 0x1000000));
		Put(table, 32, Image(kRender.w, kRender.h, kR32f, 0x2000000));
		Put(table, 64, Image(kRender.w, kRender.h, kRg16f, 0x3000000));
		Put(table, 96, Image(kOutputSize.w, kOutputSize.h, kRgba16f, 0x4000000));
		Put(table, 128, Image(kRender.w, kRender.h, kR8, 0x5000000));
		Point(table, 256, constants);
		Point(table, 264, more); // as the descriptor of a buffer
	}
	static void Put(uint32_t* at, uint32_t byte, const Gpu::Texture& t) { std::memcpy(at + byte / 4, t.fields, 32); }
	static void Point(uint32_t* at, uint32_t byte, const uint32_t* to) {
		const auto a = reinterpret_cast<uint64_t>(to);
		std::memcpy(at + byte / 4, &a, 8);
	}
	template <class T>
	void Constant(uint32_t byte, T a, T b) {
		std::memcpy(constants + byte / 4, &a, 4);
		std::memcpy(constants + byte / 4 + 1, &b, 4);
	}
	UserData Registers() const {
		uint32_t r[32] {};
		Point(r, 8, table);
		return {r, 0xc};
	}
};

// A page that nobody can read, wherever a checker has its own memory.
uint64_t Unreadable() {
	static void* const page = mmap(nullptr, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(page != MAP_FAILED);
	return reinterpret_cast<uint64_t>(page);
}

TitleProfile PathFacts() { // a studied TAA: jitter in UV, its size and its exposure named
	TitleProfile f;
	auto&        taa            = f.taa.emplace();
	taa.shader                  = kTaaHash;
	taa.images.color            = {2, {0}};
	taa.images.depth            = {2, {32}};
	taa.images.motion           = {2, {64}};
	taa.images.output           = {2, {96}};
	taa.numbers.jitter          = {2, {256, 0}};
	taa.numbers.output_scale    = {2, {264}};
	taa.numbers.output_scale_at = 4;
	f.camera.near_plane         = 0.5f;
	f.camera.far_plane          = 500.0f;
	return f;
}
TitleProfile MeasuredFacts() { // one that was measured, whose tables are read at one go
	TitleProfile f              = PathFacts();
	f.taa->numbers.jitter       = {};
	f.taa->numbers.output_scale = {};
	f.calibration.emplace();
	f.last_pass.emplace(); // (with its scene in a table)
	return f;
}
Findings InMatrix() { // the jitter in a projection matrix, in clip space, measured in the picture at 1920 x 1080
	Findings f;
	f.jitter    = {false, {2, {256, 0}}};
	f.jitter_x  = 24;
	f.jitter_y  = 25;
	f.jitter_kx = -960;
	f.jitter_ky = 540;
	f.motion    = {1, 1, Units::Pixels};
	return f;
}
const ExactInputs kExact {.mask = {2, {128}}, .color_format = kRgba16f, .depth_format = kR32f, .motion_format = kRg16f, .output_format = kRgba16f};

struct World { // an adapter with its facts and its calibrator
	TitleProfile              facts;
	Memory                    memory;
	std::deque<Calibrator>    calibrator;
	std::optional<Adapter>    taa;
	uint64_t                  shader = FakeShader(1, kTaaHash);

	explicit World(TitleProfile f, const Findings* found = nullptr): facts(std::move(f)) {
		Calibrator::Options o;
		o.wanted = facts.calibration.has_value();
		if (found != nullptr) {
			o.file = {.path = "/tmp/picture-taa-" + std::to_string(getpid()) + ".json", .sha256 = "", .shader = kTaaHash};
			Save(o.file, *found);
		}
		calibrator.emplace_back(o);
		calibrator[0].ReadFile();
		if (found != nullptr) {
			CHECK(calibrator[0].Found() != nullptr);
			unlink(o.file.path.c_str());
		}
		taa.emplace(facts, Adapter::Options {}, calibrator[0]);
	}
	std::optional<Run> Recognise(bool ring = false) {
		const UserData ud = memory.Registers();
		return taa->Recognise({.packet = 0x77, .shader = shader, .ud = ud.registers.data(), .have = ud.have, .compute_ring = ring}).run;
	}
	Adapter::Captured Frame(const ExactInputs* exact = nullptr, uint32_t flags = 0) {
		const auto run = Recognise();
		CHECK(run);
		return taa->Capture(*run, {.exact = exact, .creation_flags = flags});
	}
	// Whatever comes next cannot be read: the table lies where nothing is mapped.
	Adapter::Captured Unread(const ExactInputs* exact = nullptr) {
		const uint32_t r[32] = {0, 0, static_cast<uint32_t>(Unreadable()), static_cast<uint32_t>(Unreadable() >> 32u)};
		const auto     run   = taa->Recognise({.packet = 0x77, .shader = shader, .ud = r, .have = 0xc}).run;
		CHECK(run);
		return taa->Capture(*run, {.exact = exact});
	}
};
bool Near(float a, float b) {
	return std::fabs(a - b) <= 1e-5f * std::fabs(b) + 1e-6f;
}
} // namespace

// ---- Which pass ----
PICTURE_TEST(TaaRoles) {
	TitleProfile f           = PathFacts();
	f.taa->upscaling_shaders = {0x7ab};
	f.taa->converter.emplace().shader = kConverterHash;
	World w(f);
	CHECK(w.taa->RoleOf(FakeShader(1, kTaaHash)) == Role::Taa && w.taa->RoleOf(FakeShader(2, 0x7ab)) == Role::Taa);
	CHECK(w.taa->RoleOf(FakeShader(3, kConverterHash)) == Role::Converter && w.taa->RoleOf(FakeShader(4, kReaderHash)) == Role::Other);
	CHECK(w.taa->RoleOf(0) == Role::Other && w.taa->RoleOf(FakeShader(5, 0)) == Role::Other && w.taa->RoleOf(UnreadableShader(6)) == Role::Other);
	f.taa->readers = {kReaderHash, 0x4eae};
	World draw(f);
	CHECK(draw.taa->RoleOf(FakeShader(3, kConverterHash)) == Role::Other); // (what a draw writes is taken at its reader)
	CHECK(draw.taa->RoleOf(FakeShader(7, kReaderHash)) == Role::Reader && draw.taa->RoleOf(FakeShader(8, 0x4eae)) == Role::Reader);
}

PICTURE_TEST(TaaRunsAreCountedTakenOrNot) {
	World w(PathFacts());
	CHECK(w.Recognise()->number == 1 && w.Recognise(true)->number == 2 && w.Recognise()->number == 3 && w.taa->Runs() == 3);
	w.taa->Indirect(w.shader, false);
	w.shader = FakeShader(9, 0x123);
	CHECK(!w.Recognise() && w.taa->Runs() == 3); // another pass
}

namespace {
std::vector<uint64_t> g_began;
}
PICTURE_TEST(TaaTellsThatItBegins) { // before anything is read, so whatever comes of the frame
	TitleProfile f = PathFacts();
	f.taa->converter.emplace().shader = kConverterHash;
	Calibrator       calibrator(Calibrator::Options {});
	Adapter::Options options;
	options.began = [](uint64_t packet) { g_began.push_back(packet); };
	Adapter        taa(f, options, calibrator);
	const uint64_t shader = FakeShader(1, kTaaHash);
	g_began.clear();
	(void)taa.Recognise({.packet = 5, .shader = shader});
	(void)taa.Recognise({.packet = 6, .shader = FakeShader(2, kConverterHash)});
	(void)taa.Recognise({.packet = 7, .shader = FakeShader(3, 0x123)});
	taa.Indirect(shader, false);
	taa.Indirect(FakeShader(3, 0x123), false);
	CHECK((g_began == std::vector<uint64_t> {5, 0}));
	f.taa->readers = {kReaderHash}; // a draw: the translator sees it itself
	Adapter draw(f, options, calibrator);
	draw.Indirect(shader, false);
	(void)draw.Recognise({.packet = 8, .shader = shader});
	CHECK(g_began.size() == 2);
}

// ---- A studied TAA ----
PICTURE_TEST(TaaFrameByPaths) {
	World w(PathFacts());
	w.memory.Constant(0, 0.25f / kRender.w, -0.5f / kRender.h);
	const float exposure = 2.5f;
	std::memcpy(&w.memory.more[1], &exposure, 4);
	const auto c = w.Frame();
	CHECK(c.frame && c.refused.empty() && c.render == kRender);
	const auto& s = *c.frame;
	CHECK(s.stage == 4 && s.packet == 0x77 && s.shader == w.shader && s.source_id == 1 && !s.keep_taa && !s.live_camera);
	CHECK(s.res[kColor].t.Base40() == 0x1000000 && s.res[kDepth].t.Base40() == 0x2000000 && s.res[kMotion].t.Base40() == 0x3000000 &&
	      s.res[kOutput].t.Base40() == 0x4000000 && s.res[kOutput].present && !s.res[kReactive].present);
	CHECK(s.res[kDepth].handle == reinterpret_cast<uint64_t>(w.memory.table) + 32);
	CHECK((s.n.render == kRender) && (s.n.output == kOutputSize) && Near(s.n.jitter[0], 0.25f) && Near(s.n.jitter[1], -0.5f));
	CHECK(s.n.motion_scale[0] == -2560.0f && s.n.motion_scale[1] == -1440.0f && s.n.output_scale == 2.5f);
	CHECK(s.n.near_plane == 0.5f && s.n.far_plane == 500.0f && s.n.pre_exposure == 1.0f && s.n.metres_per_unit == 1.0f);
	CHECK(s.n.reset == 1 && w.Frame().frame->n.reset == 0); // the first one starts a history
}

PICTURE_TEST(TaaSizesOfTheConstants) {
	TitleProfile f             = PathFacts();
	f.taa->numbers.render_size = {2, {256, 16}};
	f.taa->numbers.output_size = {2, {256, 24}};
	const auto size   = [](World& w) { return w.Frame().frame->n.render; };
	World      w(f);
	CHECK(size(w) == kRender); // 0 x 0 is none
	w.memory.Constant(16, 1920.0f, 1079.6f);
	w.memory.Constant(24, 3200.0f, 1800.0f);
	w.facts.taa->images.formats[2] = 13; // (told of a frame that is refused, too)
	CHECK(!w.Frame().frame && w.Frame().render == (Size {1920, 1080}));
	w.facts.taa->images.formats[2] = 0;
	CHECK((size(w) == Size {1920, 1080}) && (w.Frame().frame->n.output == Size {3200, 1800}) && w.Frame().frame->n.motion_scale[0] == -1920.0f);
	w.memory.Constant(16, 2561.0f, 1080.0f); // larger than the image
	CHECK(size(w) == kRender);
	w.memory.Constant(16, 63.0f, 64.0f);
	CHECK(size(w) == kRender);
	w.memory.Constant(16, NAN, 1080.0f);
	CHECK(size(w) == kRender);
	f.taa->numbers.whole_sizes = true;
	World whole(f);
	whole.memory.Constant(16, 1280u, 720u);
	CHECK((size(whole) == Size {1280, 720}));
	whole.memory.Constant(16, 1280u, 1441u);
	CHECK(size(whole) == kRender);
	whole.memory.Constant(16, 2561u, 720u);
	CHECK(size(whole) == kRender);
}

PICTURE_TEST(TaaNumbersInTheRegisters) { // a path of one element: no table
	TitleProfile f            = PathFacts();
	f.taa->numbers.jitter      = {.ud = 8, .offs = {}, .inline_ud = true};
	f.taa->numbers.render_size = {.ud = 10, .offs = {}, .inline_ud = true};
	const auto frame = [&f](auto w, auto h) {
		World       world(f);
		auto        ud      = world.memory.Registers();
		const float uv[2]   = {0.25f / 1920, -0.125f / 1080};
		const decltype(w) size[2] = {w, h};
		std::memcpy(&ud.registers[8], uv, 8);
		std::memcpy(&ud.registers[10], size, 8);
		ud.have |= 0xf00;
		return *world.taa->Capture({.packet = 1, .shader = 2, .ud = ud, .number = 1}, {}).frame;
	};
	const auto s = frame(1920.0f, 1080.0f);
	CHECK((s.n.render == Size {1920, 1080}) && Near(s.n.jitter[0], 0.25f) && Near(s.n.jitter[1], -0.125f));
	f.taa->numbers.whole_sizes = true;
	CHECK((frame(1920u, 1080u).n.render == Size {1920, 1080}));
}

PICTURE_TEST(TaaFrameRefused) {
	World w(PathFacts());
	w.memory.Constant(0, 1.0f, 0.0f); // a whole image to the side
	const auto wild = w.Frame();
	CHECK(!wild.frame && wild.render == kRender && wild.refused == "the jitter read is 2560, 0 pixels, more than 2" && !w.taa->JitterRefused());
	w.memory.Constant(0, 0.0f, 0.0f);

	w.facts.taa->images.formats[1] = 13;
	const auto format     = w.Frame();
	CHECK(!format.frame && format.render == kRender && format.refused == "TAA r_input_depth format 22, profile says 13");
	w.facts.taa->images.formats[1] = 22;
	CHECK(w.Frame().frame);

	const auto unread = w.Unread();
	CHECK(!unread.frame && unread.refused == "TAA r_input_color_jittered could not be read" && unread.render == Size {});

	w.facts.taa->rebuilt_motion.emplace().view = {4, {0}};
	CHECK(w.Frame().refused == "TAA motion reconstruction: the view constant buffer could not be read");
	w.facts.taa->rebuilt_motion->view = {2, {264}};
	CHECK(w.Frame().frame->mv_view[0] == w.memory.table[66]);
}

PICTURE_TEST(TaaKeepFlagOfTheGame) {
	TitleProfile f    = PathFacts();
	f.taa->keep_flag = {2, {256, 40}};
	World w(f);
	CHECK(!w.Frame().frame->keep_taa);
	w.memory.Constant(40, 1u, 0u);
	CHECK(w.Frame().frame->keep_taa);
}

// ---- What follows the TAA ----
PICTURE_TEST(TaaConverter) {
	TitleProfile f   = PathFacts();
	f.taa->converter = {.shader = kConverterHash, .output = {2, {96}}};
	World          w(f);
	const uint64_t converter = FakeShader(2, kConverterHash);
	const auto     ud        = w.memory.Registers();
	CHECK(!w.Frame().frame && w.Frame().refused == "the pass that converts the TAA's result has not run yet"); // where the result goes is not known
	Memory::Put(w.memory.table, 96, Image(1920, 1080, kRgba16f, 0x9000000));
	const Pass pass {.packet = 1, .shader = converter, .ud = ud.registers.data(), .have = ud.have};
	const auto found = w.taa->Recognise(pass);
	CHECK(found.converted && found.converted->t.Base40() == 0x9000000 && !found.run && w.taa->Runs() == 2);
	Memory::Put(w.memory.table, 96, Image(kOutputSize.w, kOutputSize.h, kRgba16f, 0x4000000));
	const auto c = w.Frame();
	CHECK(c.frame->res[kOutput].t.Base40() == 0x9000000 && (c.frame->n.output == Size {1920, 1080}));
	CHECK(!w.taa->Recognise({.packet = 1, .shader = w.shader, .ud = ud.registers.data(), .have = ud.have}).converted);
	CHECK(!w.taa->Recognise({.packet = 1, .shader = converter, .ud = ud.registers.data(), .have = 0}).converted); // its image cannot be read
}

// While the lock on guest memory is taken every look at a shader's code is 1.5 ms of the translating thread.
PICTURE_TEST(TaaLooksOnceAtCodeItCannotRead) {
	const TitleProfile plain     = PathFacts();
	TitleProfile       converted = plain;
	converted.taa->converter.emplace().shader = kConverterHash;
	TitleProfile draw  = converted;
	draw.taa->readers  = {kReaderHash};
	const auto   looks = [](const TitleProfile& facts, bool compute_ring) {
		World w(facts);
		w.shader = UnreadableShader(6);
		const TakenLock           lock;
		const Gpu::SingleAttempt once; // (so that an attempt is a look)
		CHECK(!w.Recognise(compute_ring));
		const int first = lock.Attempts();
		CHECK(!w.Recognise(compute_ring) && lock.Attempts() == 2 * first); // not known: the next pass looks again
		return first;
	};
	CHECK(looks(plain, false) == 1 && looks(plain, true) == 1 && looks(converted, false) == 1 && looks(converted, true) == 1);
	CHECK(looks(draw, false) == 1 && looks(draw, true) == 0); // no draw is read on the compute ring
}

PICTURE_TEST(TaaOfTwoOutputs) {
	TitleProfile f        = PathFacts();
	f.taa->images.outputs = {{2, {96}}, {2, {160}}};
	f.taa->images.history = {{2, {192}}};
	World w(f);
	Memory::Put(w.memory.table, 160, Image(kOutputSize.w, kOutputSize.h, kRgba16f, 0x8000000));
	Memory::Put(w.memory.table, 192, Image(kOutputSize.w, kOutputSize.h, kRgba16f, 0x4000000)); // the first is read back
	for (int i = 0; i < 8; i++) CHECK(w.Frame().frame->res[kOutput].t.Base40() == 0x4000000 && !w.taa->OutputKnown());
	CHECK(w.Frame().frame->res[kOutput].t.Base40() == 0x8000000 && w.taa->OutputKnown());
}

PICTURE_TEST(TaaThatIsADraw) {
	TitleProfile f  = PathFacts();
	f.taa->readers  = {kReaderHash};
	World          w(f);
	const uint64_t reader = FakeShader(2, kReaderHash);
	Gpu::Texture   result = Image(kOutputSize.w, kOutputSize.h, kRgba16f, 0x6000000);
	const auto     ud     = w.memory.Registers();
	const Pass     pass {.packet = 9, .shader = reader, .ud = result.fields, .have = 0xff};
	CHECK(!w.Recognise() && !w.taa->Recognise(pass).run); // no dispatch of the shader counts; no draw yet
	w.taa->Raster().Drawn(ud.registers.data(), ud.have, 0x6000000);
	CHECK(!w.taa->Recognise({.packet = 9, .shader = reader, .ud = result.fields, .have = 0x7f}).run);
	CHECK(!w.taa->Recognise({.packet = 9, .shader = FakeShader(3, 0x33), .ud = result.fields, .have = 0xff}).run); // another pass with that image
	CHECK(!w.taa->Recognise({.packet = 9, .shader = reader, .ud = result.fields, .have = 0xff, .compute_ring = true}).run);
	const auto run = w.taa->Recognise(pass).run;
	CHECK(run && run->packet == 9 && run->shader == reader && run->ud.registers[2] == ud.registers[2]);
	const auto c = w.taa->Capture(*run, {});
	CHECK(c.frame->res[kOutput].t.Base40() == 0x6000000 && c.frame->res[kColor].t.Base40() == 0x1000000 && !c.frame->raster_history.present);
}

PICTURE_TEST(TaaWithAnotherPassesDepth) {
	TitleProfile f                  = PathFacts();
	f.taa->images.depth             = {};
	f.taa->images.depth_from_target = true;
	World w(f);
	CHECK(!w.Frame().frame);
	const Gpu::Texture depth = Image(kRender.w, kRender.h, kR32f, 0xa000000);
	w.taa->Depth().Wrote(0xa000000, kRender, 3);
	CHECK(!w.taa->Recognise({.packet = 1, .shader = FakeShader(5, 0x55), .ud = depth.fields, .have = 0xff}).run); // a pass that samples it
	CHECK(w.Frame().frame->res[kDepth].t.Base40() == 0xa000000);
}

// ---- A measured one ----
PICTURE_TEST(TaaWhileMeasuring) {
	World w(MeasuredFacts());
	w.memory.Constant(96, 0.5f, 0.5f);
	const auto c = w.Frame();
	CHECK(c.frame && c.frame->n.jitter[0] == 0 && c.frame->n.motion_scale[0] == -2560.0f && c.frame->n.output_scale == 1.0f);
}

PICTURE_TEST(TaaNumbersOfACalibration) {
	Findings   f;
	const auto pixels = [&f] { return InPixels(f, {0.5f, -0.25f}, {2560, 1440}, {1920, 1080}); };
	CHECK(pixels().x == 1280 && pixels().y == -360);
	f.jitter_units = Units::Ndc;
	CHECK(pixels().x == 640 && pixels().y == -180);
	f.jitter_units = Units::Pixels;
	CHECK(pixels().x == 0.5f && pixels().y == -0.25f);
	f.jitter_kx = -960, f.jitter_ky = 540; // grows with the render size
	CHECK(pixels().x == -640 && pixels().y == -180);

	CHECK(JitterIsInMatrix(InMatrix()));
	f          = InMatrix();
	f.jitter_y = 32;
	CHECK(!JitterIsInMatrix(f));
	f          = InMatrix();
	f.jitter_x = 15;
	CHECK(!JitterIsInMatrix(f));
}

namespace {
void PutMatrix(Memory& m, float jitter_x, float jitter_y) { // reversed Z, near 0.125, far 1024, 16 : 9
	float p[16] {};
	p[0]  = 0.84375f;
	p[5]  = 1.5f;
	p[8]  = jitter_x;
	p[9]  = jitter_y;
	p[10] = 0.125f / 1023.875f;
	p[11] = -1.0f;
	p[14] = 128.0f / 1023.875f;
	std::memcpy(m.constants + 16, p, sizeof(p));
}
struct Exact: World { // as the route with exact inputs wants it: everything at the render size
	explicit Exact(const Findings& found): World(MeasuredFacts(), &found) {
		Memory::Put(memory.table, 96, Image(kRender.w, kRender.h, kRgba16f, 0x4000000));
		PutMatrix(memory, -0.25f / 960, 0.125f / 540);
	}
};
} // namespace

PICTURE_TEST(TaaExactFrame) {
	Exact      w(InMatrix());
	const auto c = w.Frame(&kExact, Upscale::kInverted | Upscale::kInfinite);
	CHECK(c.frame && c.frame->live_camera && c.frame->res[kReactive].t.Base40() == 0x5000000);
	const auto& n = c.frame->n;
	CHECK(Near(n.jitter[0], 0.25f * 2560 / 1920) && Near(n.jitter[1], 0.125f * 1440 / 1080) && n.motion_scale[0] == 1);
	CHECK(n.near_plane == 1e30f && Near(n.far_plane, 0.125f) && Near(n.fov_y, 2.0f * std::atan(1.0f / 1.5f)));
	CHECK(w.Frame(&kExact, Upscale::kInverted).frame->n.near_plane > 1000 && w.Frame(&kExact, Upscale::kInverted).frame->n.near_plane < 1050);
	CHECK(w.Frame(&kExact).frame->n.near_plane == 1e30f); // no upscaler yet: as the calibration will have it made

	const auto loose = w.Frame(); // the same frame where it need not be exact
	CHECK(!loose.frame->live_camera && !loose.frame->res[kReactive].present && loose.frame->n.near_plane == 0.5f);
}

PICTURE_TEST(TaaExactRefuses) {
	Exact w(InMatrix());
	Memory::Put(w.memory.table, 128, Image(kRender.w, kRender.h, kRgba16f, 0x5000000)); // no mask: the frame is taken without
	CHECK(w.Frame(&kExact).frame && !w.Frame(&kExact).frame->res[kReactive].present && w.Frame(&kExact).frame->res[kReactive].t.IsNull());
	PutMatrix(w.memory, 0.5f / 960, 0.0f); // 0.67 of a pixel at this size
	CHECK(!w.Frame(&kExact).frame && w.Frame().frame);
	PutMatrix(w.memory, 0, 0);
	Memory::Put(w.memory.table, 96, Image(kOutputSize.w, kOutputSize.h, kRgba16f, 0x4000000)); // the output is not at the render size
	CHECK(!w.Frame(&kExact).frame && w.Frame(&kExact).refused.find("exact inputs") != std::string::npos && w.Frame().frame);
	Exact lost(InMatrix());
	Memory::Point(lost.memory.table, 256, reinterpret_cast<const uint32_t*>(Unreadable())); // the jitter's block alone cannot be read
	CHECK(!lost.Frame(&kExact).frame && lost.Frame(&kExact).refused == "the TAA's jitter could not be read" && !lost.Frame().frame);
}

// On every route, by a profile's path or a calibration: without its jitter a frame is not taken, unless the sequence tells which it is.
PICTURE_TEST(TaaJitterMustBeKnown) {
	Exact      measured(InMatrix());
	World      studied(PathFacts());
	const auto set  = [](World& w, bool known, float x) {
		w.memory.Constant(0, x / kRender.w, 0.0f);
		PutMatrix(w.memory, -x / 960, 0.0f);
		Memory::Point(w.memory.table, 256, known ? w.memory.constants : reinterpret_cast<const uint32_t*>(Unreadable()));
	};
	for (World* w: {static_cast<World*>(&measured), &studied}) {
		set(*w, false, 0);
		const auto unknown = w->Frame();
		CHECK(!unknown.frame && unknown.refused == "the TAA's jitter could not be read" && unknown.render == kRender);
		float known[2] {};
		for (int i = 0; i < 6; i++) {
			set(*w, true, i % 2 == 0 ? 0.25f : -0.125f);
			known[i % 2] = w->Frame().frame->n.jitter[0];
		}
		set(*w, false, 0);
		CHECK(w->Frame().frame->n.jitter[0] == known[0] && w->Frame().frame->n.jitter[0] == known[1] && known[0] != known[1]);
	}
	TitleProfile none      = PathFacts();
	none.taa->numbers.jitter = {};
	const auto c = World(none).Frame();
	CHECK(c.frame && c.frame->n.jitter[0] == 0); // (a profile that names none)
}

// A round of 32 that Kyty has set: from the eleventh frame on none is refused for its jitter, by a path or a calibration. (From two rounds: from the 65th on.) With the title's
// own steps again, it is two rounds.
PICTURE_TEST(TaaJitterOfKytysRound) {
	const Facts::JitterSteps steps {.frames = 32, .spread = true};
	const auto               with = [](TitleProfile f) {
		f.taa->jitter_order.emplace().places.emplace().first = 1;
		return f;
	};
	const Findings found = InMatrix();
	World          measured(with(MeasuredFacts()), &found), studied(with(PathFacts()));
	const auto     halton = [](uint32_t i, uint32_t base) {
		float part = 1, sum = 0;
		for (; i != 0; i /= base) part /= static_cast<float>(base), sum += part * static_cast<float>(i % base);
		return sum - 0.5f;
	};
	for (World* w: {&measured, &studied}) {
		const float scale = w == &measured ? static_cast<float>(kRender.w) / 1920 : 1.0f; // (InMatrix has it for 1920 x 1080)
		const auto  frame = [&](uint32_t n, bool readable) {
			const float x = halton(steps.Of(n) + 1, 2), y = halton(steps.Of(n) + 1, 3);
			w->memory.Constant(0, x / kRender.w, y / kRender.h);
			PutMatrix(w->memory, -x / scale / 960, y / scale / 540);
			Memory::Point(w->memory.table, 256, readable ? w->memory.constants : reinterpret_cast<const uint32_t*>(Unreadable()));
			const auto c = w->Frame();
			CHECK(!c.frame || (std::fabs(c.frame->n.jitter[0] - x) < 1e-4f && std::fabs(c.frame->n.jitter[1] - y) < 1e-4f));
			return c.frame.has_value();
		};
		w->taa->JitterRoundBegins(steps);
		for (uint32_t n = 0; n < 10; n++) CHECK(frame(n, true));
		for (uint32_t n = 10; n < 80; n++) CHECK(frame(n, n % 4 == 0)); // three of four cannot be read
		w->taa->JitterRoundBegins({.frames = 8});
		CHECK(frame(80, true) && !frame(81, false));
	}
}

PICTURE_TEST(TaaUnreadFrames) {
	Exact w(InMatrix());
	CHECK(!w.Unread().frame); // nothing before it
	const auto two_rounds = [&w](const ExactInputs* exact) {
		for (int i = 0; i < 8; i++) {
			PutMatrix(w.memory, i % 2 == 0 ? -0.25f / 960 : 0.125f / 960, 0.0f);
			CHECK(w.Frame(exact).frame);
		}
	};
	two_rounds(&kExact);
	const auto a = w.Unread(&kExact), b = w.Unread(&kExact);
	CHECK(a.frame && a.frame->res[kColor].t.Base40() == 0x1000000 && a.frame->res[kOutput].t.Base40() == 0x4000000);
	CHECK(Near(a.frame->n.jitter[0], 0.25f * 4 / 3) && Near(b.frame->n.jitter[0], -0.125f * 4 / 3)); // the sequence goes on
	CHECK(!a.frame->res[kReactive].present && !a.frame->live_camera);                                  // but no other frame's mask and matrix
	usleep(300000);
	CHECK(w.Unread(&kExact).frame);
	usleep(230000);
	CHECK(!w.Unread(&kExact).frame); // too long since one was read
	two_rounds(nullptr); // the same where a frame need not be exact: one that stood in does not renew the time
	usleep(300000);
	CHECK(w.Unread().frame);
	usleep(230000);
	CHECK(!w.Unread().frame);
}

PICTURE_TEST(TaaReadsAhead) {
	const auto     f     = MeasuredFacts();
	const Findings found = InMatrix();
	Memory         plain;
	const UserData plain_ud = plain.Registers();
	Gpu::Prefetch  images;
	ReadAhead(&images, plain_ud, f.taa->images, f.taa->images.output, nullptr, false);
	std::memset(plain.table, 0, sizeof(plain.table));
	Gpu::Texture t;
	CHECK(plain_ud.Read(f.taa->images.output, t.fields, 32) && t.Base40() == 0x4000000 && !ReadJitter(found, plain_ud));
}

PICTURE_TEST(TaaReadsAheadTheJitter) {
	const auto  f     = MeasuredFacts();
	Memory      m;
	const auto  found = InMatrix();
	PutMatrix(m, 0.5f, 0.25f);
	const UserData ud = m.Registers();
	Gpu::Prefetch  ahead;
	ReadAhead(&ahead, ud, f.taa->images, f.taa->images.output, &found, true);
	std::memset(m.table, 0, sizeof(m.table)); // what is read now comes from the blocks
	std::memset(m.constants, 0, sizeof(m.constants));
	Gpu::Texture t;
	CHECK(ud.Read(f.taa->images.output, t.fields, 32) && t.Base40() == 0x4000000);
	CHECK(ReadJitter(found, ud)->x == 0.5f && ReadCamera(found, ud, kRender));
}

PICTURE_TEST(TaaReadsAheadOnlyWhatItSaves) {
	const auto  f     = MeasuredFacts();
	Memory      m;
	Findings    found = InMatrix();
	found.jitter.path = {4, {256, 0}}; // through another table: its pointer would be a read more, not one less
	PutMatrix(m, 0.5f, 0.25f);
	uint32_t registers[32] {};
	Memory::Point(registers, 8, m.table);
	Memory::Point(registers, 16, m.table);
	const UserData ud(registers, 0x3c);
	Gpu::Prefetch  ahead;
	ReadAhead(&ahead, ud, f.taa->images, f.taa->images.output, &found, true);
	std::memset(m.constants, 0, sizeof(m.constants));
	CHECK(ReadJitter(found, ud)->x == 0);
}

PICTURE_TEST(TaaLogsTheFirstFrames) {
	LogLines log;
	World    w(PathFacts());
	const auto run   = w.Recognise();
	auto       frame = *w.taa->Capture(*run, {}).frame;
	for (const uint64_t id: {1, 3, 4, 600, 601}) {
		frame.id = id;
		w.taa->Taken(*run, frame);
	}
	size_t lines = 0;
	for (size_t i = 0; i < log.Count(); i++) lines += log.Has(i, "taa_capture") ? 1 : 0;
	CHECK(lines == 3 && log.Any("\"invocation\":600,\"render\":[2560,1440],\"output\":[3840,2160]") && log.Any("\"taa_shader\""));
}

PICTURE_TEST(TaaDepthValues) {
	LogLines              log;
	std::vector<uint16_t> pixels(64 * 32, 0x3c00); // 1
	pixels[0] = 0xc000, pixels[3] = 0x7c00, pixels[6] = 0x4900, pixels[9] = 0x3800; // -2, infinite, 10, 0.5
	CapturedFrame s;
	const auto    at = reinterpret_cast<uint64_t>(pixels.data());
	static uint16_t aligned[64 * 32 + 128];
	const uint64_t  base = (reinterpret_cast<uint64_t>(aligned) + 255) & ~255ull; // (a T# holds multiples of 256)
	std::memcpy(reinterpret_cast<void*>(base), reinterpret_cast<const void*>(at), pixels.size() * 2);
	s.id          = 2000;
	s.res[kDepth] = {.t = Image(64, 32, 13, base), .present = true};
	Diagnostics({}).Taken(s, false, 0, 0);
	CHECK(log.Count() == 1 && log.Has(0, "\"min\":-2,\"max\":10,\"nonfinite\":1,\"hist\":{\"<0\":1,\"<0.01\":0,\"<0.1\":0,\"<0.5\":0,\"<=1\":680,\"<10\":0,\"<1000\":1,\">=1000\":0}"));
	s.id = 1999;
	Diagnostics({}).Taken(s, false, 0, 0);
	CHECK(log.Count() == 1);
}
