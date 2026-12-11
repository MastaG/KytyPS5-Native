// The HUD-less display copy's decision (upscaler/hudlessCopy.h): which colour targets frame generation may read as
// "this frame without its UI", and the descriptor it reads them through. Pure data, so it runs everywhere.
//
// The encoding and the descriptor's channel selects are what make the copy usable at all: FSR 3 compares the HUD-less
// frame with the real one and takes the UI from the real frame where they differ, so a copy with another channel
// order, another format or another size than the frame the presenter shows would read as UI everywhere (the
// interpolated image replaced by the real frame) or as nothing (the UI smeared into the scene).
#include "graphics/native_gpu/upscaler/hudlessCopy.h"

#include <cstdio>
#include <cstdlib>

using NativeUpscaler::HudlessDisplay::Descriptor;
using NativeUpscaler::HudlessDisplay::DisplayTarget;
using NativeUpscaler::HudlessDisplay::IsComposite;
using NativeUpscaler::HudlessDisplay::IsTenBit;
using NativeUpscaler::HudlessDisplay::ParseHash;
using NativeUpscaler::HudlessDisplay::Refuse;

namespace {

void Check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "NativeGpuHudlessDisplayTests: failed: %s\n", message);
		std::abort();
	}
}

// The open-world title's composite target on the board: 3840x2160 8_8_8_8 UNORM, standard channels, tile mode 27,
// one sample, no DCC, no view (pass capture 2026-11-27). The HUD-less slot is 3840x2160.
DisplayTarget OpenWorldDisplay(uint32_t w = 3840, uint32_t h = 2160) {
	DisplayTarget t;
	t.base    = 0x1055c20000ull;
	t.width   = w;
	t.height  = h;
	t.tile    = 27;
	t.format  = 10; // ChannelLayout::k8_8_8_8
	t.order   = 0;  // ChannelOrder::kStandard
	t.samples = 1;
	return t;
}

void TestAccept() {
	Check(Refuse(OpenWorldDisplay(), 3840, 2160) == nullptr, "the owner's 4K display is copyable");
	Check(Refuse(OpenWorldDisplay(2560, 1440), 3840, 2160) == nullptr, "a smaller display (another video-out class) is copyable");
}

void TestRefuse() {
	auto why = [](DisplayTarget t) { return Refuse(t, 3840, 2160); };
	Check(why(OpenWorldDisplay(3840, 2160 + 1)) != nullptr, "a display taller than the slot is refused");
	Check(why(OpenWorldDisplay(3840 + 1, 2160)) != nullptr, "a display wider than the slot is refused");
	{
		DisplayTarget t = OpenWorldDisplay();
		t.format        = 9; // 10_10_10_2: TakeComposite's 2_10_10_10 scene or another title's display
		Check(why(t) != nullptr, "another channel layout is refused (the shader packs 8_8_8_8)");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.order         = 1; // ChannelOrder::kAlt: the bytes are not R,G,B,A
		Check(why(t) != nullptr, "a swapped channel order is refused");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.samples       = 4;
		Check(why(t) != nullptr, "a multisampled target is refused");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.dcc           = true;
		Check(why(t) != nullptr, "a DCC target is refused (its descriptor would need the metadata)");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.view          = true;
		Check(why(t) != nullptr, "a view onto another base or mip is refused");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.tile          = 0;
		Check(why(t) != nullptr, "a linear target is refused (the descriptor has no pitch for it)");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.tile          = 32;
		Check(why(t) != nullptr, "a tile mode the descriptor cannot hold (5 bits) is refused");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.base          = 0;
		Check(why(t) != nullptr, "no target is refused");
	}
	{
		DisplayTarget t = OpenWorldDisplay();
		t.height        = 0;
		Check(why(t) != nullptr, "a target with no extent is refused");
	}
}

// The descriptor's fields: a 2-D image of the surface's own size, 8_8_8_8 UNORM, channels X/Y/Z/W = R/G/B/A, the
// display's tile mode, and no DCC words.
void TestDescriptor() {
	uint32_t d[8] {};
	Descriptor(OpenWorldDisplay(), d);
	Check(d[0] == static_cast<uint32_t>(0x1055c20000ull >> 8u), "base low 32 bits at +0");
	Check((d[1] & 0xffffu) == 0x0000u, "base bits 40..47 at +1 low (the display buffer is below 1 TiB)");
	{
		// A target above 1 TiB: the part the CB keeps in its extension register still reaches the descriptor.
		DisplayTarget high = OpenWorldDisplay();
		high.base          = 0x5a1055c20000ull;
		Descriptor(high, d);
		Check(d[0] == 0x1055c200u && (d[1] & 0xffffu) == 0x005au, "base bits 40..47 at +1 low");
		Descriptor(OpenWorldDisplay(), d);
	}
	Check(((d[1] >> 20u) & 0xffu) == 56u, "format 56 (8_8_8_8 UNORM) at +1 bits 20..27");
	Check((d[1] & 0xc0000000u) == 0xc0000000u, "width-1 low 2 bits (3839 = 0xEFF) at +1 bits 30..31");
	Check((d[2] & 0x3fffu) == (3839u >> 2u), "width-1 bits 2..13 at +2");
	Check(((d[2] >> 14u) & 0x3fffu) == 2159u, "height-1 at +2 bits 14..27");
	Check((d[3] & 0xfffu) == 0xfacu, "DST_SEL 4,5,6,7 = R,G,B,A");
	Check(((d[3] >> 20u) & 31u) == 27u, "the display's tile mode at +3 bits 20..24");
	Check(((d[3] >> 28u) & 0xfu) == 9u, "TYPE 9 (a 2-D image) at +3 bits 28..31");
	Check(d[4] == 0 && d[5] == 0 && d[6] == 0 && d[7] == 0, "no DCC / metadata words");
	// The video-out surface stays at the same address in other video-out classes: the size and the tile mode follow it.
	DisplayTarget small = OpenWorldDisplay(1280, 720);
	Descriptor(small, d);
	Check((d[2] & 0x3fffu) == (1279u >> 2u) && ((d[2] >> 14u) & 0x3fffu) == 719u, "a 1280x720 display sizes the descriptor");
}

