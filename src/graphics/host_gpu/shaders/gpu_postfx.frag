#version 450
// Kyty post-processing (KYTY_POSTFX_*, graphics/presentation/postFx.h): the final frame on its way to the swapchain,
// one full-screen triangle (gpu_blit_fs_triangle.vert) over the game's rectangle. In order: debanding (in a pass of
// its own, into a 16-bit copy, when sharpening is on too: sharpening would bring the bands back), sharpening (AMD
// FidelityFX CAS, MIT licence, Copyright (c) 2020 Advanced Micro Devices, Inc.: the non-scaling form vkBasalt also
// uses), colour adjust, a 3D LUT (.cube), dithering. A neutral value leaves its stage out (flags).
// The source holds encoded values: sRGB gamma (SDR) or PQ (HDR10, BT.2020). Sharpening, debanding, contrast, gamma and
// the LUT work on the encoded values (both encodings are close to perceptual); saturation, vibrance and brightness on
// linear light.

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D src; // the frame, or its debanded copy: linear filter, clamp
layout(set = 0, binding = 1) uniform sampler3D lut; // N^3, linear filter, clamp (1^3 when there is none)

layout(push_constant) uniform Params {
	vec4  lut_min;    // xyz .cube DOMAIN_MIN, w N
	vec4  lut_max;    // xyz .cube DOMAIN_MAX, w strength 0..1
	uint  flags;      // 1 CAS, 2 colour, 4 LUT, 8 dither, 16 HDR (PQ source), 32 deband
	float cas;        // 0..1
	float saturation; // 1 neutral
	float vibrance;   // 0 neutral, -1..1
	float contrast;   // 1 neutral
	float gamma;      // 1 neutral
	float brightness; // 1 neutral: a gain on linear light
	float dither;     // one output step: 1/255 or 1/1023
	float deband_threshold;
	float deband_range; // source pixels
	uint  frame;        // noise seed
} p;

const uint kCas = 1u, kColour = 2u, kLut = 4u, kDither = 8u, kHdr = 16u, kDeband = 32u;

float hash12(vec2 v, uint s) {
	uvec2 q = uvec2(ivec2(v)) * uvec2(1597334673u, 3812015801u) + uvec2(s * 2654435761u);
	uint  n = (q.x ^ q.y) * 1597334673u;
	n ^= n >> 16;
	n *= 2246822519u;
	n ^= n >> 13;
	return float(n) * (1.0 / 4294967296.0);
}

const float kM1 = 0.1593017578125, kM2 = 78.84375, kC1 = 0.8359375, kC2 = 18.8515625, kC3 = 18.6875;
vec3 PqToLinear(vec3 e) {
	vec3 q = pow(clamp(e, 0.0, 1.0), vec3(1.0 / kM2));
	return pow(max(q - kC1, 0.0) / (kC2 - kC3 * q), vec3(1.0 / kM1));
}
vec3 LinearToPq(vec3 y) {
	vec3 q = pow(clamp(y, 0.0, 1.0), vec3(kM1));
	return pow((kC1 + kC2 * q) / (1.0 + kC3 * q), vec3(kM2));
}
vec3 SrgbToLinear(vec3 c) {
	c = clamp(c, 0.0, 1.0);
	return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c));
}
vec3 LinearToSrgb(vec3 c) {
	c = clamp(c, 0.0, 1.0);
	return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c));
}

// Four samples on a random circle around the pixel: their mean replaces the pixel when every one is within the
// threshold of it (a smooth gradient, where bands show), else the pixel stays (an edge or texture).
vec3 Deband(vec2 texel, vec3 e) {
	vec3  sum       = vec3(0.0);
	bool  flat_area = true;
	float a         = hash12(gl_FragCoord.xy, p.frame) * 6.2831853;
	float r         = p.deband_range * (0.5 + 0.5 * hash12(gl_FragCoord.yx, p.frame + 7u));
	for (int i = 0; i < 4; i++) {
		float ang = a + float(i) * 1.5707963;
		vec3  s   = texture(src, uv + vec2(cos(ang), sin(ang)) * r * texel).rgb;
		flat_area = flat_area && all(lessThan(abs(s - e), vec3(p.deband_threshold)));
		sum += s;
	}
	return flat_area ? sum * 0.25 : e;
}

