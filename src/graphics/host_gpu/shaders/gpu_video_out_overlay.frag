#version 450
#extension GL_GOOGLE_include_directive : require

#if defined(PRESENT_PASS) || defined(LINK_PASS) // (compute shaders: presentation/window/presentPass.h, presentation/link/pictureCompute.h)
#define COMPUTE_PASS
layout(local_size_x = 8, local_size_y = 8) in;
vec4 color;
vec2 uv;
#else
layout(location = 0) out vec4 color;
#endif

vec3 LinearToPq(vec3 normalized) {
	vec3 powered = pow(clamp(normalized, 0.0, 1.0), vec3(2610.0 / 16384.0));
	return pow((3424.0 / 4096.0 + (2413.0 / 128.0) * powered) /
	               (1.0 + (2392.0 / 128.0) * powered), vec3(2523.0 / 32.0));
}

vec3 SdrToHdr10(vec3 rgb, bool source_linear) {
	rgb = clamp(rgb, 0.0, 1.0);
	vec3 linear = source_linear ? rgb :
	    mix(rgb / 12.92, pow((rgb + 0.055) / 1.055, vec3(2.4)),
	        greaterThan(rgb, vec3(0.04045)));
	// Convert primaries and scale 250-nit reference white relative to 10,000 nits.
	const mat3 to_rec2020 = (250.0 / 10000.0) *
	    mat3(0.627404, 0.069097, 0.016391,
	         0.329283, 0.919540, 0.088013,
	         0.043313, 0.011362, 0.895595);
	return LinearToPq(to_rec2020 * linear);
}

#ifdef IMGUI_HDR
layout(set = 0, binding = 0) uniform texture2D image;
layout(set = 1, binding = 0) uniform sampler image_sampler;
layout(location = 0) in struct { vec4 Color; vec2 UV; } In;

void main() {
	vec4 sampled = In.Color * texture(sampler2D(image, image_sampler), In.UV);
	// A test pattern of the Adjust HDR page (gameMenu.cpp, V2HdrRaw): texture coordinates far outside the atlas mark a
	// grey at an exact 10-bit PQ code, red carrying its upper 8 bits and green its lower 2. No colour conversion.
	if (In.UV.x > 4.0) {
		float code = floor(In.Color.r * 255.0 + 0.5) * 4.0 + floor(In.Color.g * 255.0 + 0.5);
		color = vec4(vec3(code / 1023.0), 1.0);
		return;
	}
	color = vec4(SdrToHdr10(sampled.rgb, false), sampled.a);
}
#else
#include "gpu_video_out_hdr10_to_sdr.inc"

#ifdef PRESENT_PASS
layout(binding = 2) uniform sampler2D panel; // laid over it: premultiplied, in the target's encoding
#endif
#ifdef COMPUTE_PASS
layout(binding = 1) uniform writeonly image2D target;
#elif defined(LINK_PICTURE)
vec2 uv;
#else
layout(location = 0) in vec2 uv;
#endif
layout(binding = 0) uniform sampler2D source;
layout(push_constant) uniform AlphaControl {
	uint flags; // bit 0: premultiplied, 1: HDR target, 2: PQ source, 3: linear source, 4: opaque, 5: the former HDR to SDR
#ifdef LINK_PICTURE
	uint  taps_x, taps_y; // so many places of the source for a pixel of the target
	float step_x, step_y; // one pixel of the target, in the source's coordinates
	float sdr_white;      // for SDR made of PQ: gpu_video_out_hdr10_to_sdr.inc
	uint  tone;
#endif
#ifdef LINK_PASS
	int width, height; // the picture's, in the target's upper left corner
#endif
#ifdef PRESENT_PASS
	int left, top, width, height; // where the picture lies in the target
	int panel_left, panel_top, panel_width, panel_height; // and the panel; no width: there is none
#endif
};
#ifndef LINK_PICTURE
const float sdr_white = 203.0;
const uint  tone      = TONE_NATURAL;
#endif

#ifdef LINK_PICTURE
vec3 PqToLight(vec3 pq) { // LinearToPq the other way: 1 is 10,000 nits
	vec3 powered = pow(clamp(pq, 0.0, 1.0), vec3(32.0 / 2523.0));
	return pow(max(powered - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - (2392.0 / 128.0) * powered), vec3(16384.0 / 2610.0));
}