// The open-world title's HDR10 display on the board (2026-12-11, hudless_skipped after 7012ebb0c0343d64): 3840x2160
// 2_10_10_10, standard order, tile 27, one sample, no DCC. Copyable only when the profile lists HDR composites.
void TestTenBit() {
	DisplayTarget t = OpenWorldDisplay();
	t.format        = 9;
	Check(IsTenBit(t) && !IsTenBit(OpenWorldDisplay()), "2_10_10_10 is ten-bit, 8_8_8_8 is not");
	Check(Refuse(t, 3840, 2160) != nullptr, "a 10-bit display without HDR composites in the profile is refused");
	Check(Refuse(t, 3840, 2160, true) == nullptr, "a 10-bit display with HDR composites is copyable");
	Check(Refuse(OpenWorldDisplay(), 3840, 2160, true) == nullptr, "8_8_8_8 stays copyable with HDR composites listed");
	{
		DisplayTarget other = t;
		other.format        = 8; // 10_10_10_2: another layout, never copied
		Check(Refuse(other, 3840, 2160, true) != nullptr, "10_10_10_2 is refused even with HDR composites");
		DisplayTarget alt = t;
		alt.order         = 1;
		Check(Refuse(alt, 3840, 2160, true) != nullptr, "a 10-bit display in the swapped order is refused");
		DisplayTarget dcc = t;
		dcc.dcc           = true;
		Check(Refuse(dcc, 3840, 2160, true) != nullptr, "a 10-bit display with DCC is refused");
	}
	uint32_t d[8] {};
	Descriptor(t, d);
	Check(((d[1] >> 20u) & 0xffu) == 50u, "format 50 (2_10_10_10 UNORM) for a 10-bit display");
	Check((d[3] & 0xfffu) == 0xfacu, "DST_SEL 4,5,6,7: R from bits 0-9 (standard order)");
	Check(((d[3] >> 20u) & 31u) == 27u, "the display's tile mode");
}

// The open-world title's composites by code hash (CodeHash64, read from guest memory on the board 29.11): ff9ad6962ce37a33 at output
// 2160 (the profile's main one, the upscale), 8331313a188faafa at output 1080 (no upscale; the profile's further one).
// c7603b87d980e3fb is the UI drawn over the display right after the 1080 composite: never a scene composite.
void TestComposite() {
	constexpr uint64_t kMain = 0xff9ad6962ce37a33ull, k1080 = 0x8331313a188faafaull, kUi = 0xc7603b87d980e3fbull;
	const uint64_t     more[] = {k1080};
	Check(IsComposite(kMain, kMain, more, 1), "the main composite (output 2160)");
	Check(IsComposite(k1080, kMain, more, 1), "a further composite (output 1080)");
	Check(!IsComposite(k1080, kMain, nullptr, 0), "a further composite the profile does not list");
	Check(!IsComposite(kUi, kMain, more, 1), "the UI shader is no scene composite");
	Check(!IsComposite(0, kMain, more, 1), "an unreadable shader (hash 0)");
	Check(!IsComposite(k1080, 0, more, 1), "no main composite: the route is off, whatever the further ones");
	// The display at output 1080 in the slots sized for 4K output: copied at its own size (the presenter gets the
	// copy's 1920x1080 and copies it 1:1 into a frame of that size).
	Check(Refuse(OpenWorldDisplay(1920, 1080), 3840, 2160) == nullptr, "a 1920x1080 display in a 3840x2160 slot");
}

// The profile's composite_shader_hashes entries: a mistyped one is dropped, never read as another hash.
void TestParseHash() {
	uint64_t v = 0;
	Check(ParseHash("8331313a188faafa", &v) && v == 0x8331313a188faafaull, "16 hex digits");
	Check(ParseHash("0x8331313a188faafa", &v) && v == 0x8331313a188faafaull, "with 0x in front");
	Check(ParseHash("7cc7d702", &v) && v == 0x7cc7d702ull, "fewer digits");
	Check(ParseHash("FF9AD6962CE37A33", &v) && v == 0xff9ad6962ce37a33ull, "upper case");
	v = 1;
	Check(!ParseHash("18331313a188faafa", &v) && v == 1, "17 digits (would overflow) dropped, the value untouched");
	Check(!ParseHash("8331313a188faafz", &v), "a non-hex digit");
	Check(!ParseHash("8331313a188faafa ", &v), "something after the digits");
	Check(!ParseHash("", &v) && !ParseHash("0x", &v) && !ParseHash(nullptr, &v), "no digits");
	Check(!ParseHash("0", &v) && !ParseHash("0x0000", &v), "zero (no shader)");
}

} // namespace

int main() {
	TestAccept();
	TestRefuse();
	TestDescriptor();
	TestTenBit();
	TestComposite();
	TestParseHash();
	std::fprintf(stderr, "NativeGpuHudlessDisplayTests: all passed\n");
	return 0;
}
