// The program of the plain scaling (native_gpu/upscaler/scale4_a0.s) run from its source, a pixel at a time, on a made-up scene: the tables that gpu/emit
// writes and the program that reads them, together. What the GPU does beside it (tiling, formats, its rounding) is not shown.
#include "graphics/native_gpu/upscaler/upscalerShaders.h"
#include "graphics/picture/gpu/emit.h"
#include "picture/check.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Picture;

namespace {
struct Picture4 { // four floats a pixel
	Size               size;
	std::vector<float> v;
	explicit Picture4(Size s): size(s), v(static_cast<size_t>(s.w) * s.h * 4) {}
	float*                     At(uint32_t x, uint32_t y) { return &v[(static_cast<size_t>(y) * size.w + x) * 4]; }
	[[nodiscard]] const float* At(int x, int y) const { // clamped to the edge
		const auto cx = static_cast<size_t>(std::clamp(x, 0, static_cast<int>(size.w) - 1)), cy = static_cast<size_t>(std::clamp(y, 0, static_cast<int>(size.h) - 1));
		return &v[(cy * size.w + cx) * 4];
	}
	[[nodiscard]] std::array<float, 4> Bilinear(float u, float w) const {
		const float x = u * static_cast<float>(size.w) - 0.5f, y = w * static_cast<float>(size.h) - 0.5f;
		const int   ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
		const float fx = x - static_cast<float>(ix), fy = y - static_cast<float>(iy);
		std::array<float, 4> out {};
		for (size_t c = 0; c < 4; c++) {
			out[c] = (At(ix, iy)[c] * (1 - fx) + At(ix + 1, iy)[c] * fx) * (1 - fy) + (At(ix, iy + 1)[c] * (1 - fx) + At(ix + 1, iy + 1)[c] * fx) * fy;
		}
		return out;
	}
};

// One lane of a compute program in the assembler's text. It knows the instructions of scale4_a0.s and fails at any other.
class Program {
public:
	Program(const std::string& file, bool exposed) {
		std::ifstream in(file);
		CHECK(in.good());
		bool skips = false;
		for (std::string line; std::getline(in, line);) {
			line = line.substr(0, line.find("//"));
			std::replace(line.begin(), line.end(), ',', ' ');
			std::vector<std::string> words;
			for (size_t at = 0; (at = line.find_first_not_of(" \t\r", at)) != std::string::npos;) {
				const size_t end = line.find_first_of(" \t\r", at);
				words.push_back(line.substr(at, end - at));
				if (end == std::string::npos) break;
				at = end;
			}
			if (words.empty() || words[0].back() == ':') continue;
			if (words[0] == ".ifdef") skips = !exposed;
			else if (words[0] == ".else") skips = !skips;
			else if (words[0] == ".endif") skips = false;
			else if (!skips) Add(words);
		}
		CHECK(code_.size() > 100);
	}
	// The pixel (x, y) of an output of `size`. False: the program has written none.
	bool Run(std::span<const uint32_t> table, const Picture4& from, Size size, uint32_t x, uint32_t y, std::array<float, 4>* out) {
		s_ = {};
		v_ = {};
		s_[2] = size.w, s_[3] = size.h, s_[5] = x / 8, s_[6] = y / 8;
		v_[0]    = y % 8 * 8 + x % 8;
		written_ = false;
		on_      = true;
		table_   = table;
		from_    = &from;
		for (const auto& i: code_) {
			if (!on_) break; // (s_cbranch_execz to the end)
			i.run(*this, i);
		}
		*out = result_;
		return written_;
	}

private:
	struct Operand {
		char     file  = 0; // 's', 'v', 'c' (VCC), 0: a constant
		bool     minus = false;
		uint32_t value = 0; // the register, or the constant's bits
	};
	struct Step {
		std::function<void(Program&, const Step&)> run;
		std::vector<Operand>                       a;
	};
	static Operand Read(std::string word) {
		Operand o;
		if (word == "vcc") return {'c', false, 0};
		if (word.size() > 1 && word[0] == '-' && std::isalpha(static_cast<unsigned char>(word[1])) != 0) o.minus = true, word.erase(0, 1);
		if ((word[0] == 's' || word[0] == 'v') && word.size() > 1) {
			o.file  = word[0];
			o.value = static_cast<uint32_t>(std::atoi(word.c_str() + (word[1] == '[' ? 2 : 1)));
			return o;
		}
		const bool real = word.find('.') != std::string::npos;
		o.value         = real ? std::bit_cast<uint32_t>(std::strtof(word.c_str(), nullptr)) : static_cast<uint32_t>(std::strtoll(word.c_str(), nullptr, 0));
		return o;
	}
	uint32_t U(const Operand& o) const { return o.file == 's' ? s_[o.value] : o.file == 'v' ? v_[o.value] : o.value; }
	float    F(const Operand& o) const { return o.minus ? -std::bit_cast<float>(U(o)) : std::bit_cast<float>(U(o)); }
	bool&    Lane(const Operand& o) { return o.file == 'c' ? vcc_ : masks_[o.value]; }
	void     Set(const Operand& o, uint32_t bits) { (o.file == 's' ? s_[o.value] : v_[o.value]) = bits; }

