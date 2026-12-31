// gpu/emit: every word of a dispatch and of a descriptor table, against the text the emulator ran with before this module (Old below).
// The words are the command stream of every title: a difference here is a change of behaviour, whatever the reason.
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/touchedRegisters.h"
#include "picture/check.h"
#include "picture/fakeKfd.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <set>
#include <utility>
#include <vector>

using namespace Picture;
using namespace Picture::Gpu;
using PictureTests::FakeKfd;

namespace Old {
uint8_t* g_cpu = nullptr;
uint8_t* CtlCpu() { return g_cpu; }
uint64_t g_va = 0;
uint64_t CtlVa() { return g_va; }

struct Region {
	uint64_t offset = 0, bytes = 0;
	uint32_t w = 0, h = 0, bpp = 0, pitch = 0, format = 0;
};

uint32_t Pkt3(uint32_t op, uint32_t body_dw, bool compute) {
	return (3u << 30u) | (((body_dw - 1u) & 0x3fffu) << 16u) | ((op & 0xffu) << 8u) | (compute ? 2u : 0u);
}
void SetSh(std::vector<uint32_t>& ib, uint32_t off, std::initializer_list<uint32_t> v) {
	ib.push_back(Pkt3(0x76, 1u + static_cast<uint32_t>(v.size()), true));
	ib.push_back(off);
	ib.insert(ib.end(), v.begin(), v.end());
}
void EmitDispatch(std::vector<uint32_t>& ib, uint64_t code_off, uint64_t table_off, const Region& r, uint32_t w, uint32_t h,
                  bool compute_ring, uint32_t vgprs = 8) {
	const uint64_t code  = CtlVa() + code_off;
	const uint64_t table = CtlVa() + table_off;
	const uint32_t rsrc1 = ((vgprs / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // VGPRs (wave64), denorms, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2 = (5u << 1u) | (1u << 7u) | (1u << 8u);                         // 5 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u}); // START_X/Y/Z, NUM_THREAD_X/Y/Z
	SetSh(ib, 0x240u, {static_cast<uint32_t>(table), static_cast<uint32_t>(table >> 32u), w, h, r.pitch});
	ib.push_back(Pkt3(0x15, 4, compute_ring)); // DISPATCH_DIRECT
	ib.push_back((w + 7u) / 8u);
	ib.push_back((h + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u)); // COMPUTE_SHADER_EN | FORCE_START_AT_0 | ORDER_MODE (wave64)
}
// The dispatch of frame generation's guides (0x0800) and of the calibration's luminance (0x16800).
void EmitWithFactor(std::vector<uint32_t>& ib, uint64_t code_off, uint64_t table_off, uint32_t w, uint32_t h, uint32_t pitch, uint32_t factor,
                    bool compute_ring) {
	const uint64_t code = CtlVa() + code_off, tva = CtlVa() + table_off;
	const uint32_t rsrc1 = ((16u / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // 16 VGPRs wave64, denorms, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2 = (6u << 1u) | (1u << 7u) | (1u << 8u);                          // 6 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u});
	SetSh(ib, 0x240u, {static_cast<uint32_t>(tva), static_cast<uint32_t>(tva >> 32u), w, h, pitch, factor});
	ib.push_back(Pkt3(0x15, 4, compute_ring)); // DISPATCH_DIRECT
	ib.push_back((w + 7u) / 8u);
	ib.push_back((h + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u));
}
void EmitHudless(std::vector<uint32_t>& ib, uint64_t tab, uint32_t w, uint32_t h) {
	const uint64_t code = CtlVa() + 0x12200, tva = CtlVa() + tab;
	const uint32_t rsrc1 = ((16u / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // 16 VGPRs wave64, denorms, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2 = (5u << 1u) | (1u << 7u) | (1u << 8u);                          // 5 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u});
	SetSh(ib, 0x240u, {static_cast<uint32_t>(tva), static_cast<uint32_t>(tva >> 32u), w, h, w});
	ib.push_back(Pkt3(0x15, 4, false)); // DISPATCH_DIRECT (graphics ring)
	ib.push_back((w + 7u) / 8u);
	ib.push_back((h + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u));
}
void WriteTableAt(uint64_t table_off, const Texture& t, const Region& r, uint64_t base) {
	uint32_t w[16] {};
	std::memcpy(w, t.fields, 32);
	w[8]  = static_cast<uint32_t>(base);
	w[9]  = static_cast<uint32_t>(base >> 32u) & 0xffffu;
	w[9] |= (r.bpp & 0x3fffu) << 16u;                       // STRIDE
	w[10] = r.pitch * r.h;                                  // NUM_RECORDS (elements)
	w[11] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) |     // DST_SEL XYZW
	        ((r.format & 0x7fu) << 12u) | (1u << 24u);      // FORMAT, RESOURCE_LEVEL; OOB_SELECT 0 (structured)
	auto* dst = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 16; i++) {
		dst[i] = w[i];
	}
}
void WriteCopyTable(uint64_t table_off, const Texture& src, const Texture& dst) {
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]     = src.fields[i];
		p[8 + i] = dst.fields[i];
	}
}
void WritePssrPackTable(uint64_t table_off, const Texture& src, const Texture& dst, const Texture& depth, const Texture& exposure) {
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]      = src.fields[i];
		p[8 + i]  = dst.fields[i];
		p[16 + i] = depth.fields[i];
		p[24 + i] = exposure.fields[i];
	}
}
void WritePssrTmUnpackTable(uint64_t table_off, const Texture& src, const Texture& dst, const Texture& exposure) {
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]      = src.fields[i];
		p[8 + i]  = dst.fields[i];
		p[16 + i] = exposure.fields[i];
	}
}
void WriteScaleTable(uint64_t table_off, const Texture& src, uint32_t sw, uint32_t sh, const Texture& dst, uint32_t dw, uint32_t dh) {
	namespace Prospero = Libs::Graphics::Prospero;
	const uint32_t tw = src.Width5() + 1u, th = src.Height5() + 1u;
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]     = src.fields[i];
		p[8 + i] = dst.fields[i];
	}
	const auto clamp  = static_cast<uint32_t>(Prospero::SamplerClampMode::kClampLastTexel);
	const auto linear = static_cast<uint32_t>(Prospero::SamplerFilter::kBilinear);
	p[16] = clamp | (clamp << 3u) | (clamp << 6u); // CLAMP_X/Y/Z; normalized coordinates, no aniso
	p[17] = 0u;                                    // MIN_LOD = MAX_LOD = 0
	p[18] = (linear << 20u) | (linear << 22u);     // XY_MAG/MIN_FILTER bilinear, MIP_FILTER none
	p[19] = 0u;
	const float f[4] = {static_cast<float>(sw) / static_cast<float>(dw), static_cast<float>(sh) / static_cast<float>(dh),
	                    1.0f / static_cast<float>(tw), 1.0f / static_cast<float>(th)};
	for (unsigned i = 0; i < 4; i++) {
		uint32_t u;
		std::memcpy(&u, &f[i], 4);
		p[20 + i] = u;
	}
	p[24] = sw - 1u;
	p[25] = sh - 1u;
	p[28] = 0u; // (this text had no jitter: gpu/emit writes 0 for an image without one)
	p[29] = 0u;
}
} // namespace Old