// A PQ picture made smaller and PQ again: the mean of the light, each place of the source by how much of it lies in the pixel. The mean of the numbers would be too
// dark wherever something shines: of lines of 1000 nits, one pixel in eight, it leaves an eighth of the light. No more than ten places each way.
vec4 SmallerInLight() {
	vec2  size = vec2(textureSize(source, 0));
	vec2  from = clamp((uv - 0.5 * vec2(step_x, step_y)) * size, vec2(0.0), size), to = clamp((uv + 0.5 * vec2(step_x, step_y)) * size, vec2(0.0), size);
	ivec2 first = ivec2(floor(from + 0.001)), end = min(ivec2(ceil(to - 0.001)), first + 10);
	vec4  sum   = vec4(0.0);
	float all   = 0.0;
	for (int y = first.y; y < end.y; y++) {
		for (int x = first.x; x < end.x; x++) {
			vec2  inside = min(to, vec2(x, y) + 1.0) - max(from, vec2(x, y));
			float share  = inside.x * inside.y;
			vec4  one    = texelFetch(source, ivec2(x, y), 0);
			sum += share * vec4(PqToLight(one.rgb), one.a);
			all += share;
		}
	}
	return vec4(LinearToPq(sum.rgb / all), sum.a / all);
}
#endif

// The source at this pixel. The picture for an app can be much smaller than the title's: then it is the mean of all that falls on the pixel.
vec4 Sampled() {
#ifdef LINK_PICTURE
	if ((flags & 14u) == 6u && (taps_x > 1u || taps_y > 1u)) { // PQ that stays PQ (linear values are light already)
		return SmallerInLight();
	}
	vec4 sum = vec4(0.0);
	for (uint y = 0u; y < taps_y; y++) {
		for (uint x = 0u; x < taps_x; x++) {
			sum += texture(source, uv + ((vec2(x, y) + 0.5) / vec2(taps_x, taps_y) - 0.5) * vec2(step_x, step_y));
		}
	}
	return sum / float(taps_x * taps_y);
#else
	return texture(source, uv);
#endif
}

#ifdef COMPUTE_PASS
void Colour() {
#else
void main() {
#endif
#if defined(LINK_PICTURE) && !defined(COMPUTE_PASS)
	uv = gl_FragCoord.xy * vec2(step_x, step_y); // the picture lies in the upper left corner. Reckoned as in the compute pass: what the rasteriser gives is a ten-thousandth of a pixel beside it
#endif
	const uint HDR_TARGET = 2u;
	const uint PQ_SOURCE = 4u;
	vec4 sampled = Sampled();
	if ((flags & 16u) != 0u) {
		sampled.a = 1.0;
	}
	bool premultiplied = (flags & 1u) != 0u;
	bool source_linear = (flags & 8u) != 0u;
	uint conversion = flags & (HDR_TARGET | PQ_SOURCE);
	bool convert = conversion == HDR_TARGET || conversion == PQ_SOURCE || source_linear;
	if (convert && premultiplied) {
		sampled.rgb = sampled.a > 0.0 ? sampled.rgb / sampled.a : vec3(0.0);
	}
	if (conversion == HDR_TARGET) {
		sampled.rgb = SdrToHdr10(sampled.rgb, source_linear);
	} else if (conversion == PQ_SOURCE) {
		sampled.rgb = Hdr10ToSdr(sampled.rgb, source_linear, (flags & 32u) != 0u, sdr_white, tone);
	} else if (source_linear) {
		sampled.rgb = conversion == 0u ? LinearToSrgb(sampled.rgb)
		                               : LinearToPq(sampled.rgb * (1.0 / 10000.0));
	}
	if (!premultiplied || convert) {
		sampled.rgb *= sampled.a;
	}
	color = sampled;
}

#ifdef PRESENT_PASS
void main() {
	const ivec2 at = ivec2(gl_GlobalInvocationID.xy), in_picture = at - ivec2(left, top);
	if (any(greaterThanEqual(at, imageSize(target)))) {
		return;
	}
	color = vec4(0.0);
	if (all(greaterThanEqual(in_picture, ivec2(0))) && all(lessThan(in_picture, ivec2(width, height)))) {
		uv = (vec2(in_picture) + 0.5) / vec2(width, height);
		Colour();
	}
	const ivec2 in_panel = at - ivec2(panel_left, panel_top);
	if (all(greaterThanEqual(in_panel, ivec2(0))) && all(lessThan(in_panel, ivec2(panel_width, panel_height)))) {
		const vec4 over = texelFetch(panel, in_panel, 0);
		color = over + color * (1.0 - over.a);
	}
	imageStore(target, at, color);
}
#endif
#ifdef LINK_PASS
void main() {
	const ivec2 at = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(at, imageSize(target)))) {
		return;
	}
	color = vec4(0.0, 0.0, 0.0, 1.0);
	if (all(lessThan(at, ivec2(width, height)))) {
		uv = (vec2(at) + 0.5) * vec2(step_x, step_y);
		Colour();
	}
	imageStore(target, at, color);
}
#endif
#endif