	static Step Real(std::vector<Operand> a, float (*f)(float, float, float, float)) { // the last: what the destination held
		return {[f](Program& p, const Step& i) {
			        const auto arg = [&](size_t n) { return n < i.a.size() ? p.F(i.a[n]) : 0.0f; };
			        p.Set(i.a[0], std::bit_cast<uint32_t>(f(arg(1), arg(2), arg(3), arg(0))));
		        },
		        std::move(a)};
	}
	static Step Whole(std::vector<Operand> a, uint32_t (*f)(uint32_t, uint32_t, uint32_t)) {
		return {[f](Program& p, const Step& i) {
			        const auto arg = [&](size_t n) { return n < i.a.size() ? p.U(i.a[n]) : 0u; };
			        p.Set(i.a[0], f(arg(1), arg(2), arg(3)));
		        },
		        std::move(a)};
	}
	static int I(uint32_t v) { return static_cast<int>(v); }

	void Add(const std::vector<std::string>& words) {
		using Reals  = float (*)(float, float, float, float);
		using Wholes = uint32_t (*)(uint32_t, uint32_t, uint32_t);
		static const std::map<std::string, Reals> kReals = {
		    {"v_add_f32", [](float a, float b, float, float) { return a + b; }},
		    {"v_sub_f32", [](float a, float b, float, float) { return a - b; }},
		    {"v_mul_f32", [](float a, float b, float, float) { return a * b; }},
		    {"v_floor_f32", [](float a, float, float, float) { return std::floor(a); }},
		    {"v_rcp_f32", [](float a, float, float, float) { return 1.0f / a; }},
		    {"v_fma_f32", [](float a, float b, float c, float) { return std::fma(a, b, c); }},
		    {"v_fmac_f32", [](float a, float b, float, float d) { return std::fma(a, b, d); }},
		    {"v_min_f32", [](float a, float b, float, float) { return std::fmin(a, b); }},
		    {"v_max_f32", [](float a, float b, float, float) { return std::fmax(a, b); }},
		    {"v_min3_f32", [](float a, float b, float c, float) { return std::fmin(std::fmin(a, b), c); }},
		    {"v_max3_f32", [](float a, float b, float c, float) { return std::fmax(std::fmax(a, b), c); }},
		};
		static const std::map<std::string, Wholes> kWholes = {
		    {"v_mov_b32", [](uint32_t a, uint32_t, uint32_t) { return a; }},
		    {"s_mov_b32", [](uint32_t a, uint32_t, uint32_t) { return a; }},
		    {"v_and_b32", [](uint32_t a, uint32_t b, uint32_t) { return a & b; }},
		    {"v_lshrrev_b32", [](uint32_t a, uint32_t b, uint32_t) { return b >> a; }},
		    {"v_lshl_add_u32", [](uint32_t a, uint32_t b, uint32_t c) { return (a << b) + c; }},
		    {"v_add_nc_u32", [](uint32_t a, uint32_t b, uint32_t) { return a + b; }},
		    {"v_max_i32", [](uint32_t a, uint32_t b, uint32_t) { return static_cast<uint32_t>(std::max(I(a), I(b))); }},
		    {"v_min_i32", [](uint32_t a, uint32_t b, uint32_t) { return static_cast<uint32_t>(std::min(I(a), I(b))); }},
		    {"v_cvt_f32_u32", [](uint32_t a, uint32_t, uint32_t) { return std::bit_cast<uint32_t>(static_cast<float>(a)); }},
		    {"v_cvt_i32_f32", [](uint32_t a, uint32_t, uint32_t) { return static_cast<uint32_t>(static_cast<int>(std::bit_cast<float>(a))); }},
		};
		static const std::map<std::string, uint32_t> kLoads = {{"s_load_dword", 1}, {"s_load_dwordx2", 2}, {"s_load_dwordx4", 4}, {"s_load_dwordx8", 8}};

		const std::string&   op = words[0];
		std::vector<Operand> a;
		for (size_t i = 1; i < words.size() && words[i].find(':', words[i][0] == 's' || words[i][0] == 'v' ? words[i].size() : 0) == std::string::npos; i++) {
			if (words[i] != "unorm") a.push_back(Read(words[i]));
		}
		if (const auto r = kReals.find(op); r != kReals.end()) {
			code_.push_back(Real(std::move(a), r->second));
		} else if (const auto w = kWholes.find(op); w != kWholes.end()) {
			code_.push_back(Whole(std::move(a), w->second));
		} else if (const auto l = kLoads.find(op); l != kLoads.end()) {
			code_.push_back({[n = l->second](Program& p, const Step& i) {
				                 CHECK(i.a[2].value / 4 + n <= p.table_.size());
				                 for (uint32_t k = 0; k < n; k++) p.s_[i.a[0].value + k] = p.table_[i.a[2].value / 4 + k];
			                 },
			                 std::move(a)});
		} else if (op == "v_cmp_gt_u32") {
			code_.push_back({[](Program& p, const Step& i) { p.Lane(i.a[0]) = p.U(i.a[1]) > p.U(i.a[2]); }, std::move(a)});
		} else if (op == "s_and_b64") {
			code_.push_back({[](Program& p, const Step& i) { p.Lane(i.a[0]) = p.Lane(i.a[1]) && p.Lane(i.a[2]); }, std::move(a)});
		} else if (op == "s_and_saveexec_b64") {
			code_.push_back({[](Program& p, const Step& i) { p.on_ = p.Lane(i.a[1]); }, std::move(a)});
		} else if (op == "image_sample_lz") {
			code_.push_back({[](Program& p, const Step& i) {
				                 const auto c = p.from_->Bilinear(std::bit_cast<float>(p.v_[i.a[1].value]), std::bit_cast<float>(p.v_[i.a[1].value + 1]));
				                 for (uint32_t k = 0; k < 4; k++) p.v_[i.a[0].value + k] = std::bit_cast<uint32_t>(c[k]);
			                 },
			                 std::move(a)});
		} else if (op == "image_load") {
			code_.push_back({[](Program& p, const Step& i) {
				                 const float* c = p.from_->At(I(p.v_[i.a[1].value]), I(p.v_[i.a[1].value + 1]));
				                 for (uint32_t k = 0; k < 4; k++) p.v_[i.a[0].value + k] = std::bit_cast<uint32_t>(c[k]);
			                 },
			                 std::move(a)});
		} else if (op == "image_store") {
			code_.push_back({[](Program& p, const Step& i) {
				                 for (uint32_t k = 0; k < 4; k++) p.result_[k] = std::bit_cast<float>(p.v_[i.a[0].value + k]);
				                 p.written_ = true;
			                 },
			                 std::move(a)});
		} else if (op != "s_waitcnt" && op != "s_cbranch_execz" && op != "s_endpgm") {
			std::fprintf(stderr, "an instruction this test does not know: %s\n", op.c_str());
			CHECK(false);
		}
	}