namespace {
constexpr Size kSizes[] = {{1, 1}, {8, 8}, {9, 7}, {32, 18}, {1919, 1081}, {3840, 2160}};

// Where the control buffer can be: addresses that differ in the low and the high half, so that neither half can be a constant.
constexpr uint64_t kPlaces[] = {FakeKfd::kVa, 0x7f0987654000ull};
// The open page at kPlaces[place], which is from now on the previous text's page too. As in the emulator it is never given back.
const ControlPage& Page(size_t place) {
	static ControlPage pages[std::size(kPlaces)];
	FakeKfd::Install().va = kPlaces[place];
	CHECK(pages[place].Open({}) && pages[place].Va() == kPlaces[place]);
	Old::g_va = kPlaces[place];
	return pages[place];
}
Texture Numbered(uint32_t first) { // a T# with eight different words
	Texture t = LinearTexture(0x612300000000ull + (static_cast<uint64_t>(first) << 16u), 1920 + first, 1080 + first, 71);
	for (uint32_t i = 4; i < 8; i++) t.fields[i] = first * 0x01010101u + i;
	return t;
}
// The whole page after `write_new`, and after `write_old`, each on a page full of ones: also what a writer leaves alone must agree.
template <class New, class Before>
void CheckSamePage(New write_new, Before write_old) {
	std::vector<uint8_t> is(kControlBytes, 0xff), was(kControlBytes, 0xff);
	write_new(is.data());
	Old::g_cpu = was.data();
	write_old();
	CHECK(is == was);
}
volatile uint32_t* At(uint8_t* page, uint64_t off) {
	return reinterpret_cast<volatile uint32_t*>(page + off);
}
} // namespace

