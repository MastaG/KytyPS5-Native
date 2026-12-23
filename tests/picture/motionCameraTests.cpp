// gpu/motionReconstruct: the motion it makes of the depth, against a camera of its own that shares nothing with it but the convention of the matrices.
#include "graphics/picture/gpu/motionReconstruct.h"

#include "picture/check.h"

#include <cmath>
#include <utility>

namespace MR = Picture::Gpu::MotionReconstruct;

#define NEAR(A, B, WITHIN) CHECK(std::fabs(static_cast<double>(A) - static_cast<double>(B)) <= (WITHIN))

namespace {
// World to view: yaw about Y, then roll about the view axis; a pinhole; reversed Z without a far plane.
struct Camera {
	double pos[3];
	double yaw, roll; // radians
	double xs, ys, near;
	void ToView(const double w[3], double v[3]) const {
		const double d[3] = {w[0] - pos[0], w[1] - pos[1], w[2] - pos[2]};
		const double c = std::cos(yaw), s = std::sin(yaw);
		const double a[3] = {c * d[0] - s * d[2], d[1], s * d[0] + c * d[2]};
		const double cr = std::cos(roll), sr = std::sin(roll);
		v[0] = cr * a[0] + sr * a[1];
		v[1] = -sr * a[0] + cr * a[1];
		v[2] = a[2];
	}
	void FromView(const double v[3], double w[3]) const {
		const double cr = std::cos(roll), sr = std::sin(roll);
		const double a[3] = {cr * v[0] - sr * v[1], sr * v[0] + cr * v[1], v[2]};
		const double c = std::cos(yaw), s = std::sin(yaw);
		w[0] = c * a[0] + s * a[2] + pos[0];
		w[1] = a[1] + pos[1];
		w[2] = -s * a[0] + c * a[2] + pos[2];
	}
	// Row-vector matrices as UE4 keeps them: clip = [x, y, z, 1] * M. The view matrix from ToView itself (rows: the
	// world axes' images, then the origin's), so only the matrix convention is shared with the code under test.
	void ViewMatrix(double m[16]) const {
		const double zero[3] = {0, 0, 0};
		double       o[3];
		ToView(zero, o);
		for (int i = 0; i < 3; i++) {
			double e[3] = {0, 0, 0}, r[3];
			e[i] = 1;
			ToView(e, r);
			for (int j = 0; j < 3; j++) m[i * 4 + j] = r[j] - o[j];
			m[i * 4 + 3] = 0;
		}
		for (int j = 0; j < 3; j++) m[12 + j] = o[j];
		m[15] = 1;
	}
	void ProjMatrix(double m[16]) const { // reversed Z, infinite far: clip = (x xs, y ys, near, z)
		for (int i = 0; i < 16; i++) m[i] = 0;
		m[0]  = xs;
		m[5]  = ys;
		m[11] = 1;
		m[14] = near;
	}
};

void Mul(const double a[16], const double b[16], double o[16]) {
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 4; j++) {
			double s = 0;
			for (int k = 0; k < 4; k++) s += a[i * 4 + k] * b[k * 4 + j];
			o[i * 4 + j] = s;
		}
}
bool Inverse(const double m[16], double o[16]) { // Gauss-Jordan with partial pivoting
	double a[4][8];
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i * 4 + j] : (j - 4 == i ? 1 : 0);
	for (int c = 0; c < 4; c++) {
		int p = c;
		for (int r = c + 1; r < 4; r++)
			if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
		if (std::fabs(a[p][c]) < 1e-12) return false;
		for (int j = 0; j < 8; j++) std::swap(a[c][j], a[p][j]);
		const double d = a[c][c];
		for (int j = 0; j < 8; j++) a[c][j] /= d;
		for (int r = 0; r < 4; r++)
			if (r != c) {
				const double f = a[r][c];
				for (int j = 0; j < 8; j++) a[r][j] -= f * a[c][j];
			}
	}
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 4; j++) o[i * 4 + j] = a[i][j + 4];
	return true;
}
// ClipToPrevClip = inverse(View_cur * Proj) * (View_prev * Proj), as floats.
void ClipToPrevClip(const Camera& cur, const Camera& prev, float out[16]) {
	double vc[16], pc[16], vp[16], pp[16], vpc[16], vpp[16], inv[16], m[16];
	cur.ViewMatrix(vc);
	cur.ProjMatrix(pc);
	prev.ViewMatrix(vp);
	prev.ProjMatrix(pp);
	Mul(vc, pc, vpc);
	Mul(vp, pp, vpp);
	CHECK(Inverse(vpc, inv));
	Mul(inv, vpp, m);
	for (int i = 0; i < 16; i++) out[i] = static_cast<float>(m[i]);
}