	std::vector<Step>         code_;
	std::array<uint32_t, 128> s_ {};
	std::array<uint32_t, 64>  v_ {};
	std::array<bool, 128>     masks_ {};
	bool                      vcc_ = false, on_ = true, written_ = false;
	std::array<float, 4>      result_ {};
	std::span<const uint32_t> table_;
	const Picture4*           from_ = nullptr;
};

constexpr Size  kRender {64, 36}, kOutput {96, 54};
const char*     kSource = KYTY_TITLE_PROFILES "/../../src/graphics/native_gpu/upscaler/scale4_a0.s";
constexpr float kJitters[][2] = {{0, 0}, {0.5f, -0.5f}, {-0.375f, 0.25f}, {0.125f, 0.375f}, {-0.25f, -0.4375f}};

// The scene in render pixels: detail in every direction, none finer than four pixels.
float Scene(float x, float y) {
	return 1.0f + 0.5f * std::sin(1.3f * x + 0.4f * y) + 0.3f * std::cos(1.1f * y - 0.3f * x);
}
// As a camera draws it that its jitter has moved by (jx, jy) pixels, to the right and down.
Picture4 Drawn(float jx, float jy) {
	Picture4 p(kRender);
	for (uint32_t y = 0; y < kRender.h; y++) {
		for (uint32_t x = 0; x < kRender.w; x++) {
			const float v = Scene(static_cast<float>(x) + 0.5f - jx, static_cast<float>(y) + 0.5f - jy);
			for (uint32_t c = 0; c < 4; c++) p.At(x, y)[c] = v * static_cast<float>(c + 1);
		}
	}
	return p;
}
Picture4 Scaled(Program& program, const Picture4& from, Gpu::Shift shift, float factor = 1.0f) {
	std::array<uint32_t, 32> table {};
	Gpu::WriteScale(table.data(), Gpu::LinearTexture(0x100000, from.size.w, from.size.h, Gpu::kRgba16f), from.size, shift,
	                Gpu::LinearTexture(0x200000, kOutput.w, kOutput.h, Gpu::kRgba16f), kOutput);
	table[26] = std::bit_cast<uint32_t>(factor);
	Picture4 out(kOutput);
	for (uint32_t y = 0; y < kOutput.h; y++) {
		for (uint32_t x = 0; x < kOutput.w; x++) {
			std::array<float, 4> pixel {};
			CHECK(program.Run(table, from, kOutput, x, y, &pixel));
			std::copy(pixel.begin(), pixel.end(), out.At(x, y));
		}
	}
	std::array<float, 4> none {};
	CHECK(!program.Run(table, from, kOutput, kOutput.w, 0, &none) && !program.Run(table, from, kOutput, 0, kOutput.h, &none));
	return out;
}
// The mean difference of the red channel away from the edges.
double Apart(const Picture4& a, const Picture4& b) {
	double sum = 0, n = 0;
	for (int y = 4; y < static_cast<int>(kOutput.h) - 4; y++) {
		for (int x = 4; x < static_cast<int>(kOutput.w) - 4; x++) sum += std::fabs(a.At(x, y)[0] - b.At(x, y)[0]), n++;
	}
	return sum / n;
}
} // namespace