PICTURE_TEST(EmitDispatchWords) {
	// Each program's place, and the number of VGPRs its call sites asked for.
	const struct {
		ProgramId id;
		uint64_t  at;
		uint32_t  vgprs;
	} programs[] = {{ProgramId::Pack, 0x0000, 8},          {ProgramId::Unpack, 0x0100, 8},       {ProgramId::PackRg16f, 0x0200, 8},
	                {ProgramId::UnpackRgb0, 0x0300, 8},    {ProgramId::Copy4, 0x0400, 8},        {ProgramId::Copy2, 0x0500, 8},
	                {ProgramId::Copy1, 0x0600, 8},         {ProgramId::Copy4A0, 0x0700, 8},      {ProgramId::Scale4A0, 0x11000, 64},
	                {ProgramId::Clear1, 0x12000, 8},       {ProgramId::Copy4Scale, 0x12100, 8},  {ProgramId::Copy4A1, 0x17000, 8},
	                {ProgramId::Copy1Rz, 0x17100, 8},      {ProgramId::Despeckle4, 0x17200, 40}, {ProgramId::Despeckle4g, 0x17400, 44},
	                {ProgramId::Despeckle4gs, 0x17800, 52}, {ProgramId::PssrPack, 0x21000, 28},  {ProgramId::PssrTmUnpackA0, 0x23800, 16},
	                {ProgramId::MvUe4, 0x27000, 16},       {ProgramId::Stamp, 0x10900, 8},
	                {ProgramId::Scale4ExposedA1, 0x11800, 64}, {ProgramId::Copy2Add, 0x10800, 8},
	                {ProgramId::TimesExposure, 0x23E00, 12}};
	for (size_t place = 0; place < std::size(kPlaces); place++) {
		const ControlPage& page = Page(place);
		for (const auto& p: programs) {
			for (const bool compute: {false, true}) {
				for (const Size size: kSizes) {
					Words          is {0xdeadbeef}, was {0xdeadbeef}; // (appended to what is there)
					const uint32_t i = size.w % kSlots;
					Old::Region    r {};
					r.pitch = size.w + 3;
					Old::EmitDispatch(was, p.at, 0x14800 + 128 * i, r, size.w, size.h, compute, p.vgprs);
					Dispatch(is, page, {.program = p.id, .table_va = page.TableVa(SetId::Passthrough, i), .w = size.w, .h = size.h, .s4 = r.pitch,
					                    .compute_ring = compute});
					CHECK(is == was);
				}
			}
		}
	}
	CHECK(std::size(programs) + 3 == std::size(kPrograms)); // the other three: EmitDispatchWithFactor, EmitDispatchHudless
}

PICTURE_TEST(EmitDispatchWithFactor) {
	for (size_t place = 0; place < std::size(kPlaces); place++) {
		const ControlPage& page = Page(place);
		for (const auto& [id, at]: {std::pair {ProgramId::FgGuides, 0x0800u}, std::pair {ProgramId::CalLuma, 0x16800u}}) {
			for (const bool compute: {false, true}) {
				for (const Size size: kSizes) {
					Words          is, was;
					const uint32_t i = size.w % 12;
					Old::EmitWithFactor(was, at, 0x16A00 + 64 * i, size.w, size.h, 1344, 3, compute);
					Dispatch(is, page, {.program = id, .table_va = page.TableVa(SetId::Cal, i), .w = size.w, .h = size.h, .s4 = 1344, .s5 = 3,
					                    .compute_ring = compute});
					CHECK(is == was);
				}
			}
		}
	}
}

PICTURE_TEST(EmitDispatchHudless) {
	for (size_t place = 0; place < std::size(kPlaces); place++) {
		const ControlPage& page = Page(place);
		for (const Size size: kSizes) {
			Words          is, was;
			const uint32_t i = size.w % 6;
			Old::EmitHudless(was, 0x12400 + 64 * i, size.w, size.h);
			Dispatch(is, page, {.program = ProgramId::FgHudless, .table_va = page.TableVa(SetId::Hudless, i), .w = size.w, .h = size.h, .s4 = size.w});
			CHECK(is == was);
		}
	}
}

