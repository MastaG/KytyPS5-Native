#include "loader/renderModeTable.h"

#include "loader/renderResolution.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

// Demon's Souls 01.007.000 (PPSA01341, eboot sha256 d499226c...), the user's executable, analysed statically (notes
// des-render-control.md, 2026-12-11). RVAs from the executable's base:
// - The display object turns a mode (r_Wants4K from the render-config files: Performance and LowEnergy 3 WantsHigh,
//   Cinematic and the character creator 4 WantsSuperHigh) into {render size, output size}. Three places build it:
//   the setter 0x90a600 and the init at 0x90b197 load render / output as 8-byte constants through a jump table each
//   (0x250eb08 setter, 0x250eb1c init), and the getter 0x90ab90 reads four parallel u32[5] arrays (render W 0x250eb48,
//   render H 0x250eb5c, output W 0x250eb70, output H 0x250eb84). The render targets are allocated at the render size
//   when the mode changes (every boot switches 2 -> 3). No dynamic resolution.
// - Mode 3's render constant 0x24f9550 {2560, 1440} is used only by mode 3 (its output is 0x24f4830 {3840, 2160}).
// Set A (Performance, Scale or Fixed): that constant and the getter's row 3 (index 2).
// Set B (Fixed, every mode): the two jump-table entries of mode 4 point at mode 3's case (so mode 4 renders the
// constant above and keeps its 4K output) and the getter's row 4 (index 3) gets the same size. Mode 4 keeps its number
// (its 30 fps config and 4K video-out buffers stay). Scale in the Cinematic mode is not possible data-only (mode 4's
// render constant is every 4K mode's output): Scale applies to the Performance mode only.
// No relocation covers these bytes. Not covered: the game itself only uses TAA ratios 1.0 and 1.5; other ratios were
// not run on the box.
//
// Gran Turismo 7 01.710.000 (PPSA01317, the clean eboot and the box's patched one alike at these bytes), analysed
// statically (notes gt7-render-control.md, 2026-12-11):
// - 0x107d8e0 sets the render size to n x 1920x1080 (`imul eax, r14d, 1920` at 0x107d96c, `imul ecx, r14d, 1080` at
//   0x107d973), n = 2 at any output up to 2160 lines: 3840x2160 on Kyty. 0xb18450 builds the render targets from it
//   (checkerboard halves the width: 1920x2160 shaded per frame). A render height above 2160 takes the game's 8K path
//   (everything halved), so nothing above 2160. No dynamic resolution; photo mode and Scapes size their own targets.
// - Kyty writes W/2 and H/2 into the two immediates (W = H x 16/9 to a multiple of 16, H a multiple of 8).
// Not covered: whether the 4K output composite stretches a smaller scene to the full screen (the decisive unknown: one
// run); whether races use checkerboard.
//
// Both: written once, before the game runs, as the startup render presets are (runtimeLinker.cpp).
namespace Loader::RenderModeTable {
namespace {
namespace RR = RenderResolution;

// Demon's Souls
constexpr uint64_t kMode3Render = 0x24f9550; // u32 W, u32 H: {2560, 1440}
constexpr uint64_t kRowW3       = 0x250eb50; // getter render W, index 2 (mode 3)
constexpr uint64_t kRowH3       = 0x250eb64; // getter render H, index 2
constexpr uint64_t kRowW4       = 0x250eb54; // getter render W, index 3 (mode 4)
constexpr uint64_t kRowH4       = 0x250eb68; // getter render H, index 3
constexpr uint64_t kJumpSet4    = 0x250eb14; // setter jump table, mode 4's entry
constexpr uint64_t kJumpInit4   = 0x250eb28; // init jump table, mode 4's entry
constexpr uint8_t  kJumpSet4Off[]  = {0x65, 0xbb, 0x3f, 0xfe};
constexpr uint8_t  kJumpSet4On[]   = {0x6f, 0xbb, 0x3f, 0xfe}; // -> mode 3's case
constexpr uint8_t  kJumpInit4Off[] = {0xb6, 0xc6, 0x3f, 0xfe};
constexpr uint8_t  kJumpInit4On[]  = {0xc0, 0xc6, 0x3f, 0xfe};
constexpr uint64_t kArrays          = 0x250eb48; // the four getter arrays (render W, render H, output W, output H)
constexpr uint32_t kArraysOff[4][5] = {{1600, 1920, 2560, 3840, 2688},
                                       {900, 1080, 1440, 2160, 1512},
                                       {1920, 1920, 3840, 3840, 3840},
                                       {1080, 1080, 2160, 2160, 2160}};
// GT7
constexpr uint64_t kGt7Size      = 0x107d96c; // imul eax, r14d, imm32 (1920); imul ecx, r14d, imm32 (1080)
constexpr uint8_t  kGt7SizeOff[] = {0x41, 0x69, 0xc6, 0x80, 0x07, 0x00, 0x00, 0x41, 0x69, 0xce, 0x38, 0x04, 0x00, 0x00};

std::mutex g_mutex;
Info       g_info;

std::string TitleOfMenu() {
	const char* m = std::getenv("KYTY_MENU_SETTINGS"); // <config>/menu/<title id>, set by the run script
	if (m == nullptr) return "";
	const char* s = std::strrchr(m, '/');
	return s != nullptr ? s + 1 : m;
}

bool DesMatches(uint64_t base, uint64_t size) {
	if (kJumpInit4 + 4 > size || kArrays + 4 * 20 > size || kMode3Render + 8 > size) return false;
	const auto* b = reinterpret_cast<const uint8_t*>(base);
	if (std::memcmp(b + kJumpSet4, kJumpSet4Off, 4) != 0 || std::memcmp(b + kJumpInit4, kJumpInit4Off, 4) != 0) return false;
	uint32_t a[4][5] {};
	std::memcpy(a, b + kArrays, sizeof(a));
	if (std::memcmp(a, kArraysOff, sizeof(a)) != 0) return false;
	uint32_t c[2] {};
	std::memcpy(c, b + kMode3Render, 8);
	return c[0] == 2560 && c[1] == 1440;
}

bool Gt7Matches(uint64_t base, uint64_t size) {
	return kGt7Size + sizeof(kGt7SizeOff) <= size && std::memcmp(reinterpret_cast<const void*>(base + kGt7Size), kGt7SizeOff, sizeof(kGt7SizeOff)) == 0;
}

void Put32(uint64_t base, uint64_t rva, uint32_t v) {
	std::memcpy(reinterpret_cast<void*>(base + rva), &v, 4);
}
} // namespace

void Setup(uint64_t base, uint64_t size) {
	const char* off = std::getenv("KYTY_RENDER_MODE_TABLE");
	if (base == 0 || (off != nullptr && std::strcmp(off, "0") == 0)) return;
	const std::string title = TitleOfMenu();
	Game              game  = DesMatches(base, size) ? Game::DemonsSouls : Gt7Matches(base, size) ? Game::Gt7 : Game::None;
	if (game == Game::None) {
		if (title == "PPSA01341" || title == "PPSA01317") {
			std::scoped_lock lock(g_mutex);
			g_info.status = -1;
			g_info.game   = title == "PPSA01341" ? Game::DemonsSouls : Game::Gt7;
			::printf("render mode table: this executable is not %s as analysed (its render size code or data differ): the Render "
			         "resolution rows are not available for this version\n",
			         title == "PPSA01341" ? "Demon's Souls 01.007.000" : "Gran Turismo 7 01.710.000");
			std::fflush(stdout);
		}
		return;
	}
	const bool       des  = game == Game::DemonsSouls;
	const char*      name = des ? "Demon's Souls 01.007.000" : "Gran Turismo 7 01.710.000";
	const char*      rr   = std::getenv("KYTY_RENDER_RESOLUTION");
	const RR::Choice c    = RR::Parse(rr);
	std::scoped_lock lock(g_mutex);
	g_info.status    = 1;
	g_info.game      = game;
	g_info.base_h    = des ? RR::kModeTableHeight : 2160;
	g_info.max_h     = 2160;
	g_info.max_scale = des ? 150 : 100;
	g_info.kind      = static_cast<int>(c.kind);
	g_info.value     = c.value;
	int h            = RR::ModeTableHeight(c, g_info.base_h);
	if (h > g_info.max_h || (c.kind == RR::Kind::Scale && c.value > g_info.max_scale)) h = 0; // (GT7: above 2160 is its 8K path)
	const bool own = h == 0 || (h == g_info.base_h && (!des || c.kind != RR::Kind::Fixed));
	if (own) {
		::printf("render mode table: %s, KYTY_RENDER_RESOLUTION=%s: the game's own sizes\n", name, rr != nullptr ? rr : "");
		std::fflush(stdout);
		return;
	}
	if (des) {
		const auto w = static_cast<uint32_t>(RR::ModeTableWidth(h));
		Put32(base, kMode3Render, w);
		Put32(base, kMode3Render + 4, static_cast<uint32_t>(h));
		Put32(base, kRowW3, w);
		Put32(base, kRowH3, static_cast<uint32_t>(h));
		const bool every = c.kind == RR::Kind::Fixed;
		if (every) {
			std::memcpy(reinterpret_cast<void*>(base + kJumpSet4), kJumpSet4On, 4);
			std::memcpy(reinterpret_cast<void*>(base + kJumpInit4), kJumpInit4On, 4);
			Put32(base, kRowW4, w);
			Put32(base, kRowH4, static_cast<uint32_t>(h));
		}
		g_info.width      = static_cast<int>(w);
		g_info.every_mode = every;
		::printf("render mode table: %s, KYTY_RENDER_RESOLUTION=%s: render %ux%d in the Performance mode%s (output 3840x2160 kept)\n",
		         name, rr, w, h, every ? " and the Cinematic mode" : " (Cinematic keeps 3840x2160)");
	} else {
		const auto w = static_cast<uint32_t>(RR::Gt7Width(h));
		Put32(base, kGt7Size + 3, w / 2);  // (n = 2 at Kyty's 4K output)
		Put32(base, kGt7Size + 10, static_cast<uint32_t>(h) / 2);
		g_info.width = static_cast<int>(w);
		::printf("render mode table: %s, KYTY_RENDER_RESOLUTION=%s: render %ux%d (checkerboard %ux%d a frame; output 3840x2160 kept)\n",
		         name, rr, w, h, w / 2, h);
	}
	g_info.height = h;
	std::fflush(stdout);
}

Info State() {
	std::scoped_lock lock(g_mutex);
	return g_info;
}

void Request(int /*kind*/, int /*value*/) {
	// The next start reads the menu file; this start's sizes are fixed.
}

} // namespace Loader::RenderModeTable
