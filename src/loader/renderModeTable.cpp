#include "loader/renderModeTable.h"

#include "loader/pssrUnlock.h"
#include "loader/renderResolution.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <utility>
#include <vector>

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
// render constant is every 4K mode's output). Set C (Scale below 100, KYTY_RENDER_SCALE_CINEMATIC=1; 2026-12-14):
// mode 4's two jump-table entries point at two stubs Kyty writes into the unused tail of the code segment (segment 0
// ends at 0x1e7848c, segment 1 starts at 0x1e7c000; the program is mapped read-write-execute as one block and nothing
// refers to that tail). Each stub does what mode 3's case does with its own constant: output (xmm1) from 0x24f4830
// {3840, 2160}, render (xmm0) from an 8-byte slot after the stubs that holds the scaled Cinematic size, then jumps
// to the code after the cases (setter 0x90a6ab, init 0x90b210). Mode 4 originally loads 0x24f4830 into xmm0 and copies
// it to xmm1 (0x90a66d, 0x90b1d2). The getter's row 4 gets the scaled size too. Without the switch: as before.
// No relocation covers these bytes. Not covered: the game itself only uses TAA ratios 1.0 and 1.5; other ratios were
// not run on the box.
//
// Gran Turismo 7 01.710.000 (PPSA01317, the clean eboot and the box's patched one alike at these bytes), analysed
// statically (notes gt7-render-control.md, 2026-12-11):
// - 0x107d8e0 sets the render size to n x 1920x1080 (`imul eax, r14d, 1920` at 0x107d96c, `imul ecx, r14d, 1080` at
//   0x107d973), n = 2 at any output up to 2160 lines: 3840x2160 on Kyty. 0xb18450 builds the render targets from it
//   (checkerboard halves the width: 1920x2160 shaded per frame). A render height above 2160 takes the game's 8K path
//   (everything halved), so nothing above 2160. Photo mode and Scapes size their own targets.
// - Correction (2026-12-14, gdb on the box): the frame does resize targets. 0x25af70 copies the G-buffer targets every
//   frame and sizes the copies from a template's region (3840x2160) times a scale (1.0); with only the immediates
//   above patched, the copies describe the smaller allocation as 3840x2160 and the GPU hangs. kGt7Frame below fixes it.
// - Kyty writes W/2 and H/2 into the two immediates (W = H x 16/9 to a multiple of 16, H a multiple of 8).
// Not covered: whether the 4K output composite stretches a smaller scene to the full screen (the decisive unknown: one
// run); whether races use checkerboard.
//
// Both: written before the game runs, as the startup render presets are (runtimeLinker.cpp).
//
// PPSA01341 in play (static analysis 2026-12-27, two readers; journal 2026-12-27-saros-pssr-live-settings.md): 0x9fe5b0, once a frame on the game's main thread, asks
// for the output status (0x90acab), chooses the mode (0x9fe693) and calls the setter (0x9fe6b2). The setter leaves early only when the mode word of the display
// object is the wanted one already (0x90a61b); else it blanks the screen, waits for the flips, loads the sizes through the jump table and builds every render target
// again, in two arenas that hold 3840x2160. A counter beside the mode word then goes up, by which the views build theirs. So the sizes are written inside the output
// status call, and the mode word gets the other 4K mode's number: the setter puts the right one back. 3 and 4, for what reads the word tells
// no more by it than the 4K modes from the others; but the getter (0x90ab90) takes its row by it. A view that another thread makes in that moment has the other mode's
// size, and the count from before: it is built again when it is next drawn (0x9fe728).
// It is the game's own change of its graphics mode. It does not wait for compute work of the last frame there either.
//
// PPSA01317 in play (static analysis 2026-12-27, two readers, and a run: 16 changes in a race by hand, each within a frame): the render thread builds the targets again at the
// start of its next frame when the byte kGt7Dirty is set (0x118b2e; the game's own use is a change of its shadow maps). The memory for them is one block for 3840x2160,
// and one frame at a time is on the GPU. So the immediates are written, then the byte. kGt7Frame has to be in place before that: its code runs on many threads
// in every frame, so it cannot be put in then. It goes in at the start, behind a test of a byte of Kyty's: until the first change the game's own code runs there.
// Not in VR, where the size comes from elsewhere (0x6315dd4).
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
// Set C: the Cinematic mode's own scaled render size (stubs in the code segment's unused tail, see the notes above).
constexpr uint64_t kSetTable      = 0x250eb08; // setter jump table (entries relative to it)
constexpr uint64_t kInitTable     = 0x250eb1c; // init jump table
constexpr uint64_t kOut4K         = 0x24f4830; // {3840, 2160}: every 4K mode's output (mode 4's render too)
constexpr uint64_t kSetAfter      = 0x90a6ab;  // setter: the code after the cases (render xmm0, output xmm1)
constexpr uint64_t kInitAfter     = 0x90b210;  // init: the same
constexpr uint64_t kSetCase4      = 0x90a66d;  // setter: mode 4's case (vmovsd xmm0, [0x24f4830]; jmp 0x90a6a7)
constexpr uint64_t kInitCase4     = 0x90b1d2;  // init: mode 4's case
constexpr uint64_t kCodeTailStart = 0x1e7848c; // segment 0's end (file and memory size)
constexpr uint64_t kCodeTailEnd   = 0x1e7c000; // segment 1's start
constexpr uint64_t kStubSet       = 0x1e7bf00; // the setter's stub (21 bytes)
constexpr uint64_t kStubInit      = 0x1e7bf20; // the init's stub (21 bytes)
constexpr uint64_t kStubSlot      = 0x1e7bf40; // u32 W, u32 H: the Cinematic render size the stubs load
constexpr uint8_t  kCase4Bytes[]  = {0xc5, 0xfb, 0x10, 0x05}; // vmovsd xmm0, [rip+disp32] at both mode 4 cases
constexpr uint8_t  kSetAfterBytes[]  = {0x48, 0xb9, 0x00, 0x0f, 0x00, 0x00, 0x70, 0x08, 0x00, 0x00}; // movabs rcx, ...
constexpr uint8_t  kInitAfterBytes[] = {0x4c, 0x8b, 0x35, 0xa9, 0x70, 0xdc, 0x01};                 // mov r14, [rip+..]
constexpr uint32_t kArraysOff[4][5] = {{1600, 1920, 2560, 3840, 2688},
                                       {900, 1080, 1440, 2160, 1512},
                                       {1920, 1920, 3840, 3840, 3840},
                                       {1080, 1080, 2160, 2160, 2160}};