// The translator restores kTouchedSh after a dispatch and nothing else: the list must be what all the programs' dispatches write.
PICTURE_TEST(EmitWritesTheTouchedRegisters) {
	const ControlPage& page = Page(0);
	std::set<uint32_t> written;
	for (const Program& p: kPrograms) {
		Words w;
		Dispatch(w, page, {.program = p.id, .table_va = page.Va(), .w = 64, .h = 64, .s4 = 1, .s5 = 2});
		for (size_t i = 0; i < w.size();) {
			const uint32_t op = (w[i] >> 8u) & 0xffu, body = ((w[i] >> 16u) & 0x3fffu) + 1u;
			CHECK(w[i] >> 30u == 3 && i + 1 + body <= w.size() && (op == 0x76 || op == 0x15));
			for (uint32_t k = 0; op == 0x76 && k + 1 < body; k++) written.insert(w[i + 1] + k);
			i += 1 + body;
		}
	}
	CHECK(written == std::set<uint32_t>(std::begin(kTouchedSh), std::end(kTouchedSh)));
}

PICTURE_TEST(EmitCopyFor) {
	for (uint32_t f = 0; f < 512; f++) {
		CHECK(CopyFor(f) == (f == 71 || f == 36 ? ProgramId::Copy4 : f == 29 ? ProgramId::Copy2 : ProgramId::Copy1));
	}
}

PICTURE_TEST(EmitTables) {
	const Texture a = Numbered(1), b = Numbered(2), c = Numbered(3), d = Numbered(4);
	CheckSamePage([&](uint8_t* p) { WriteImages(At(p, 0x1040), {&a, &b}); }, [&] { Old::WriteCopyTable(0x1040, a, b); });
	CheckSamePage([&](uint8_t* p) { WriteImages(At(p, 0x21800), {&a, &b, &c, &d}); }, [&] { Old::WritePssrPackTable(0x21800, a, b, c, d); });
	CheckSamePage([&](uint8_t* p) { WriteImages(At(p, 0x24000), {&a, &b, &c}); }, [&] { Old::WritePssrTmUnpackTable(0x24000, a, b, c); });

	const LinearPlane planes[] = {{0x100, 0, 1920, 1080, 8, 1920, 71}, {0, 0, 1, 1, 16, 1, 77}, {0, 0, 65535, 3, 4, 65536, 29}};
	for (const LinearPlane& l: planes) {
		const Old::Region r {l.offset, l.bytes, l.w, l.h, l.bpp, l.pitch, l.format};
		const uint64_t    va = 0x7f1234567890ull;
		CheckSamePage([&](uint8_t* p) { WriteImageAndPlane(At(p, 0x2000), a, l, va); }, [&] { Old::WriteTableAt(0x2000, a, r, va); });
	}
	for (const Size from: kSizes) {
		for (const Size to: kSizes) {
			CheckSamePage([&](uint8_t* p) { WriteScale(At(p, 0x20000), a, from, {}, b, to); },
			              [&] { Old::WriteScaleTable(0x20000, a, from.w, from.h, b, to.w, to.h); });
		}
	}
}

// (as the emulator wrote them before: SET_SH_REG for graphics, from SPI_SHADER_USER_DATA_PS_0 on)
PICTURE_TEST(EmitPixelUserData) {
	Words          words {1u};
	const uint32_t two[] = {0xaaaa, 0xbbbb}, eight[] = {1, 2, 3, 4, 5, 6, 7, 8};
	SetPixelUserData(words, 0, two);
	CHECK((words == Words {1u, 0xc0027600, 0x00c, 0xaaaa, 0xbbbb}));
	words.clear();
	SetPixelUserData(words, 8, eight);
	CHECK((words == Words {0xc0087600, 0x014, 1, 2, 3, 4, 5, 6, 7, 8}));
}

PICTURE_TEST(EmitRunIf) {
	Words out {1};
	RunIf(out, 0x612345678010ull, {7, 8, 9}, false);
	RunIf(out, 0x612345678010ull, {}, true);
	CHECK((out == Words {1, 0xc0032200, 0x45678010, 0x6123, 0, 3, 7, 8, 9, 0xc0032202, 0x45678010, 0x6123, 0, 0}));
}
