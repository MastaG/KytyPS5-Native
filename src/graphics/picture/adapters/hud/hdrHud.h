// The picture of a frame without its HUD where the game blends the HUD into the scene's image before its last pass: the way `hdr` in ways.h. In
// the order of a frame:
//
//   the game's HUD pass    SaveScene     copies the pass's target, which holds the scene alone.
//                          EmptyHud      draws the pass onto that copy with an empty HUD. It dithers every pixel: without the same dither half
//                                        of the copy's pixels would differ from the real frame.
//   the game's last pass   ReplaceScene  draws it from the copy. Hudless::CopyDisplay then takes the display, and the game's own draw covers it.
//
// Through which T# the last pass reads the scene is learned at the pass itself, so the first picture comes a frame later. A game may draw its frames into
// several images in turn; each is learned.
//
// The caller has asked WaysFor, adds the draws and the barriers, and puts the registers back. RECORD, on the graphics ring. Each function adds
// commands to `out` and says so, or adds nothing.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

#include "graphics/picture/adapters/hud/passFinder.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/lateBuffer.h"

namespace Picture::Adapters::Hud {

// The T# of a tiled image, for an image like it at `copy`, a multiple of 64 KiB. Bits 8 to 15 of the address stay: they are part of how the
// game's image is tiled, and with them the copy is written and read alike.
Gpu::Texture OntoCopy(const Gpu::Texture& scene, uint64_t copy);
// The most bytes such an image takes: 4 a pixel, one level, in blocks of up to 64 KiB (128 x 128 pixels).
uint64_t CopyBytes(Size size);
// The buffer for one, with room to begin at a block.
uint64_t BufferBytes(Size size);

class HdrHud {
public:
	HdrHud(const Gpu::ControlPage& page, const FrameGen::RoleImages& images);

	struct Target { // the first colour target of a draw, from its registers
		uint64_t base = 0;
		Size     size {};
		uint32_t format = 0; // CB_COLOR0_INFO.FORMAT
		bool     dcc    = false;
	};
	// Before a draw of `shader` into `target`: something only at a frame's first HUD pass. When the copy is wanted for the first time its buffer
	// is made, on a thread of its own, and there is none yet. A frame that gets no copy has no picture without HUD; the log says why.
	bool SaveScene(const TitleProfile& title, uint64_t shader, const Target& target, Gpu::Words& out);
	// Right after a SaveScene that said true, with the registers of the same draw. The colour target for the added draw; 0: do not add it. Without it the copy
	// is of no use, and the frame has no picture without HUD.
	uint64_t EmptyHud(const TitleProfile& title, const uint32_t* ud, uint32_t have, Gpu::Words& out);
	// Before a draw of the last pass (Hudless::IsComposite).
	bool ReplaceScene(const TitleProfile& title, const uint32_t* ud, uint32_t have, Gpu::Words& out);

	[[nodiscard]] bool HudPassSeen() const { return hud_passes_.Seen(Pass::HudBlend); } // any thread
	[[nodiscard]] Gpu::LateBuffer::Phase CopyState() const { return buffer_.State(); }
	// Whoever gives the guide buffer back does the same with this one, first: no frame has guides then, so nothing here refers to the copy.
	[[nodiscard]] Gpu::LateBuffer& Copy() { return buffer_; }

private:
	struct HudTarget {
		uint64_t frame = 0, base = 0;
		Size     size {};
	};
	struct Saved {
		uint64_t     frame = 0;
		Gpu::Texture from {};
		bool         dithered = false; // the pass has been drawn onto it
	};
	static constexpr size_t kScenes = 4; // images that a game draws its frames into in turn
	[[nodiscard]] Gpu::Texture* SceneAt(uint64_t base);                                      // null: not seen yet
	bool                        Learn(const Gpu::Texture& scene);                            // whether that is news
	[[nodiscard]] uint64_t CopyVa() const;                                                   // where the copy begins
	const char*            Refuse(const Target& target) const;                               // why no copy can be made of it; null: one can
	const char*            WaitsFor(const Target& target, const Gpu::LateBuffer::Use& copy); // what is missing for one now; null: nothing

	const Gpu::ControlPage&     page_;
	const FrameGen::RoleImages& images_;
	PassFinder                  hud_passes_;
	Gpu::LateBuffer             buffer_; // the copy, with room for the largest picture without HUD: a game's output can grow while it runs

	std::mutex                  mutex_;      // all below but the FirstFews
	HudTarget                   hud_target_; // of the newest frame that had a HUD pass
	std::array<std::optional<Gpu::Texture>, kScenes> scenes_; // how the last pass reads each such target, one of a base
	size_t                      next_scene_ = 0;              // the oldest, whose place another takes
	Saved                       saved_;      // what is in the copy
	uint32_t                    saves_ = 0, empties_ = 0, replaces_ = 0; // the tables of each kind are used in turn
	bool                        empty_written_ = false;                  // SetId::HdrEmptyUi
	FirstFew                    target_refused_ {2}, waits_ {4}, saved_log_ {2}, no_hud_ {2}, emptied_ {2}, not_read_ {2}, learned_ {4}, replaced_ {2}, unfinished_ {2};
};

} // namespace Picture::Adapters::Hud
