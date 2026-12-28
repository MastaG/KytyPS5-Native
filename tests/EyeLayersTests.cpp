// The layers over a headset's 3D picture (graphics/presentation/headsetPanels.h, graphics/native_gpu/eyeLayers.h, eyeLayersSeen.s, eyeLayers.s).
// The geometry is held against rays that are followed one by one; the two shaders are run as they are assembled, instruction by
// instruction, on the memory the emulator fills for them, and held against a picture that is made slowly, with many rays a pixel. What this
// machine leaves out: caches, the order of the GPU's work, how the hardware rounds a filtered read.
#include "graphics/native_gpu/eyeLayers.h"
#include "graphics/presentation/headsetPanels.h"

#include "graphics/native_gpu/eyeLayersSeenShader.inc"
#include "graphics/native_gpu/eyeLayersShader.inc"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <vector>

using namespace Libs::Graphics::NativeGpu;
using namespace Libs::Vr;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what, int line) {
	if (!ok) {
		std::printf("FAILED line %d: %s\n", line, what);
		g_failed++;
	}
}
#define CHECK(x) Check((x), #x, __LINE__)

using Colour = std::array<double, 4>;

struct Image {
	uint32_t           width = 0, height = 0;
	std::vector<float> texels; // red, green, blue, alpha

	Image() = default;
	Image(uint32_t w, uint32_t h, const std::function<Colour(uint32_t, uint32_t)>& of): width(w), height(h), texels(size_t {4} * w * h) {
		for (uint32_t y = 0; y < h; y++) {
			for (uint32_t x = 0; x < w; x++) {
				const auto c = of(x, y);
				for (size_t i = 0; i < 4; i++) {
					At(x, y)[i] = static_cast<float>(c[i]);
				}
			}
		}
	}
	[[nodiscard]] float*       At(uint32_t x, uint32_t y) { return &texels[4 * (size_t {y} * width + x)]; }
	[[nodiscard]] const float* At(uint32_t x, uint32_t y) const { return &texels[4 * (size_t {y} * width + x)]; }
	// Bilinear, clamped to the edge.
	[[nodiscard]] Colour Sample(double u, double v) const {
		const double x  = std::clamp(u * width - 0.5, 0.0, width - 1.0), y = std::clamp(v * height - 0.5, 0.0, height - 1.0);
		const auto   x0 = static_cast<uint32_t>(x), y0 = static_cast<uint32_t>(y);
		const auto   x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
		Colour       c {};
		for (size_t i = 0; i < 4; i++) {
			const double up = At(x0, y0)[i] * (1.0 - (x - x0)) + At(x1, y0)[i] * (x - x0), down = At(x0, y1)[i] * (1.0 - (x - x0)) + At(x1, y1)[i] * (x - x0);
			c[i]            = up * (1.0 - (y - y0)) + down * (y - y0);
		}
		return c;
	}
};

// One wave of 64 threads of a gfx10 compute shader, with the instructions the two shaders have and no others.
class Wave {
public:
	std::map<uint32_t, Image*>* images = nullptr; // by the descriptor's first word
	uint64_t                    samples = 0, loads = 0, stores = 0, steps = 0, memory = 0;

	void Run(std::span<const uint32_t> code, uint64_t table, uint32_t s2, uint32_t s3, uint32_t group_x, uint32_t group_y) {
		std::memset(m_s, 0xcd, sizeof(m_s)); // (nothing may be taken for 0 that was never written)
		std::memset(m_v, 0xcd, sizeof(m_v));
		Set64(0, table);
		m_s[2] = s2, m_s[3] = s3, m_s[4] = group_x, m_s[5] = group_y;
		for (uint32_t i = 0; i < 64; i++) {
			m_v[0][i] = i % 8, m_v[1][i] = i / 8;
		}
		Set64(EXEC, ~0ull);
		for (size_t pc = 0; m_ok;) {
			if (pc >= code.size() || ++steps > 100000000) {
				return Fail("ran away", 0);
			}
			const uint32_t w = code[pc++];
			m_literal        = pc < code.size() ? &code[pc] : nullptr;
			m_used           = 0;
			if ((w >> 23u) == 0x17fu) { // SOPP
				const auto to = static_cast<size_t>(static_cast<int64_t>(pc) + static_cast<int16_t>(w & 0xffffu));
				switch ((w >> 16u) & 0x7fu) {
					case 1: return;
					case 2: pc = to; break;
					case 4: pc = m_scc ? pc : to; break;
					case 5: pc = m_scc ? to : pc; break;
					case 8: pc = Get64(EXEC) == 0 ? to : pc; break;
					case 9: pc = Get64(EXEC) != 0 ? to : pc; break;
					case 12: break; // s_waitcnt
					default: return Fail("SOPP", w);
				}
				continue;
			}
			if ((w >> 23u) == 0x17du) {
				Sop1(w);
			} else if ((w >> 23u) == 0x17eu) {
				Sopc(w);
			} else if ((w >> 30u) == 2) {
				Sop2(w);
			} else if ((w >> 26u) == 0x3du) {
				Smem(w, code[pc++]);
			} else if ((w >> 26u) == 0x35u) {
				Vop3(w, code[pc++]);
			} else if ((w >> 26u) == 0x3cu) {
				Mimg(w, code[pc++]);
			} else if ((w >> 26u) == 0x37u) {
				Global(w, code[pc++]);
			} else if ((w >> 25u) == 0x3fu) {
				Vop1(w);
			} else if ((w >> 25u) == 0x3eu) {
				Vopc(w);
			} else if ((w >> 31u) == 0) {
				Vop2(w);
			} else {
				return Fail("an encoding", w);
			}
			pc += m_used;
		}
	}
	[[nodiscard]] bool Ok() const { return m_ok; }

private:
	static constexpr uint32_t VCC = 106, EXEC = 126;