void main() {
	vec2 texel = 1.0 / vec2(textureSize(src, 0));
	vec3 e     = texture(src, uv).rgb;
	bool hdr   = (p.flags & kHdr) != 0u;

	if ((p.flags & kDeband) != 0u) {
		e = Deband(texel, e);
	}
	if ((p.flags & kCas) != 0u) {
		// a b c
		// d e f
		// g h i
		vec3 a   = texture(src, uv + vec2(-1.0, -1.0) * texel).rgb;
		vec3 b   = texture(src, uv + vec2(0.0, -1.0) * texel).rgb;
		vec3 c   = texture(src, uv + vec2(1.0, -1.0) * texel).rgb;
		vec3 d   = texture(src, uv + vec2(-1.0, 0.0) * texel).rgb;
		vec3 f   = texture(src, uv + vec2(1.0, 0.0) * texel).rgb;
		vec3 g   = texture(src, uv + vec2(-1.0, 1.0) * texel).rgb;
		vec3 h   = texture(src, uv + vec2(0.0, 1.0) * texel).rgb;
		vec3 i   = texture(src, uv + vec2(1.0, 1.0) * texel).rgb;
		vec3 mn  = min(min(min(d, e), min(f, b)), h);
		vec3 mn2 = min(min(min(mn, a), min(c, g)), i);
		mn += mn2;
		vec3 mx  = max(max(max(d, e), max(f, b)), h);
		vec3 mx2 = max(max(max(mx, a), max(c, g)), i);
		mx += mx2;
		vec3  amp  = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, 1e-5), 0.0, 1.0));
		float peak = -1.0 / mix(8.0, 5.0, clamp(p.cas, 0.0, 1.0));
		vec3  w    = amp * peak;
		e          = clamp((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w), 0.0, 1.0);
	}
	if ((p.flags & kColour) != 0u) {
		// BT.2020 luma for HDR10, BT.709 for SDR.
		vec3  lin  = hdr ? PqToLinear(e) : SrgbToLinear(e);
		vec3  wl   = hdr ? vec3(0.2627, 0.6780, 0.0593) : vec3(0.2126, 0.7152, 0.0722);
		float luma = dot(lin, wl);
		lin        = mix(vec3(luma), lin, p.saturation);
		float mxc = max(max(lin.r, lin.g), lin.b), mnc = min(min(lin.r, lin.g), lin.b);
		float sat = mxc > 0.0 ? (mxc - mnc) / mxc : 0.0;
		lin       = mix(vec3(luma), lin, 1.0 + p.vibrance * (1.0 - sat)); // dull colours more than vivid ones
		lin       = max(lin, 0.0) * p.brightness;
		e         = hdr ? LinearToPq(lin) : LinearToSrgb(lin);
		e         = clamp((e - 0.5) * p.contrast + 0.5, 0.0, 1.0);
		e         = pow(e, vec3(1.0 / p.gamma));
	}
	if ((p.flags & kLut) != 0u) {
		float n  = p.lut_min.w;
		vec3  t  = clamp((e - p.lut_min.xyz) / max(p.lut_max.xyz - p.lut_min.xyz, vec3(1e-6)), 0.0, 1.0);
		vec3  lc = t * ((n - 1.0) / n) + 0.5 / n;
		e        = mix(e, texture(lut, lc).rgb, p.lut_max.w);
	}
	if ((p.flags & kDither) != 0u) {
		// Triangular noise of one output step: hides the steps the stages above leave.
		float n = hash12(gl_FragCoord.xy, p.frame + 13u) + hash12(gl_FragCoord.xy + 17.0, p.frame + 29u) - 1.0;
		e += n * p.dither;
	}
	out_color = vec4(clamp(e, 0.0, 1.0), 1.0);
}