// Expected UV motion (current minus previous) of pixel (x, y) at device depth d, from the cameras alone (no matrices).
void Expected(const Camera& cur, const Camera& prev, uint32_t x, uint32_t y, uint32_t w, uint32_t h, double d, double uv[2]) {
	const double u = (x + 0.5) / w, v = (y + 0.5) / h;
	const double sx = u * 2 - 1, sy = 1 - v * 2;
	double pu = 0, pv = 0;
	if (d > 0) {
		const double z = cur.near / d; // reversed Z, infinite far: d = near / z
		const double view[3] = {sx / cur.xs * z, sy / cur.ys * z, z};
		double world[3], pview[3];
		cur.FromView(view, world);
		prev.ToView(world, pview);
		pu = (prev.xs * pview[0] / pview[2] + 1) / 2;
		pv = (1 - prev.ys * pview[1] / pview[2]) / 2;
	} else { // the sky: a direction, only rotation moves it
		const double dir_view[3] = {sx / cur.xs, sy / cur.ys, 1};
		const double zero[3] = {0, 0, 0};
		double a[3], b[3], pview[3];
		cur.FromView(dir_view, a);
		cur.FromView(zero, b);
		const double dir_world[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
		Camera rot = prev;
		rot.pos[0] = rot.pos[1] = rot.pos[2] = 0; // (yaw and roll kept)
		rot.ToView(dir_world, pview);
		pu = (prev.xs * pview[0] / pview[2] + 1) / 2;
		pv = (1 - prev.ys * pview[1] / pview[2]) / 2;
	}
	uv[0] = u - pu;
	uv[1] = v - pv;
}

MR::Params Ue4Params() {
	MR::Params p;
	p.matrix_off     = 1952;
	p.velocity_scale = 1.0f / (0.499f * 0.5f);
	p.velocity_bias  = -(32767.0f / 65535.0f) / (0.499f * 0.5f);
	return p;
}
} // namespace