// GT7
// 0x107d96c in the notes is the console address (image at 0x400000, as patch files use); the image-relative
// address is 0xc7d96c (eboot file offset 0xc9dc5c, segment 0). Found by huntyh.
constexpr uint64_t kGt7Size      = 0xc7d96c; // imul eax, r14d, imm32 (1920); imul ecx, r14d, imm32 (1080)
constexpr uint8_t  kGt7SizeOff[] = {0x41, 0x69, 0xc6, 0x80, 0x07, 0x00, 0x00, 0x41, 0x69, 0xce, 0x38, 0x04, 0x00, 0x00};
// 0x25af70 resizes the frame's G-buffer target copies (colour and depth) every frame to base x scale, where the base
// is the region of a template target that stays 3840x2160 when the targets are allocated smaller. The copies then
// describe a smaller allocation as 3840x2160 and the GPU writes past it (GPU hang at 1800p/1728p, 2026-12-14). The
// view at rbx holds the render size at +0x48/+0x4c (3072x1728 at scale:80, read under gdb); this takes the base from
// there instead of the template's region getters (vtable +0x50/+0x58), so the copies get the render size.
constexpr uint64_t kGt7Frame      = 0x25b32a;
constexpr uint8_t  kGt7FrameOff[] = {0xff, 0x50, 0x50, 0x48, 0x8b, 0x3b, 0x41, 0x89, 0xc6, 0x48, 0x8b, 0x07, 0xff, 0x50,
                                     0x58, 0x8b, 0x53, 0x48, 0x8b, 0x4b, 0x4c, 0x48, 0x8b, 0x7b, 0x20, 0x41, 0x89, 0xc7};
constexpr uint8_t  kGt7FrameOn[]  = {0x8b, 0x53, 0x48,                          // mov edx, [rbx+0x48]
                                     0x8b, 0x4b, 0x4c,                          // mov ecx, [rbx+0x4c]
                                     0x41, 0x89, 0xd6,                          // mov r14d, edx
                                     0x41, 0x89, 0xcf,                          // mov r15d, ecx
                                     0x48, 0x8b, 0x7b, 0x20,                    // mov rdi, [rbx+0x20]
                                     0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x1f, 0x40, 0x00}; // nop