	void Fail(const char* what, uint32_t w) {
		if (m_ok) {
			std::printf("the machine does not know %s %08x\n", what, w);
		}
		m_ok = false;
	}
	[[nodiscard]] uint64_t Get64(uint32_t s) const { return m_s[s] | (uint64_t {m_s[s + 1]} << 32u); }
	void                   Set64(uint32_t s, uint64_t v) { m_s[s] = static_cast<uint32_t>(v), m_s[s + 1] = static_cast<uint32_t>(v >> 32u); }
	// A scalar operand, or a constant.
	uint32_t Src(uint32_t code) {
		if (code < 128) {
			return m_s[code];
		}
		if (code <= 192) {
			return code - 128;
		}
		if (code <= 208) {
			return 192 - code;
		}
		if (code >= 240 && code <= 247) {
			constexpr float values[8] = {0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, 4.0f, -4.0f};
			return std::bit_cast<uint32_t>(values[code - 240]);
		}
		if (code == 255) {
			m_used = 1;
			return *m_literal;
		}
		Fail("an operand", code);
		return 0;
	}
	uint64_t Src64(uint32_t code) { return code < 128 ? Get64(code) : static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(Src(code)))); }
	uint32_t Lane(uint32_t code, uint32_t lane) { return code >= 256 ? m_v[code - 256][lane] : Src(code); }
	template <typename F> void Lanes(F&& f) {
		const uint64_t exec = Get64(EXEC);
		for (uint32_t i = 0; i < 64; i++) {
			if ((exec >> i & 1u) != 0) {
				f(i);
			}
		}
	}

	void Sop1(uint32_t w) {
		const uint32_t to = (w >> 16u) & 0x7fu, from = w & 0xffu;
		switch ((w >> 8u) & 0xffu) {
			case 3: m_s[to] = Src(from); break;
			case 4: Set64(to, Src64(from)); break;
			case 0x14: m_s[to] = Src64(from) == 0 ? ~0u : static_cast<uint32_t>(std::countr_zero(Src64(from))); break;
			default: Fail("SOP1", w);
		}
	}
	void Sopc(uint32_t w) {
		const uint32_t a = Src(w & 0xffu), b = Src((w >> 8u) & 0xffu);
		switch ((w >> 16u) & 0x7fu) {
			case 6: m_scc = a == b; break;
			case 0xb: m_scc = a <= b; break;
			case 0xd: m_scc = (a >> (b & 31u) & 1u) != 0; break;
			default: Fail("SOPC", w);
		}
	}
	void Sop2(uint32_t w) {
		const uint32_t to = (w >> 16u) & 0x7fu, ca = w & 0xffu, cb = (w >> 8u) & 0xffu;
		const auto     wide = [&](uint64_t v) {
			Set64(to, v);
			m_scc = v != 0;
		};
		switch ((w >> 23u) & 0x7fu) {
			case 0: {
				const uint64_t sum = uint64_t {Src(ca)} + Src(cb);
				m_s[to] = static_cast<uint32_t>(sum), m_scc = (sum >> 32u) != 0;
				break;
			}
			case 1: {
				const uint32_t a = Src(ca), b = Src(cb);
				m_s[to] = a - b, m_scc = b > a;
				break;
			}
			case 4: {
				const uint64_t sum = uint64_t {Src(ca)} + Src(cb) + (m_scc ? 1u : 0u);
				m_s[to] = static_cast<uint32_t>(sum), m_scc = (sum >> 32u) != 0;
				break;
			}
			case 0xb: Set64(to, m_scc ? Src64(ca) : Src64(cb)); break;
			case 0xe: m_s[to] = Src(ca) & Src(cb), m_scc = m_s[to] != 0; break;
			case 0xf: wide(Src64(ca) & Src64(cb)); break;
			case 0x11: wide(Src64(ca) | Src64(cb)); break;
			case 0x1e: m_s[to] = Src(ca) << (Src(cb) & 31u), m_scc = m_s[to] != 0; break;
			case 0x1f: wide(Src64(ca) << (Src(cb) & 63u)); break;
			default: Fail("SOP2", w);
		}
	}
	void Smem(uint32_t w, uint32_t more) {
		const uint32_t op = (w >> 18u) & 0xffu, to = (w >> 6u) & 0x7fu;
		if (op > 4 || (more >> 25u) != 0x7du || (more & 0x100000u) != 0) {
			return Fail("SMEM", w);
		}
		const uint64_t from = Get64((w & 0x3fu) * 2) + (more & 0xfffffu);
		std::memcpy(&m_s[to], reinterpret_cast<const void*>(from), size_t {4} << op);
	}
	void Vop1(uint32_t w) {
		const uint32_t to = (w >> 17u) & 0xffu, from = w & 0x1ffu, op = (w >> 9u) & 0xffu;
		Lanes([&](uint32_t i) {
			const uint32_t v = Lane(from, i);
			const auto     f = std::bit_cast<float>(v);
			switch (op) {
				case 1: m_v[to][i] = v; break;
				case 6: m_v[to][i] = std::bit_cast<uint32_t>(static_cast<float>(v)); break;
				case 0x22: m_v[to][i] = std::bit_cast<uint32_t>(std::ceil(f)); break;
				case 0x2a: m_v[to][i] = std::bit_cast<uint32_t>(1.0f / f); break;
				default: Fail("VOP1", w);
			}
		});
	}
	void Alu(uint32_t op, uint32_t to, uint32_t i, uint32_t a, uint32_t b, bool vcc, uint32_t w) {
		const auto x = std::bit_cast<float>(a), y = std::bit_cast<float>(b);
		const auto put = [&](float f) { m_v[to][i] = std::bit_cast<uint32_t>(f); };
		switch (op) {
			case 1: m_v[to][i] = vcc ? b : a; break;
			case 3: put(x + y); break;
			case 4: put(x - y); break;
			case 8: put(x * y); break;
			case 0xf: put(std::fmin(x, y)); break;
			case 0x10: put(std::fmax(x, y)); break;
			case 0x1a: m_v[to][i] = b << (a & 31u); break;
			case 0x1b: m_v[to][i] = a & b; break;
			case 0x1c: m_v[to][i] = a | b; break;
			case 0x25: m_v[to][i] = a + b; break;
			default: Fail("VOP2", w);
		}
	}
	void Vop2(uint32_t w) {
		const uint64_t vcc = Get64(VCC);
		Lanes([&](uint32_t i) { Alu(w >> 25u, (w >> 17u) & 0xffu, i, Lane(w & 0x1ffu, i), m_v[(w >> 9u) & 0xffu][i], (vcc >> i & 1u) != 0, w); });
	}
	void Vop3(uint32_t w, uint32_t more) {
		const uint32_t op = (w >> 16u) & 0x3ffu, abs = (w >> 8u) & 7u;
		if ((op != 0x101 && op != 0x103 && op != 0x108) || (w & 0xf800u) != 0 || (more >> 27u) != 0) {
			return Fail("VOP3", w);
		}
		const uint64_t mask = op == 0x101 ? Get64((more >> 18u) & 0x1ffu) : 0;
		Lanes([&](uint32_t i) {
			uint32_t a = Lane(more & 0x1ffu, i), b = Lane((more >> 9u) & 0x1ffu, i);
			a          = (abs & 1u) != 0 ? a & 0x7fffffffu : a;
			b          = (abs & 2u) != 0 ? b & 0x7fffffffu : b;
			Alu(op & 0xffu, w & 0xffu, i, a, b, (mask >> i & 1u) != 0, w);
		});
	}
	void Vopc(uint32_t w) {
		uint64_t out = 0;
		Lanes([&](uint32_t i) {
			const uint32_t a = Lane(w & 0x1ffu, i), b = m_v[(w >> 9u) & 0xffu][i];
			const auto     x = std::bit_cast<float>(a), y = std::bit_cast<float>(b);
			bool           is = false;
			switch ((w >> 17u) & 0xffu) {
				case 1: is = x < y; break;
				case 3: is = x <= y; break;
				case 4: is = x > y; break;
				case 6: is = x >= y; break;
				case 0xc4: is = a > b; break;
				case 0xc5: is = a != b; break;
				default: Fail("VOPC", w);
			}
			out |= uint64_t {is ? 1u : 0u} << i;
		});
		Set64(VCC, out);
	}
	void Mimg(uint32_t w, uint32_t more) {
		const uint32_t op = (w >> 18u) & 0x7fu, at = more & 0xffu, data = (more >> 8u) & 0xffu, resource = ((more >> 16u) & 0x1fu) * 4;
		const auto     image = images->find(m_s[resource]);
		if ((w >> 8u & 0xfu) != 0xfu || image == images->end()) {
			return Fail("an image", w);
		}
		auto& t = *image->second;
		Lanes([&](uint32_t i) {
			if (op == 0x27) {
				samples++;
				if (m_s[((more >> 21u) & 0x1fu) * 4] != 0x92u) {
					return Fail("a sampler", w);
				}
				const auto c = t.Sample(std::bit_cast<float>(m_v[at][i]), std::bit_cast<float>(m_v[at + 1][i]));
				for (uint32_t k = 0; k < 4; k++) {
					m_v[data + k][i] = std::bit_cast<uint32_t>(static_cast<float>(c[k]));
				}
				return;
			}
			const uint32_t x = m_v[at][i], y = m_v[at + 1][i];
			if (x >= t.width || y >= t.height || (op != 0 && op != 8)) {
				return Fail("a texel", op);
			}
			(op == 0 ? loads : stores)++;
			for (uint32_t k = 0; k < 4; k++) {
				if (op == 0) {
					m_v[data + k][i] = std::bit_cast<uint32_t>(t.At(x, y)[k]);
				} else {
					t.At(x, y)[k] = std::clamp(std::bit_cast<float>(m_v[data + k][i]), 0.0f, 1.0f);
				}
			}
		});
	}
	void Global(uint32_t w, uint32_t more) {
		const uint32_t op = (w >> 18u) & 0x7fu, saddr = (more >> 16u) & 0x7fu, data = (more >> 8u) & 0xffu, to = more >> 24u;
		if (((w >> 14u) & 3u) != 2 || (w & 0x800u) != 0) {
			return Fail("FLAT", w);
		}
		Lanes([&](uint32_t i) {
			auto* at = reinterpret_cast<uint32_t*>(Get64(saddr) + m_v[more & 0xffu][i] + (w & 0x7ffu));
			memory++;
			switch (op) {
				case 0xf: std::memcpy(m_loaded, at, 12), m_v[to][i] = m_loaded[0], m_v[to + 1][i] = m_loaded[1], m_v[to + 2][i] = m_loaded[2]; break;
				case 0x36: *at = std::min(*at, m_v[data][i]); break;
				case 0x38: *at = std::max(*at, m_v[data][i]); break;
				default: Fail("GLOBAL", w);
			}
		});
	}

	uint32_t        m_s[128] {};
	uint32_t        m_v[256][64] {};
	uint32_t        m_loaded[3] {};
	bool            m_scc = false, m_ok = true;
	const uint32_t* m_literal = nullptr;
	size_t          m_used    = 0;
};