// A standing scene stands still on the screen, wherever the frame's jitter has drawn it.
PICTURE_TEST(ScaleTakesTheJitterOut) {
	Program        program(kSource, false);
	const Picture4 still = Scaled(program, Drawn(0, 0), {});
	Picture4       scene(kOutput);
	for (uint32_t y = 0; y < kOutput.h; y++) {
		for (uint32_t x = 0; x < kOutput.w; x++) *scene.At(x, y) = Scene((static_cast<float>(x) + 0.5f) * 2 / 3, (static_cast<float>(y) + 0.5f) * 2 / 3);
	}
	CHECK(Apart(still, scene) < 0.03);
	for (const auto& [x, y]: kJitters) {
		if (x == 0) continue;
		const Picture4 drawn = Drawn(x, y);
		const double   out = Apart(Scaled(program, drawn, {x, y}), still), left_in = Apart(Scaled(program, drawn, {}), still), twice = Apart(Scaled(program, drawn, {-x, -y}), still);
		CHECK(out < 0.03 && left_in > 4 * out && twice > 1.5 * left_in);
	}
}

// The other form of the program reads the same words, and its factor beside them.
PICTURE_TEST(ScaleExposedTakesTheJitterOut) {
	Program        plain(kSource, false), exposed(kSource, true);
	const Picture4 drawn = Drawn(0.5f, -0.5f), a = Scaled(plain, drawn, {0.5f, -0.5f}), b = Scaled(exposed, drawn, {0.5f, -0.5f}, 2.5f);
	for (const auto& [x, y]: {std::pair {0, 0}, std::pair {47, 31}, std::pair {95, 53}}) {
		for (int c = 0; c < 3; c++) CHECK(std::fabs(b.At(x, y)[c] - 2.5f * a.At(x, y)[c]) < 1e-4f);
		CHECK(a.At(x, y)[3] == 0.0f && b.At(x, y)[3] == 1.0f);
	}
}

// The words the GPU gets were made from this source: both forms load two dwords at +0x70 (gen.sh has to run after a change of the source).
PICTURE_TEST(ScaleWordsAreOfThisSource) {
	const auto loads = [](std::span<const uint32_t> words) {
		for (size_t i = 0; i + 1 < words.size(); i++) {
			if (words[i] == 0xf4040a80u && words[i + 1] == 0xfa000070u) return true;
		}
		return false;
	};
	CHECK(loads(k_upscaler_scale4_a0) && loads(k_upscaler_scale4_exposed_a1));
}