PICTURE_TEST(MotionFollowsTheCamera) {
	const MR::Params p = Ue4Params();
	const uint32_t   w = 3840, h = 2160;
	struct Case {
		const char* name;
		Camera      cur, prev;
	} cases[] = {
	    {"strafe right 5 cm", {{5, 0, 0}, 0, 0, 1.0, 16.0 / 9.0, 10}, {{0, 0, 0}, 0, 0, 1.0, 16.0 / 9.0, 10}},
	    {"forward 20 cm", {{0, 0, 20}, 0, 0, 1.0, 16.0 / 9.0, 10}, {{0, 0, 0}, 0, 0, 1.0, 16.0 / 9.0, 10}},
	    {"yaw 1 degree", {{0, 0, 0}, 0.0174533, 0, 1.0, 16.0 / 9.0, 10}, {{0, 0, 0}, 0, 0, 1.0, 16.0 / 9.0, 10}},
	    {"yaw and rise", {{3, 4, -2}, -0.03, 0, 1.0, 16.0 / 9.0, 10}, {{0, 0, 0}, 0.01, 0, 1.0, 16.0 / 9.0, 10}},
	    {"roll 2 degrees", {{0, 0, 0}, 0, 0.0349, 1.0, 16.0 / 9.0, 10}, {{0, 0, 0}, 0, 0, 1.0, 16.0 / 9.0, 10}},
	    {"roll, yaw and move", {{-2, 1, 6}, 0.02, -0.01, 1.0, 16.0 / 9.0, 10}, {{1, 0, 0}, -0.01, 0.015, 1.0, 16.0 / 9.0, 10}},
	};
	const uint32_t pixels[][2] = {{0, 0}, {1919, 1079}, {3839, 2159}, {100, 2000}, {3500, 300}};
	const double   depths[]    = {1.0, 0.1, 0.01, 0.0005};
	for (const auto& c: cases) {
		float m[16];
		ClipToPrevClip(c.cur, c.prev, m);
		for (const auto& px: pixels) {
			for (const double d: depths) {
				double e[2];
				Expected(c.cur, c.prev, px[0], px[1], w, h, d, e);
				float o[2];
				MR::Ue4Motion(m, p, px[0], px[1], w, h, static_cast<float>(d), 0.0f, 0.0f, o);
				// (float matrices and a float reprojection: well under a hundredth of a pixel at 4K)
				NEAR(o[0], e[0], 2e-6);
				NEAR(o[1], e[1], 2e-6);
			}
		}
		// The sky (device depth 0): only rotation moves it.
		double e[2];
		Expected(c.cur, c.prev, 1000, 500, w, h, 0.0, e);
		float o[2];
		MR::Ue4Motion(m, p, 1000, 500, w, h, 0.0f, 0.0f, 0.0f, o);
		NEAR(o[0], e[0], 2e-6);
		NEAR(o[1], e[1], 2e-6);
	}
	// No camera motion: zero everywhere.
	{
		const Camera c {{7, 1, 3}, 0.2, 0.1, 1.0, 16.0 / 9.0, 10};
		float        m[16];
		ClipToPrevClip(c, c, m);
		float o[2];
		MR::Ue4Motion(m, p, 1234, 567, w, h, 0.02f, 0.0f, 0.0f, o);
		NEAR(o[0], 0.0, 1e-6);
		NEAR(o[1], 0.0, 1e-6);
	}
	// A strafe to the right moves the scene left on screen: the current UV is left of the previous one (x < 0).
	{
		float m[16];
		ClipToPrevClip(cases[0].cur, cases[0].prev, m);
		float o[2];
		MR::Ue4Motion(m, p, 1920, 1080, w, h, 0.1f, 0.0f, 0.0f, o);
		CHECK(o[0] < 0.0f);
		NEAR(o[1], 0.0, 1e-6);
	}
}

PICTURE_TEST(MotionOfAnObject) {
	const MR::Params p = Ue4Params();
	float            m[16] {}; // (not used: a written velocity wins)
	m[15] = 1.0f;
	float o[2];
	// The encoding's zero (32767 / 65535 in both channels): no motion.
	MR::Ue4Motion(m, p, 10, 10, 3840, 2160, 0.5f, 32767.0f / 65535.0f, 32767.0f / 65535.0f, o);
	NEAR(o[0], 0.0, 1e-5);
	NEAR(o[1], 0.0, 1e-5);
	// Written velocity (NDC, current minus previous, y up) -> UV (y down), halved.
	const double ndc[2] = {0.01, -0.02};
	const float  enc[2] = {static_cast<float>(ndc[0] * 0.499 * 0.5 + 32767.0 / 65535.0), static_cast<float>(ndc[1] * 0.499 * 0.5 + 32767.0 / 65535.0)};
	MR::Ue4Motion(m, p, 10, 10, 3840, 2160, 0.5f, enc[0], enc[1], o);
	NEAR(o[0], ndc[0] * 0.5, 1e-6);
	NEAR(o[1], -ndc[1] * 0.5, 1e-6);
	// x == 0 is "not written": the camera's motion is used even where y holds something.
	float ident[16] {};
	ident[0] = ident[5] = ident[10] = ident[15] = 1.0f;
	MR::Ue4Motion(ident, p, 10, 10, 3840, 2160, 0.5f, 0.0f, 0.9f, o);
	NEAR(o[0], 0.0, 1e-6);
	NEAR(o[1], 0.0, 1e-6);
}