struct Lenses {
	double out = 1.376, in = 0.839, top = 1.0, bottom = 0.9, offset = 0.0315;
};

struct Panel {
	Image         image;
	EyeLayerBlend blend          = EyeLayerBlend::Premultiplied;
	float         metres[2]      = {3.2f, 1.8f};
	float         position[3]    = {0.0f, 0.0f, -2.0f};
	float         orientation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	bool          in_eye         = false; // both eyes side by side in the image
	// The part of the image that is meant; 0: all of it.
	std::array<uint32_t, 4> part {};
};

struct Scene {
	uint32_t           width = 96, height = 80; // of an eye
	Lenses             lenses;
	std::vector<float> columns[2], rows[2]; // the title's foveation
	bool               squeezed = true;
	std::vector<Panel> panels;

	struct Out {
		Image    picture;
		uint64_t samples = 0, loads = 0, stores = 0, memory = 0;
		uint32_t scans = 0;
	};
};

Colour Under(uint32_t x, uint32_t y) {
	return {0.2 + 0.3 * ((x / 7 + y / 5) % 2), 0.5, 0.1 + 0.002 * (x % 100), 0.75};
}

constexpr uint32_t PICTURE = 0x1000, TEXTURES = 0x2000;

NativeEyeLayer Describe(const Panel& p, uint32_t number, double offset) {
	NativeEyeLayer l;
	l.width = p.image.width, l.height = p.image.height, l.bytes = 1;
	l.blend  = p.blend;
	l.in_eye = p.in_eye;
	for (uint32_t eye = 0; eye < 2; eye++) {
		auto& e      = l.eyes[eye];
		e.texture[0] = TEXTURES + number;
		e.part       = p.part[2] != 0 ? p.part : p.in_eye ? std::array<uint32_t, 4> {eye * l.width / 2, 0, l.width / 2, l.height} : std::array<uint32_t, 4> {0, 0, l.width, l.height};
		const auto        w = static_cast<float>(l.width), h = static_cast<float>(l.height);
		const TexturePart part {static_cast<float>(e.part[0]) / w, static_cast<float>(e.part[1]) / h, static_cast<float>(e.part[2]) / w, static_cast<float>(e.part[3]) / h};
		e.map = p.in_eye ? MapInEye(part) : MapPanel(p.metres, p.position, p.orientation, static_cast<float>(eye == 0 ? -offset : offset), part);
	}
	return l;
}