static_assert(sizeof(kGt7FrameOff) == sizeof(kGt7FrameOn));
constexpr size_t   kGt7FrameOnCode = 16;        // of these: the rest is nop
constexpr uint64_t kGt7Targets     = 0x67cfc88; // u64: the object that holds the targets, 0 before the renderer is up
constexpr uint64_t kGt7Width       = 0x17e8;    // u32, u32 in it: the size they were built at
constexpr uint64_t kGt7Double      = 0x17e2;    // u8 in it: 8K, where the immediates count four times
constexpr uint64_t kGt7Screen      = 0x6bfc168; // u64: the object that changes the output's mode
constexpr uint64_t kGt7ScreenState = 0x190;     // u8 in it: 0, or how far such a change has come
constexpr uint64_t kGt7Dirty       = 0x66f22ae; // u8: the targets are to be built again
constexpr uint64_t kGt7Vr          = 0x6317150; // u8

// In play: the game's code that this relies on, and its data.
constexpr uint64_t kStatusReturn    = 0x90acb0;  // behind the output status call of the frame
constexpr uint64_t kDisplayObject   = 0x2f0a988; // u64: the display object, 0 before the renderer is up
constexpr uint64_t kObjectMode      = 0x3c;      // u32 in it: the mode that its targets were built for
constexpr uint64_t kObjectBuilds    = 0xa8;      // u32 in it: goes up with each build
constexpr uint64_t kWants4K         = 0x2f14870; // u32: the mode that is wanted; 0: the next one's
constexpr uint64_t kWants4KGame     = 0x2f14878; // u32; 0: 3
constexpr struct {
	uint64_t at;
	uint8_t  bytes[15];
	size_t   size;
} kLiveCode[] = {
    {0x90a61b, {0x39, 0x77, 0x3c, 0x0f, 0x84, 0xf0, 0x00, 0x00, 0x00}, 9}, // setter: cmp [rdi+0x3c], esi; je out
    {0x90acab, {0xe8, 0x10, 0xb0, 0x56, 0x01}, 5},                         // call sceVideoOutGetOutputStatus
    {0x9fe68e, {0xe8, 0xed, 0xc5, 0xf0, 0xff}, 5},                         // the frame: the output status, ...
    {0x9fe6b2, {0xe8, 0x49, 0xbf, 0xf0, 0xff}, 5},                         // ... and the setter
}, kGt7LiveCode[] = {
    {0x118b2e, {0x85, 0xf6, 0x75, 0x47, 0x0f, 0xb6, 0x87, 0x66, 0x01, 0x00, 0x00, 0x84, 0xc0, 0x75, 0x40}, 15}, // the frame's look at the byte
    {0x118b99, {0xc6, 0x83, 0x66, 0x01, 0x00, 0x00, 0x00}, 7},                                                  // it is cleared, the targets are there
    {0xc7d8fd, {0x48, 0x8b, 0x1d, 0x84, 0x23, 0xb5, 0x05}, 7},                                                  // the size function: mov rbx, [kGt7Targets]
    {0xc7d91d, {0x80, 0xb9, 0xe2, 0x17, 0x00, 0x00, 0x00}, 7},                                                  // cmp byte [rcx + kGt7Double], 0
};

std::mutex g_mutex;
Info       g_info;
struct {
	uint64_t   base = 0; // 0: no changes in play
	RR::Choice asked {}, applying {};
	bool       is_asked = false, is_applying = false, builds_ahead = false; // the change makes the game build its targets
	uint32_t   builds = 0;                                                  // the object's count, before
	volatile uint8_t* frame_fix = nullptr; // PPSA01317: kGt7FrameOn runs in place of the game's code while it is 1
	bool              worker    = false;   // its thread is there
} g_live;
std::atomic<bool>       g_live_waits {false}; // a choice is asked for, or being applied
std::condition_variable& g_live_asked = *new std::condition_variable; // (never destroyed: a thread waits on it for as long as the process lives)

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

