vec3 LinearToSrgb(vec3 linear) {
	linear = clamp(linear, 0.0, 1.0);
	return mix(linear * 12.92, 1.055 * pow(linear, vec3(1.0 / 2.4)) - 0.055,
	           greaterThan(linear, vec3(0.0031308)));
}

// How brightness gives way, 1 being the screen's white. Each is the same as before up to its knee, goes on in the same direction there, and never falls.
const uint TONE_NATURAL = 1u, TONE_HIGHLIGHTS = 2u, TONE_CONTRAST = 3u; // KytyLink::ToneMapping; any other one is Natural

// Extended Reinhard above the knee: `most` becomes 1.
float ToneShoulder(float x, float knee, float most) {
	float span = 1.0 - knee;
	if (x <= knee) {
		return x;
	}
	float over = (x - knee) / span, white = (most - knee) / span;
	return knee + span * over * (1.0 + over / (white * white)) / (1.0 + over);
}
float TonePq(float nits) {
	float powered = pow(clamp(nits / 10000.0, 0.0, 1.0), 2610.0 / 16384.0);
	return pow((3424.0 / 4096.0 + (2413.0 / 128.0) * powered) / (1.0 + (2392.0 / 128.0) * powered), 2523.0 / 32.0);
}
float ToneNits(float pq) {
	float powered = pow(clamp(pq, 0.0, 1.0), 32.0 / 2523.0);
	return 10000.0 * pow(max(powered - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - (2392.0 / 128.0) * powered), 16384.0 / 2610.0);
}
// ITU-R BT.2390's curve from a screen of 4000 nits, the brightest that films and games are made on, to one of `white_nits`: with white at 203 it begins at 40.
float ToneHighlights(float x, float white_nits) {
	float top  = TonePq(4000.0);
	float most = TonePq(white_nits) / top, knee = 1.5 * most - 0.5, e = min(TonePq(x * white_nits) / top, 1.0);
	if (e <= knee) {
		return x;
	}
	float t = (e - knee) / (1.0 - knee), t2 = t * t, t3 = t2 * t;
	return ToneNits(((2.0 * t3 - 3.0 * t2 + 1.0) * knee + (t3 - 2.0 * t2 + t) * (1.0 - knee) + (-2.0 * t3 + 3.0 * t2) * most) * top) / white_nits;
}
// A tenth more contrast around middle grey, which stays where it is, and the knee at 0.9.
float ToneContrast(float x, float white_nits) {
	const float MIDDLE = 0.18, POWER = 1.1;
	return ToneShoulder(MIDDLE * pow(x / MIDDLE, POWER), 0.9, MIDDLE * pow(10000.0 / white_nits / MIDDLE, POWER));
}

// Converts SMPTE ST 2084 PQ (or linear nits) Rec.2020 to Rec.709 for an SDR screen. SDR white is `sdr_white` nits: 203, HDR's
// reference white (ITU-R BT.2408), on the TV, and the levels are for gamma 2.2, as such screens show them: with sRGB's curve, which is straight near
// black, they show shadows much too dark (a level of 13 became 5). Above 0.75 of white an extended Reinhard curve rolls
// luminance off, so that 10,000 nits reaches 1.0. That is TONE_NATURAL; the other two are for an app of KytyLink's whose player wants them.
// `former`: as it was before, white at 250 nits and sRGB's curve (KYTY_HDR_TO_SDR=former).
vec3 Hdr10ToSdr(vec3 rgb, bool source_linear, bool former, float sdr_white, uint tone) {
	vec3 nits = clamp(rgb, 0.0, 10000.0);
	if (!source_linear) {
		rgb = clamp(rgb, 0.0, 1.0);
		vec3 powered = pow(rgb, vec3(32.0 / 2523.0));
		nits = 10000.0 * pow(max(powered - 3424.0 / 4096.0, 0.0) /
		                         (2413.0 / 128.0 - (2392.0 / 128.0) * powered),
		                     vec3(16384.0 / 2610.0));
	}
	const mat3 to_rec709 =
	    mat3(1.660491, -0.124550, -0.018151,
	         -0.587641, 1.132900, -0.100579,
	         -0.072850, -0.008349, 1.118730);
	float white_nits = former ? 250.0 : sdr_white;
	vec3 linear = max(to_rec709 * nits / white_nits, 0.0);
	float luma = dot(linear, vec3(0.2126, 0.7152, 0.0722));
	if (tone == TONE_HIGHLIGHTS || tone == TONE_CONTRAST) {
		// By the strongest of the three: so none is cut off, and a bright colour stays the one it is. By luminance it would become another one, or white.
		float strongest = max(max(linear.r, linear.g), max(linear.b, 1e-6));
		linear *= (tone == TONE_HIGHLIGHTS ? ToneHighlights(strongest, white_nits) : ToneContrast(strongest, white_nits)) / strongest;
	} else if (luma > 0.75) {
		linear *= ToneShoulder(luma, 0.75, 10000.0 / white_nits) / luma;
	}
	return former ? LinearToSrgb(linear) : pow(clamp(linear, 0.0, 1.0), vec3(1.0 / 2.2));
}