// As Shadow::CopyEyes and ComposeHeadsetPicture do it.
Scene::Out Shaders(Scene& scene) {
	Scene::Out out;
	out.picture = Image(2 * scene.width, scene.height, Under);
	std::vector<NativeEyeLayer> layers;
	std::map<uint32_t, Image*>  images {{PICTURE, &out.picture}};
	for (auto& p: scene.panels) {
		images[TEXTURES + static_cast<uint32_t>(layers.size())] = &p.image;
		layers.push_back(Describe(p, static_cast<uint32_t>(layers.size()), scene.lenses.offset));
	}
	CHECK(ValidEyeLayers(layers));
	const uint64_t     room = EyeLayersRoom(scene.width, scene.height);
	std::vector<uint8_t> bytes(room + 256 + 64, 0xee);
	auto* const        base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(bytes.data()) + 255) & ~uintptr_t {255});
	const auto         at   = reinterpret_cast<uint64_t>(base);
	const uint32_t     picture[8] = {PICTURE}, sampler[4] = {0x92u, 0x00fff000u, 0x05500000u, 0u};
	auto&              memory = *new (base) EyeLayersMemory;
	const auto         scans  = FillEyeLayers(layers, picture, sampler, scene.width, scene.height, at, memory);
	auto*              places = reinterpret_cast<EyePixelPlace*>(base + sizeof(EyeLayersMemory));
	const auto&        l      = scene.lenses;
	for (int eye = 0; eye < 2; eye++) {
		for (int way = 0; way < 2; way++) {
			std::vector<EyePixel> pixels(way == 0 ? scene.width : scene.height);
			const double          from = way == 1 ? l.top : eye == 0 ? -l.out : -l.in, to = way == 1 ? -l.bottom : eye == 0 ? l.in : l.out;
			EyePixels(way == 0 ? scene.columns[eye] : scene.rows[eye], scene.squeezed, static_cast<float>(from), static_cast<float>(to), pixels);
			for (const auto& p: pixels) {
				*places++ = {p.tangent, p.width, p.place};
			}
		}
	}
	CHECK(reinterpret_cast<uint8_t*>(places) == base + room);
	Wave wave;
	wave.images = &images;
	out.scans   = scans.count;
	for (uint32_t i = 0; i < scans.count; i++) {
		for (uint32_t y = 0; y < scans.groups[i][1]; y++) {
			for (uint32_t x = 0; x < scans.groups[i][0]; x++) {
				wave.Run(kEyeLayersSeenShader, at + offsetof(EyeLayersMemory, scans) + sizeof(EyeLayersMemory::Scan) * i, 0, 0, x, y);
			}
		}
	}
	const uint64_t scanned = wave.samples;
	wave.memory            = 0;
	for (uint32_t eye = 0; eye < 2; eye++) {
		for (uint32_t y = 0; y < (scene.height + 7) / 8; y++) {
			for (uint32_t x = 0; x < (scene.width + 7) / 8; x++) {
				wave.Run(kEyeLayersShader, at + offsetof(EyeLayersMemory, eyes) + sizeof(EyeLayersMemory::Eye) * eye, eye * scene.width, scene.width, x, y);
			}
		}
	}
	CHECK(wave.Ok());
	CHECK(base[room] == 0xee && base[room + 31] == 0xee); // nothing was written behind it
	out.samples = wave.samples - scanned, out.loads = wave.loads, out.stores = wave.stores, out.memory = wave.memory;
	return out;
}