// The game's code is the one that changes in play rely on. `end`: of the data that they use.
template <class Code>
bool ChangesInPlay(uint64_t base, uint64_t size, const Code& code, uint64_t end) {
	const char* v = std::getenv("KYTY_RENDER_MODE_LIVE");
	if ((v != nullptr && std::strcmp(v, "0") == 0) || end > size) return false;
	return std::all_of(std::begin(code), std::end(code), [base](const auto& c) { return std::memcmp(reinterpret_cast<const void*>(base + c.at), c.bytes, c.size) == 0; });
}

bool Gt7Matches(uint64_t base, uint64_t size) {
	return kGt7Size + sizeof(kGt7SizeOff) <= size && std::memcmp(reinterpret_cast<const void*>(base + kGt7Size), kGt7SizeOff, sizeof(kGt7SizeOff)) == 0 &&
	       kGt7Frame + sizeof(kGt7FrameOff) <= size &&
	       std::memcmp(reinterpret_cast<const void*>(base + kGt7Frame), kGt7FrameOff, sizeof(kGt7FrameOff)) == 0;
}

void Put32(uint64_t base, uint64_t rva, uint32_t v) {
	std::memcpy(reinterpret_cast<void*>(base + rva), &v, 4);
}

int32_t Rel32(uint64_t from_next, uint64_t to) {
	return static_cast<int32_t>(static_cast<int64_t>(to) - static_cast<int64_t>(from_next));
}

// KYTY_RENDER_SCALE_CINEMATIC=1 (Demon's Souls title default; off by default): Scale also scales the Cinematic mode.
bool CinematicScaleWanted() {
	const char* v = std::getenv("KYTY_RENDER_SCALE_CINEMATIC");
	return v != nullptr && std::strcmp(v, "1") == 0;
}

// The height a choice comes to; 0: the game's own sizes.
int HeightOf(const RR::Choice& c, const Info& info) {
	const int  h   = RR::ModeTableHeight(c, info.base_h);
	const bool des = info.game == Game::DemonsSouls;
	if (h > info.max_h || (c.kind == RR::Kind::Scale && c.value > info.max_scale)) return 0; // (GT7: above 2160 is its 8K path)
	return h == info.base_h && (!des || c.kind != RR::Kind::Fixed) ? 0 : h;
}

// Set C's preconditions: the two mode 4 cases load 0x24f4830, the code after the cases is what was analysed, 0x24f4830
// is {3840, 2160}, and the code tail the stubs use is inside the mapping and all zero.
bool DesCinematicStubsFit(uint64_t base, uint64_t size) {
	if (kCodeTailEnd > size) return false;
	const auto* b = reinterpret_cast<const uint8_t*>(base);
	for (uint64_t c: {kSetCase4, kInitCase4}) {
		int32_t d = 0;
		std::memcpy(&d, b + c + 4, 4);
		if (std::memcmp(b + c, kCase4Bytes, 4) != 0 || c + 8 + static_cast<int64_t>(d) != kOut4K) return false;
	}
	if (std::memcmp(b + kSetAfter, kSetAfterBytes, sizeof(kSetAfterBytes)) != 0 ||
	    std::memcmp(b + kInitAfter, kInitAfterBytes, sizeof(kInitAfterBytes)) != 0)
		return false;
	uint32_t out[2] {};
	std::memcpy(out, b + kOut4K, 8);
	if (out[0] != 3840 || out[1] != 2160) return false;
	for (uint64_t a = kCodeTailStart; a < kCodeTailEnd; a++) {
		if (b[a] != 0) return false;
	}
	return true;
}

// One stub: vmovsd xmm1, [kOut4K]; vmovsd xmm0, [kStubSlot]; jmp after.
void WriteStub(uint64_t base, uint64_t at, uint64_t after) {
	uint8_t s[21] = {0xc5, 0xfb, 0x10, 0x0d, 0, 0, 0, 0, 0xc5, 0xfb, 0x10, 0x05, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0};
	const int32_t r1 = Rel32(at + 8, kOut4K), r0 = Rel32(at + 16, kStubSlot), rj = Rel32(at + 21, after);
	std::memcpy(s + 4, &r1, 4);
	std::memcpy(s + 12, &r0, 4);
	std::memcpy(s + 17, &rj, 4);
	std::memcpy(reinterpret_cast<void*>(base + at), s, sizeof(s));
}

// ---- PPSA01341 in play ----
volatile uint32_t& Word(uint64_t at) { return *reinterpret_cast<volatile uint32_t*>(at); }

struct ModeSize { // of one of its two 4K modes
	uint64_t pair, row_w, row_h; // where the setter's constant and the getter's rows are
	[[nodiscard]] int Height(uint64_t base) const { return static_cast<int>(Word(base + row_h)); }
	void              Write(uint64_t base, int h) const { // (the constant in one: its place is aligned)
		const auto w = static_cast<uint32_t>(RR::ModeTableWidth(h));
		*reinterpret_cast<volatile uint64_t*>(base + pair) = static_cast<uint64_t>(h) << 32u | w;
		Word(base + row_w) = w;
		Word(base + row_h) = static_cast<uint32_t>(h);
	}
};
constexpr ModeSize kPerformance {kMode3Render, kRowW3, kRowH3}, kCinematic {kStubSlot, kRowW4, kRowH4};

// The heights of a choice, in both modes, and what State() says of it.
struct Heights {
	int performance = RR::kModeTableHeight, cinematic = 2160;
};
Heights HeightsOf(const RR::Choice& c, Info* info) {
	Heights   to;
	const int h        = HeightOf(c, *info);
	info->kind         = static_cast<int>(c.kind);
	info->value        = c.value;
	info->height       = h;
	info->width        = h > 0 ? RR::ModeTableWidth(h) : 0;
	info->every_mode   = h > 0 && c.kind == RR::Kind::Fixed;
	info->cin_height   = info->cin_width = 0;
	if (h > 0) to.performance = h;
	if (info->every_mode) to.cinematic = h;
	if (const int scaled = c.kind == RR::Kind::Scale ? RR::ModeTableHeight(c, 2160) : 0; h > 0 && scaled > 0 && scaled < 2160 && CinematicScaleWanted()) {
		info->cin_height = to.cinematic = scaled;
		info->cin_width  = RR::ModeTableWidth(scaled);
	}
	return to;
}

// The setter gets the Cinematic mode's size from the stub's slot from now on, whatever the start made of its entry (4K, the Performance mode's case or this stub).
void TakeCinematicSlot(uint64_t base) {
	const auto stub = Rel32(kSetTable, kStubSet);
	if (Word(base + kSetTable + 3 * 4) == static_cast<uint32_t>(stub)) return;
	kCinematic.Write(base, kCinematic.Height(base));
	WriteStub(base, kStubSet, kSetAfter);
	Word(base + kSetTable + 3 * 4) = static_cast<uint32_t>(stub);
}

// Writes the choice, and has the setter build the targets of the present mode again where their size changes. False: not now (the renderer is not up, or the
// game is in a mode of another output).
bool StartChange(uint64_t base, const RR::Choice& c) {
	const uint64_t object = *reinterpret_cast<volatile uint64_t*>(base + kDisplayObject);
	if (object == 0) return false;
	const uint32_t wants = Word(base + kWants4K) != 0 ? Word(base + kWants4K) : Word(base + kWants4KGame) != 0 ? Word(base + kWants4KGame) : 3u;
	const uint32_t mode  = Word(object + kObjectMode);
	if ((mode != 3 && mode != 4) || (wants != 3 && wants != 4)) return false;
	Info       to      = g_info;
	const auto heights = HeightsOf(c, &to);
	const int  before  = (mode == 3 ? kPerformance : kCinematic).Height(base);
	TakeCinematicSlot(base);
	kPerformance.Write(base, heights.performance);
	kCinematic.Write(base, heights.cinematic);
	g_live.builds      = Word(object + kObjectBuilds);
	g_live.applying    = c;
	g_live.is_applying = true;
	const bool other    = (mode == 3 ? heights.performance : heights.cinematic) != before;
	g_live.builds_ahead = other || mode != wants; // (it changes its mode in this very frame)
	if (other && mode == wants) Word(object + kObjectMode) = mode == 3 ? 4 : 3;
	return true;
}
} // namespace