// Turns v by the quaternion q (x, y, z, w), as q v q*.
std::array<double, 3> Turn(const std::array<double, 4>& q, const std::array<double, 3>& v) {
	const auto times = [](const std::array<double, 4>& a, const std::array<double, 4>& b) {
		return std::array<double, 4> {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
		                              a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
	};
	const auto r = times(times(q, {v[0], v[1], v[2], 0.0}), {-q[0], -q[1], -q[2], q[3]});
	return {r[0], r[1], r[2]};
}

// Where the ray from an eye in the direction (tx, ty, -1) hits a panel: 0 to 1 over it, from its upper left corner. The ray is brought into the
// panel's space, where the panel is the plane z = 0 and is seen from z > 0.
bool Hit(const Panel& p, double eye_x, double tx, double ty, double (&uv)[2]) {
	const std::array<double, 4> back {-p.orientation[0], -p.orientation[1], -p.orientation[2], p.orientation[3]};
	const auto                  eye = Turn(back, {eye_x - p.position[0], -static_cast<double>(p.position[1]), -static_cast<double>(p.position[2])});
	const auto                  way = Turn(back, {tx, ty, -1.0});
	if (eye[2] <= 0.0 || way[2] >= -1e-9) {
		return false;
	}
	const double s = -eye[2] / way[2];
	uv[0]          = (eye[0] + s * way[0]) / p.metres[0] + 0.5;
	uv[1]          = 0.5 - (eye[1] + s * way[1]) / p.metres[1];
	return uv[0] >= 0.0 && uv[0] <= 1.0 && uv[1] >= 0.0 && uv[1] <= 1.0;
}

// The table's place for an evenly spaced one, and back by trying.
double Drawn(const std::vector<float>& table, double even) {
	const double at = std::clamp(even * static_cast<double>(table.size()) - 0.5, 0.0, static_cast<double>(table.size()) - 1.0);
	const auto   k  = std::min(static_cast<size_t>(at), table.size() - 2);
	return table[k] + (static_cast<double>(table[k + 1]) - table[k]) * (at - static_cast<double>(k));
}
double Even(const std::vector<float>& table, double place) {
	double low = 0.0, high = 1.0;
	for (int i = 0; i < 60; i++) {
		const double middle = 0.5 * (low + high);
		(Drawn(table, middle) < place ? low : high) = middle;
	}
	return 0.5 * (low + high);
}

// The same picture by `rays` x `rays` rays a pixel.
Image Slowly(const Scene& scene, int rays) {
	Image       out(2 * scene.width, scene.height, Under);
	const auto& l = scene.lenses;
	for (uint32_t eye = 0; eye < 2; eye++) {
		const double left = eye == 0 ? l.out : l.in, right = eye == 0 ? l.in : l.out, eye_x = eye == 0 ? -l.offset : l.offset;
		const auto   look = [&](const std::vector<float>& table, uint32_t count) {
			std::vector<double> at(size_t {count} * static_cast<size_t>(rays));
			for (size_t i = 0; i < at.size(); i++) {
				at[i] = (static_cast<double>(i) + 0.5) / static_cast<double>(at.size());
				at[i] = !table.empty() && scene.squeezed ? Even(table, at[i]) : at[i];
			}
			return at;
		};
		const auto look_x = look(scene.columns[eye], scene.width), look_y = look(scene.rows[eye], scene.height);
		for (uint32_t y = 0; y < scene.height; y++) {
			for (uint32_t x = 0; x < scene.width; x++) {
				float* to = out.At(eye * scene.width + x, y);
				for (const auto& p: scene.panels) {
					Colour sum {};
					for (int ray = 0; ray < rays * rays; ray++) {
						const double px = look_x[x * static_cast<size_t>(rays) + static_cast<size_t>(ray % rays)], py = look_y[y * static_cast<size_t>(rays) + static_cast<size_t>(ray / rays)];
						double       uv[2];
						if (p.in_eye) { // the texel the title drew for this pixel
							const double mx = (x + 0.5) / scene.width, my = (y + 0.5) / scene.height;
							const bool   spread = !scene.columns[eye].empty() && !scene.squeezed;
							uv[0]               = ((spread ? Drawn(scene.columns[eye], mx) : mx) + eye) * 0.5;
							uv[1]               = spread ? Drawn(scene.rows[eye], my) : my;
						} else if (!Hit(p, eye_x, -left + (left + right) * px, l.top - (l.top + l.bottom) * py, uv)) {
							continue;
						} else if (p.part[2] != 0) {
							uv[0] = (p.part[0] + uv[0] * p.part[2]) / p.image.width;
							uv[1] = (p.part[1] + uv[1] * p.part[3]) / p.image.height;
						}
						auto c = p.image.Sample(uv[0], uv[1]);
						if (p.blend == EyeLayerBlend::Alpha) {
							c[0] *= c[3], c[1] *= c[3], c[2] *= c[3];
						}
						for (size_t i = 0; i < 4; i++) {
							sum[i] += c[i] / (rays * rays);
						}
					}
					const double through = p.blend == EyeLayerBlend::Add ? 1.0 : 1.0 - sum[3];
					for (size_t i = 0; i < 3; i++) {
						to[i] = static_cast<float>(to[i] * through + sum[i]);
					}
				}
				for (size_t i = 0; i < 4; i++) {
					to[i] = std::clamp(to[i], 0.0f, 1.0f);
				}
			}
		}
	}
	return out;
}

struct Difference {
	double most = 0.0, mean = 0.0;
};
Difference Compare(const Image& a, const Image& b) {
	Difference d;
	CHECK(a.texels.size() == b.texels.size());
	for (size_t i = 0; i < a.texels.size(); i++) {
		const double e = std::abs(static_cast<double>(a.texels[i]) - b.texels[i]);
		d.most         = std::max(d.most, e);
		d.mean += e / static_cast<double>(a.texels.size());
	}
	return d;
}

// Smooth, half transparent, its colour multiplied by its alpha.
Colour Soft(double x, double y) {
	const double a = 0.5 + 0.4 * std::sin(6.0 * x) * std::cos(5.0 * y);
	return {a * (0.5 + 0.5 * std::sin(9.0 * x)), a * y, a * (1.0 - x), a};
}
Image SoftImage(uint32_t w, uint32_t h) {
	return {w, h, [&](uint32_t x, uint32_t y) { return Soft((x + 0.5) / w, (y + 0.5) / h); }};
}

std::vector<float> Foveation(size_t n, double centre) {
	// Most of the drawn picture for what is near `centre`.
	std::vector<float> t(n);
	const auto         place = [&](double s) { return std::atan(4.0 * (s - centre)); };
	for (size_t i = 0; i < n; i++) {
		t[i] = static_cast<float>((place((static_cast<double>(i) + 0.5) / static_cast<double>(n)) - place(0.0)) / (place(1.0) - place(0.0)));
	}
	return t;
}

void Foveate(Scene& s) {
	for (int eye = 0; eye < 2; eye++) {
		s.columns[eye] = Foveation(150, eye == 0 ? 0.6 : 0.4);
		s.rows[eye]    = Foveation(120, 0.45);
	}
}

void Pixels() {
	const auto near = [](double a, double b, double by) { return std::abs(a - b) <= by; };
	// Evenly drawn.
	std::vector<EyePixel> p(100);
	EyePixels({}, true, -1.5f, 0.5f, p);
	CHECK(near(p[0].tangent, -1.49, 1e-6) && near(p[99].tangent, 0.49, 1e-6) && near(p[50].width, 0.02, 1e-6) && near(p[50].place, 0.505, 1e-6));
	EyePixels({}, false, 1.0f, -1.0f, p); // rows: from the top down
	CHECK(near(p[0].tangent, 0.99, 1e-6) && near(p[99].tangent, -0.99, 1e-6) && p[3].width > 0.0f);
	// Squeezed: against the table looked up backwards by trying; spread out: evenly, with the place from the table.
	const auto table = Foveation(777, 0.3);
	for (const bool squeezed: {true, false}) {
		EyePixels(table, squeezed, -1.5f, 0.5f, p);
		double sum = 0.0;
		for (size_t i = 0; i < p.size(); i++) {
			const double middle = (static_cast<double>(i) + 0.5) / 100.0;
			CHECK(near(p[i].tangent, -1.5 + 2.0 * (squeezed ? Even(table, middle) : middle), 2e-5));
			CHECK(near(p[i].place, squeezed ? middle : Drawn(table, middle), 1e-6));
			CHECK(near(p[i].width, squeezed ? 2.0 * (Even(table, (static_cast<double>(i) + 1) / 100.0) - Even(table, static_cast<double>(i) / 100.0)) : 0.02, 6e-3 * (squeezed ? 1 : 0) + 1e-6));
			CHECK(p[i].width >= 0.0f);
			sum += p[i].width;
		}
		CHECK(near(sum, 2.0, 1e-4)); // no part of the view twice, none left out
	}
	// A table that stands still, and one that does not begin or end at the edge: always numbers, never backwards.
	for (const std::vector<float>& odd: {std::vector<float> {0.0f, 0.5f, 0.5f, 0.5f, 1.0f}, {0.2f, 0.2f, 0.9f}, {0.1f, 0.9f}}) {
		EyePixels(odd, true, -1.0f, 1.0f, p);
		for (size_t i = 0; i < p.size(); i++) {
			CHECK(p[i].tangent >= -1.0f && p[i].tangent <= 1.0f && p[i].width >= 0.0f && (i == 0 || p[i].tangent >= p[i - 1].tangent));
		}
	}
	std::vector<EyePixel> none;
	EyePixels(table, true, -1.0f, 1.0f, none);
}

void Maps() {
	std::mt19937                           random(7);
	std::uniform_real_distribution<double> one(-1.0, 1.0);
	int                                    hits = 0, misses = 0, behind = 0;
	for (int i = 0; i < 20000; i++) {
		Panel  p;
		double q[4], length = 0.0;
		for (double& v: q) {
			v = one(random);
			length += v * v;
		}
		if (length < 0.01) {
			continue;
		}
		// Most of them not far from facing the eyes.
		for (int k = 0; k < 3; k++) {
			q[k] *= i % 4 == 0 ? 1.0 : 0.3;
		}
		q[3]   = i % 4 == 0 ? q[3] : 1.0;
		length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
		for (int k = 0; k < 4; k++) {
			p.orientation[k] = static_cast<float>(q[k] / length);
		}
		p.metres[0] = static_cast<float>(1.5 + one(random));
		p.metres[1] = static_cast<float>(1.5 + one(random));
		for (int k = 0; k < 3; k++) {
			p.position[k] = static_cast<float>(one(random) - (k == 2 ? 1.5 : 0.0));
		}
		const double      eye = 0.0315 * (i % 2 == 0 ? 1 : -1), tx = 1.4 * one(random), ty = 1.2 * one(random);
		const TexturePart part {0.25f, 0.125f, 0.5f, 0.75f};
		const auto        m = MapPanel(p.metres, p.position, p.orientation, static_cast<float>(eye), part);
		const double      d = m[6] * tx + m[7] * ty + m[8];
		double            uv[2] {};
		const bool        hit = Hit(p, eye, tx, ty, uv);
		if (m == PanelMap {}) {
			behind++;
			CHECK(!hit);
			continue;
		}
		if (std::abs(d) < 0.02) {
			continue; // (along the panel: neither is exact)
		}
		const double u = (m[0] * tx + m[1] * ty + m[2]) / d, v = (m[3] * tx + m[4] * ty + m[5]) / d;
		if (hit) {
			hits++;
			CHECK(d > 0.0 && std::abs(u - (0.25 + 0.5 * uv[0])) < 2e-4 && std::abs(v - (0.125 + 0.75 * uv[1])) < 2e-4);
		} else {
			misses++;
			CHECK(d <= 0.0 || u < 0.25 + 1e-4 || u > 0.75 - 1e-4 || v < 0.125 + 1e-4 || v > 0.875 - 1e-4);
		}
	}
	std::printf("  rays: %d hit, %d beside, %d on a back\n", hits, misses, behind);
	CHECK(hits > 2000 && misses > 2000 && behind > 200);
	// The panels of PPSA01556: the one ahead is in the middle between the eyes, a little to the inside for each.
	const float metres[2] = {3.2f, 1.8f}, ahead[3] = {0.0f, 0.0f, -2.0f}, none[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	const auto  left = MapPanel(metres, ahead, none, -0.0315f, {}), right = MapPanel(metres, ahead, none, 0.0315f, {});
	CHECK(left[8] == 1.0f && std::abs(left[2] - (0.5f - 0.0315f / 3.2f)) < 1e-6f && std::abs(right[2] - (0.5f + 0.0315f / 3.2f)) < 1e-6f && std::abs(left[5] - 0.5f) < 1e-6f);
	CHECK(std::abs(left[0] - 2.0f / 3.2f) < 1e-6f && std::abs(left[4] + 2.0f / 1.8f) < 1e-6f); // (up is a smaller row)
	// Seen from behind there is nothing.
	const float back[4] = {0.0f, 1.0f, 0.0f, 0.0f}, after[3] = {0.0f, 0.0f, 2.0f};
	CHECK(MapPanel(metres, ahead, back, 0.0f, {}) == PanelMap {} && MapPanel(metres, after, none, 0.0f, {}) == PanelMap {});
}

void Bounds() {
	Panel p;
	p.image    = Image(64, 32, [](uint32_t, uint32_t) { return Colour {}; });
	const auto good = Describe(p, 0, 0.03);
	const auto bad  = [&](auto&& change) {
        auto l = good;
        change(l);
        return !ValidEyeLayers(std::span(&l, 1));
	};
	CHECK(ValidEyeLayers(std::span(&good, 1)) && ValidEyeLayers({}));
	CHECK(bad([](auto& l) { l.eyes[1].part[2] = 0; }) && bad([](auto& l) { l.eyes[0].part[3] = 33; }) && bad([](auto& l) { l.eyes[0].part[0] = 1; }));
	CHECK(bad([](auto& l) { l.eyes[1].part = {0xffffffffu, 0, 2, 32}; }) && bad([](auto& l) { l.eyes[1].part = {2, 0, 0xffffffffu, 32}; }));
	CHECK(bad([](auto& l) { l.width = 0; }) && bad([](auto& l) { l.width = 8193; }) && bad([](auto& l) { l.blend = static_cast<EyeLayerBlend>(3); }));
	const std::vector<NativeEyeLayer> five(5, good);
	CHECK(!ValidEyeLayers(five) && ValidEyeLayers(std::span(five).first(4)));
	CHECK(EyeLayersRoom(2000, 2040) == 2560 + 2 * 16 * 4040);
	// Four layers with a texture for each eye fill it, and no more.
	std::vector<NativeEyeLayer> four(4, good);
	for (uint32_t i = 0; i < 4; i++) {
		four[i].in_eye             = true;
		four[i].eyes[1].texture[0] = 100 + i;
	}
	EyeLayersMemory memory;
	const uint32_t  picture[8] = {1}, sampler[4] = {2};
	const auto      scans      = FillEyeLayers(four, picture, sampler, 2000, 2040, 0x10000, memory);
	CHECK(scans.count == 8 && scans.groups[7] == (std::array<uint32_t, 2> {4, 2}) && memory.scans[7].seen == 0x10000 + 7 * 16 && memory.eyes[1].layer[3].seen == 0x10000 + 7 * 16);
	CHECK(memory.eyes[1].places == 0x10000 + 2560 + 16 * 4040 && memory.eyes[0].layers == 4);
}

void Pictures() {
	// One panel over the middle, as wide pixels as texels; then small texels, squeezed, spread out, turned, seen from the side.
	for (const int kind: {0, 1, 2, 3, 4}) {
		Scene scene;
		Panel p;
		p.image = kind == 0 ? SoftImage(150, 90) : SoftImage(400, 230);
		if (kind >= 2) {
			Foveate(scene);
			scene.squeezed = kind != 3;
		}
		if (kind == 4) { // turned about the upright and leaned back
			const float q[4] = {0.18f, 0.35f, 0.06f, 0.0f};
			std::copy_n(q, 3, p.orientation);
			p.orientation[3] = std::sqrt(1.0f - q[0] * q[0] - q[1] * q[1] - q[2] * q[2]);
			p.position[0]    = 0.4f;
			p.position[1]    = -0.2f;
		}
		scene.panels.push_back(std::move(p));
		const auto done = Shaders(scene);
		const auto slow = Slowly(scene, 12);
		const auto d    = Compare(done.picture, slow);
		std::printf("  picture %d: at most %.4f off, %.5f on average, %llu reads for %llu pixels\n", kind, d.most, d.mean, static_cast<unsigned long long>(done.samples), static_cast<unsigned long long>(done.stores));
		// (at the panel's edge a few reads a pixel stand for how much of it is covered)
		CHECK(d.mean < 0.003 && d.most < 0.3 && Compare(slow, Image(2 * scene.width, scene.height, Under)).mean > 0.03);
		CHECK(done.scans == 1 && done.loads == done.stores && done.stores > 1000 && done.stores < 2ull * scene.width * scene.height);
	}
}

// Thin lines in a panel whose texels are smaller than the pixels: each pixel shows what there is in it, however the panel moves by parts of a texel.
void NoShimmer() {
	double most = 0.0, least = 1.0, off = 0.0;
	for (int step = 0; step < 8; step++) {
		Scene scene;
		scene.width = 64, scene.height = 16;
		scene.lenses = {0.5, 0.5, 0.2, 0.2, 0.0};
		Panel p;
		p.image       = Image(512, 64, [](uint32_t x, uint32_t) { return x % 8 == 3 ? Colour {1, 1, 1, 1} : Colour {0, 0, 0, 1}; });
		p.metres[0]   = 4.7f; // 3.4 texels a pixel
		p.metres[1]   = 4.0f;
		p.position[0] = static_cast<float>(step) * 4.0f / 512.0f / 3.0f;
		scene.panels.push_back(std::move(p));
		const auto done = Shaders(scene);
		const auto slow = Slowly(scene, 24);
		double     sum  = 0.0;
		for (uint32_t x = 4; x < 60; x++) {
			off = std::max(off, std::abs(static_cast<double>(done.picture.At(x, 8)[0]) - slow.At(x, 8)[0]));
			sum += done.picture.At(x, 8)[0] / 56.0;
		}
		most  = std::max(most, sum);
		least = std::min(least, sum);
	}
	std::printf("  lines of 1/8: from %.4f to %.4f, a pixel at most %.4f off\n", least, most, off);
	CHECK(least > 0.115 && most < 0.135 && off < 0.05);
}

void Blending() {
	const auto flat = [](const Colour& c) { return Image(64, 64, [&](uint32_t, uint32_t) { return c; }); };
	const auto over = [&](std::vector<std::pair<Colour, EyeLayerBlend>> all) {
		Scene scene;
		scene.width = scene.height = 16;
		for (const auto& [c, blend]: all) {
			Panel p;
			p.image     = flat(c);
			p.blend     = blend;
			p.metres[0] = p.metres[1] = 50.0f;
			scene.panels.push_back(std::move(p));
		}
		const auto out = Shaders(scene).picture;
		const auto u   = Under(5, 5);
		const auto c   = out.At(5, 5);
		CHECK(std::abs(c[3] - u[3]) < 1e-6); // the picture's own alpha stays
		return Colour {c[0], c[1], c[2], 0.0};
	};
	const auto is = [](const Colour& a, const Colour& b) { return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) < 1e-4; };
	const auto u  = Under(5, 5);
	using B       = EyeLayerBlend;
	CHECK(is(over({{{0.3, 0.2, 0.1, 0.5}, B::Premultiplied}}), {0.3 + u[0] * 0.5, 0.2 + u[1] * 0.5, 0.1 + u[2] * 0.5, 0}));
	CHECK(is(over({{{0.3, 0.2, 0.1, 0.5}, B::Alpha}}), {0.15 + u[0] * 0.5, 0.1 + u[1] * 0.5, 0.05 + u[2] * 0.5, 0}));
	CHECK(is(over({{{0.3, 0.2, 0.1, 0.5}, B::Add}}), {0.3 + u[0], 0.2 + u[1], 0.1 + u[2], 0}));
	CHECK(is(over({{{0.9, 0.9, 0.9, 0.0}, B::Add}}), {1.0, 1.0, 1.0, 0})); // (no more than white)
	CHECK(is(over({{{0.0, 0.0, 0.0, 0.25}, B::Premultiplied}}), {u[0] * 0.75, u[1] * 0.75, u[2] * 0.75, 0})); // a shade
	// The later one is on top.
	CHECK(is(over({{{1, 0, 0, 1}, B::Premultiplied}, {{0, 1, 0, 1}, B::Premultiplied}}), {0, 1, 0, 0}));
	CHECK(is(over({{{0.2, 0, 0, 1}, B::Add}, {{0, 0.5, 0, 0.5}, B::Premultiplied}, {{0.1, 0.1, 0.1, 0}, B::Add}}), {(u[0] + 0.2) * 0.5 + 0.1, u[1] * 0.5 + 0.6, u[2] * 0.5 + 0.1, 0}));
}

// The layers of PPSA01556: three panels and a second 3D picture in the eyes as the first one is drawn.
Scene Title(bool shown) {
	Scene scene;
	Foveate(scene);
	const auto nothing = [](uint32_t, uint32_t) { return Colour {}; };
	Panel      main, damage, caption, second;
	main.image           = shown ? Image(192, 108, [](uint32_t x, uint32_t y) { return Colour {x > 150 && y < 20 ? 0.4 : 0.0, 0.0, 0.0, 1.0}; }) : Image(192, 108, [](uint32_t, uint32_t) { return Colour {0, 0, 0, 1}; });
	main.blend           = EyeLayerBlend::Add;
	damage.image         = shown ? Image(192, 108, [](uint32_t x, uint32_t y) {
        const double r = std::hypot(x / 96.0 - 1.0, y / 54.0 - 1.0), a = std::clamp(r - 0.8, 0.0, 0.6);
        return Colour {a, 0.0, 0.0, a};
    }) : Image(192, 108, nothing);
	damage.metres[0]     = 6.4f;
	damage.metres[1]     = 3.6f;
	damage.position[2]   = -1.0f;
	caption.image        = shown ? Image(192, 108, [](uint32_t x, uint32_t y) { return y > 80 && y < 90 && x > 60 && x < 130 ? Colour {1, 1, 1, 1} : Colour {}; }) : Image(192, 108, nothing);
	caption.position[2]  = -1.8f;
	second.in_eye        = true;
	second.image         = shown ? Image(192, 80, [](uint32_t x, uint32_t y) { return (x % 96) > 40 && (x % 96) < 60 && y > 30 && y < 50 ? Colour {0.0, 0.3, 0.3, 0.6} : Colour {}; }) : Image(192, 80, nothing);
	scene.panels.push_back(std::move(main));
	scene.panels.push_back(std::move(damage));
	scene.panels.push_back(std::move(caption));
	scene.panels.push_back(std::move(second));
	return scene;
}

void AllLayers() {
	for (const bool squeezed: {true, false}) {
		auto scene     = Title(true);
		scene.squeezed = squeezed;
		const auto done = Shaders(scene);
		const auto d    = Compare(done.picture, Slowly(scene, 8));
		std::printf("  all layers: at most %.4f off, %.5f on average; %llu reads for %llu of %u pixels\n", d.most, d.mean, static_cast<unsigned long long>(done.samples),
		            static_cast<unsigned long long>(done.stores), 2 * scene.width * scene.height);
		CHECK(d.mean < 0.004 && d.most < 0.35);
		CHECK(done.scans == 5); // the panels once, the second picture for each eye
	}
	// The second picture's pixels are its texels where neither is spread out.
	auto alone = Title(true);
	alone.panels.erase(alone.panels.begin(), alone.panels.begin() + 3);
	CHECK(Compare(Shaders(alone).picture, Slowly(alone, 1)).most < 1e-4);
}

// Panels with nothing on them, as the title gives them most of the time: no pixel is looked at, none is touched.
void Nothing() {
	auto       scene = Title(false);
	const auto done  = Shaders(scene);
	CHECK(done.samples == 0 && done.loads == 0 && done.stores == 0 && done.memory == 0);
	CHECK(Compare(done.picture, Image(2 * scene.width, scene.height, Under)).most == 0.0);
	// A single texel, in any corner: it is found, and little more than it is read.
	for (const auto& [tx, ty]: {std::pair {0u, 0u}, {191u, 0u}, {0u, 107u}, {191u, 107u}, {100u, 50u}, {15u, 16u}}) {
		auto one = Title(false);
		one.panels[2].image.At(tx, ty)[0] = one.panels[2].image.At(tx, ty)[3] = 1.0f;
		const auto found = Shaders(one);
		CHECK(found.stores > 0 && found.stores < 1200 && Compare(found.picture, Slowly(one, 12)).most < 0.12);
	}
	// A panel behind the head, or beside what the eyes see.
	auto away                       = Title(true);
	away.panels.erase(away.panels.begin() + 3);
	for (auto& p: away.panels) {
		p.position[2] = -p.position[2];
	}
	CHECK(Shaders(away).stores == 0);
	for (auto& p: away.panels) {
		p.position[0] = 90.0f;
		p.position[2] = -2.0f;
	}
	CHECK(Shaders(away).stores == 0);
}

// A part of a texture: what lies beside it is not seen, not even at its edge.
void Parts() {
	Scene scene;
	Panel p;
	p.image = Image(200, 160, [](uint32_t x, uint32_t y) { return x >= 40 && x < 140 && y >= 50 && y < 110 ? Colour {0.0, 0.5, 0.0, 0.5} : Colour {1, 0, 0, 1}; });
	p.part  = {40, 50, 100, 60};
	scene.panels.push_back(std::move(p));
	const auto done = Shaders(scene);
	double     red  = 0.0;
	for (uint32_t y = 0; y < scene.height; y++) {
		for (uint32_t x = 0; x < 2 * scene.width; x++) {
			red = std::max(red, done.picture.At(x, y)[0] - Under(x, y)[0]);
		}
	}
	CHECK(done.stores > 1000 && red < 0.3); // (half a texel of the neighbour, as the texture unit filters)
	CHECK(Compare(done.picture, Slowly(scene, 12)).mean < 0.003);
}

// Pictures whose sides are no multiple of a group.
void OddSizes() {
	auto scene  = Title(true);
	scene.width = 93, scene.height = 77;
	scene.panels.pop_back();
	const auto done = Shaders(scene);
	CHECK(Compare(done.picture, Slowly(scene, 8)).mean < 0.004);
}

} // namespace

int main() {
	Pixels();
	Maps();
	Bounds();
	Pictures();
	NoShimmer();
	Blending();
	AllLayers();
	Nothing();
	Parts();
	OddSizes();
	if (g_failed == 0) {
		std::puts("EyeLayersTests: ok");
	}
	return g_failed == 0 ? 0 : 1;
}