// ---- PPSA01317 in play ----
namespace {
volatile uint8_t&  Byte(uint64_t at) { return *reinterpret_cast<volatile uint8_t*>(at); }
volatile uint64_t& Pointer(uint64_t at) { return *reinterpret_cast<volatile uint64_t*>(at); }

// Puts kGt7FrameOn behind a byte: jmp [rip]; address, where the game's code was, and in a page of Kyty's:
//   cmp byte [the byte], 0; jne on; <the game's code>; jmp [rip]; back   on: <kGt7FrameOn>; jmp [rip]; back   the byte
// All of it works wherever it stands. The byte; null: no page.
volatile uint8_t* PutFrameFix(uint64_t base, bool on) {
	constexpr size_t kPage = 4096;
	void*            page  = mmap(nullptr, kPage, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); // (never freed)
	if (page == MAP_FAILED) return nullptr;
	std::vector<uint8_t> code {0x80, 0x3d, 0, 0, 0, 0, 0x00, 0x75, 0};
	const auto           add  = [&code](const uint8_t* bytes, size_t n) { code.insert(code.end(), bytes, bytes + n); };
	const auto           jump = [&add](uint64_t to) {
		const uint8_t head[] = {0xff, 0x25, 0x00, 0x00, 0x00, 0x00};
		add(head, sizeof(head)), add(reinterpret_cast<const uint8_t*>(&to), sizeof(to));
	};
	const uint64_t back = base + kGt7Frame + sizeof(kGt7FrameOff);
	add(kGt7FrameOff, sizeof(kGt7FrameOff)), jump(back);
	code[8] = static_cast<uint8_t>(code.size() - 9);
	add(kGt7FrameOn, kGt7FrameOnCode), jump(back);
	const auto to_byte = static_cast<int32_t>(code.size() - 7);
	std::memcpy(code.data() + 2, &to_byte, sizeof(to_byte));
	code.push_back(on ? 1 : 0);
	std::memcpy(page, code.data(), code.size());
	code.clear();
	jump(reinterpret_cast<uint64_t>(page));
	code.resize(sizeof(kGt7FrameOff), 0xcc);
	std::memcpy(reinterpret_cast<void*>(base + kGt7Frame), code.data(), code.size());
	return static_cast<volatile uint8_t*>(page) + to_byte + 7;
}

bool Gt7TakesSize(uint64_t base) { // the immediates count, and nothing else is changing the targets
	const uint64_t targets = Pointer(base + kGt7Targets), screen = Pointer(base + kGt7Screen);
	return targets != 0 && screen != 0 && Byte(targets + kGt7Double) == 0 && Byte(screen + kGt7ScreenState) == 0 && Byte(base + kGt7Vr) == 0 && Byte(base + kGt7Dirty) == 0;
}
void Gt7Write(uint64_t base, int w, int h) {
	Word(base + kGt7Size + 3)  = static_cast<uint32_t>(w) / 2; // (n = 2 at Kyty's 4K output)
	Word(base + kGt7Size + 10) = static_cast<uint32_t>(h) / 2;
}

// Applies the choices, one after the other, for as long as the game runs. Its frames may be far between (loading): what waits for one has no limit.
void Gt7Worker(uint64_t base) {
	const auto until = [](auto&& there) {
		while (!there()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	};
	const auto built = [base](int w, int h) {
		const uint64_t targets = Pointer(base + kGt7Targets);
		return targets != 0 && Word(targets + kGt7Width) == static_cast<uint32_t>(w) && Word(targets + kGt7Width + 4) == static_cast<uint32_t>(h);
	};
	for (;;) {
		RR::Choice c;
		Info       to;
		{
			std::unique_lock lock(g_mutex);
			g_live_asked.wait(lock, [] { return g_live.is_asked; });
			if (Byte(reinterpret_cast<uint64_t>(g_live.frame_fix)) == 0) { // the frames that are under way finish with the game's own code
				*g_live.frame_fix = 1;
				lock.unlock();
				std::this_thread::sleep_for(std::chrono::milliseconds(250));
				continue; // (the last choice counts)
			}
			lock.unlock();
			until([base] { return Gt7TakesSize(base); });
			lock.lock();
			c               = g_live.asked;
			g_live.is_asked = false;
			to              = g_info;
		}
		const int h = HeightOf(c, to), lines = h > 0 ? h : 2160, w = RR::Gt7Width(lines);
		const int was_w = static_cast<int>(Word(base + kGt7Size + 3)) * 2, was_h = static_cast<int>(Word(base + kGt7Size + 10)) * 2;
		bool      done = built(w, lines);
		for (int tries = 0; tries < 3 && !done; tries++) { // (a build of the game's own that began just before takes the byte with it)
			until([base] { return Gt7TakesSize(base); });
			Gt7Write(base, w, lines);
			Byte(base + kGt7Dirty) = 1;
			until([base] { return Byte(base + kGt7Dirty) == 0; });
			for (int i = 0; i < 30 && !done; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				done = built(w, lines);
			}
		}
		if (!done) Gt7Write(base, was_w, was_h);
		std::scoped_lock lock(g_mutex);
		if (done) {
			g_info.kind = static_cast<int>(c.kind), g_info.value = c.value;
			g_info.height = h, g_info.width = h > 0 ? w : 0;
		} else { // (never seen; no other change is tried)
			g_info.live = false;
			g_live.base = 0;
		}
		::printf("render mode table: %s in play: %dx%d: %s\n", RR::Key(c).c_str(), w, lines,
		         done ? "the game has built its targets" : "the game did not build its targets at it: changes wait for the next start");
		std::fflush(stdout);
		if (!done) return;
	}
}
} // namespace

bool AtOutputStatus(uint64_t return_address) {
	if (!g_live_waits.load(std::memory_order_acquire)) return false;
	std::scoped_lock lock(g_mutex);
	if (g_info.game != Game::DemonsSouls) return false;
	const uint64_t   base = g_live.base;
	if (base == 0 || return_address != base + kStatusReturn) return false;
	if (!g_live.is_applying) {
		if (g_live.is_asked && StartChange(base, g_live.asked)) g_live.is_asked = false;
		return false;
	}
	// A frame later: the setter has been there.
	g_live.is_applying    = false;
	const uint64_t object = *reinterpret_cast<volatile uint64_t*>(base + kDisplayObject);
	const bool     built  = !g_live.builds_ahead || (object != 0 && Word(object + kObjectBuilds) != g_live.builds);
	if (built) {
		(void)HeightsOf(g_live.applying, &g_info);
	} else { // (never seen; what was written stays for the next change of mode, and no other one is tried)
		g_live.base = 0;
		g_info.live = false;
	}
	g_live_waits.store(built && g_live.is_asked, std::memory_order_release);
	::printf("render mode table: %s in play: %dx%d in the Performance mode%s: %s\n", RR::Key(g_live.applying).c_str(),
	         static_cast<int>(Word(base + kRowW3)), static_cast<int>(Word(base + kRowH3)),
	         (", " + std::to_string(Word(base + kRowW4)) + "x" + std::to_string(Word(base + kRowH4)) + " in the Cinematic mode").c_str(),
	         built ? "the game has built its targets" : "the game did not build its targets again: changes wait for the next start");
	std::fflush(stdout);
	return built;
}

void Setup(uint64_t base, uint64_t size) {
	struct Decided { // (whichever way it returns, and last)
		~Decided() {
			std::scoped_lock lock(g_mutex);
			g_info.decided = true;
		}
	} const decided;
	{
		std::scoped_lock lock(g_mutex);
		g_info = {}, g_live = {};
		g_live_waits.store(false);
	}
	if (const auto* route = PssrUnlock::Active(); route != nullptr && PssrUnlock::WritesScale(*route->title)) {
		const auto&      t = *route->title;
		const auto       c = RR::Parse(std::getenv("KYTY_RENDER_RESOLUTION"));
		std::scoped_lock lock(g_mutex);
		g_info.status     = 1;
		g_info.base_h     = static_cast<int>(t.scale_of);
		g_info.game_h     = static_cast<int>(t.default_render_h);
		g_info.max_h      = static_cast<int>(t.max_render_h);
		g_info.max_scale  = static_cast<int>(100 * t.max_render_h / t.scale_of);
		g_info.width      = static_cast<int>(route->render_w);
		g_info.height     = static_cast<int>(route->render_h);
		g_info.step       = static_cast<int>(t.render_step);
		g_info.every_mode = true;
		g_info.kind       = static_cast<int>(c.kind);
		g_info.value      = c.value;
		::printf("render mode table: the PSSR route sets the render size, %dx%d: nothing is written here\n", g_info.width, g_info.height);
		std::fflush(stdout);
		return;
	}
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
	g_info.two_modes = des;
	g_info.kind      = static_cast<int>(c.kind);
	g_info.value     = c.value;
	if (des && ChangesInPlay(base, size, kLiveCode, kWants4KGame + 4) && DesCinematicStubsFit(base, size)) {
		g_live.base = base;
		g_info.live = true;
	}
	const int h = HeightOf(c, g_info);
	if (!des && ChangesInPlay(base, size, kGt7LiveCode, kGt7Screen + 8)) {
		g_live.frame_fix = PutFrameFix(base, h > 0);
		g_info.live      = g_live.frame_fix != nullptr;
		g_live.base      = g_info.live ? base : 0;
	}
	if (h == 0) {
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
		// Set C: Scale below 100 scales the Cinematic mode's own 4K too (Scale is a percent of the current mode's size).
		const int h4 = c.kind == RR::Kind::Scale ? RR::ModeTableHeight(c, 2160) : 0;
		std::string cin = every ? " and the Cinematic mode" : " (Cinematic keeps 3840x2160)";
		if (!every && h4 > 0 && h4 < 2160) {
			if (!CinematicScaleWanted()) {
				cin += " (KYTY_RENDER_SCALE_CINEMATIC=1 would scale it too)";
			} else if (!DesCinematicStubsFit(base, size)) {
				cin += " (its stubs do not fit this executable: Cinematic left as it is)";
			} else {
				const auto w4 = static_cast<uint32_t>(RR::ModeTableWidth(h4));
				WriteStub(base, kStubSet, kSetAfter);
				WriteStub(base, kStubInit, kInitAfter);
				Put32(base, kStubSlot, w4);
				Put32(base, kStubSlot + 4, static_cast<uint32_t>(h4));
				Put32(base, kSetTable + 3 * 4, static_cast<uint32_t>(Rel32(kSetTable, kStubSet)));
				Put32(base, kInitTable + 3 * 4, static_cast<uint32_t>(Rel32(kInitTable, kStubInit)));
				Put32(base, kRowW4, w4);
				Put32(base, kRowH4, static_cast<uint32_t>(h4));
				g_info.cin_width  = static_cast<int>(w4);
				g_info.cin_height = h4;
				cin = " and " + std::to_string(w4) + "x" + std::to_string(h4) + " in the Cinematic mode";
			}
		}
		::printf("render mode table: %s, KYTY_RENDER_RESOLUTION=%s: render %ux%d in the Performance mode%s (output 3840x2160 kept)\n",
		         name, rr, w, h, cin.c_str());
	} else {
		const auto w = static_cast<uint32_t>(RR::Gt7Width(h));
		Put32(base, kGt7Size + 3, w / 2);  // (n = 2 at Kyty's 4K output)
		Put32(base, kGt7Size + 10, static_cast<uint32_t>(h) / 2);
		if (g_live.frame_fix == nullptr) std::memcpy(reinterpret_cast<void*>(base + kGt7Frame), kGt7FrameOn, sizeof(kGt7FrameOn));
		g_info.width = static_cast<int>(w);
		::printf("render mode table: %s, KYTY_RENDER_RESOLUTION=%s: render %ux%d (checkerboard %ux%d a frame; output 3840x2160 kept)\n",
		         name, rr, w, h, w / 2, h);
	}
	g_info.height = h;
	std::fflush(stdout);
}

Info State() {
	std::scoped_lock lock(g_mutex);
	Info             now = g_info;
	if (now.live && now.game == Game::Gt7 && Byte(g_live.base + kGt7Vr) != 0) now.live = false;
	if (now.live && now.game == Game::DemonsSouls) { // (not in the modes of a 1080p screen)
		const uint64_t object = Pointer(g_live.base + kDisplayObject);
		now.live              = object == 0 || Word(object + kObjectMode) == 3 || Word(object + kObjectMode) == 4;
	}
	return now;
}

void Request(int kind, int value) {
	std::scoped_lock lock(g_mutex);
	if (g_live.base == 0) return; // (the next start reads the menu file)
	g_live.asked    = {static_cast<RR::Kind>(kind), value};
	g_live.is_asked = true;
	g_live_waits.store(true, std::memory_order_release);
	if (g_info.game != Game::Gt7) return;
	if (!std::exchange(g_live.worker, true)) std::thread(Gt7Worker, g_live.base).detach();
	g_live_asked.notify_one();
}

} // namespace Loader::RenderModeTable
