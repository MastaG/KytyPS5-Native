// Which image holds which real frame, and what can be made of them. No Vulkan.
//
// Images 0 and 1 hold the two real frames MAKO FG interpolates, in turn. For a title with a picture without its HUD they hold those
// pictures, and image 2 holds the newest real frame with its HUD, which is put back on the generated one.
#pragma once
#include <cstdint>

namespace Picture::FrameGen::Mako {

class History {
public:
	uint32_t Newer() const { return m_newer; }
	uint32_t Older() const { return m_newer ^ 1u; } // also where the next real frame goes
	bool     HasFrame() const { return m_has; }     // one the next can be interpolated with
	void     Forget() { m_has = false; }            // the next real frame does not follow the last one
	void     Restart();                             // new images, nothing in them

	// A real frame went into image Older().
	struct Frame {
		bool motion      = false; // its flow tensor is there
		bool without_hud = false; // its picture without HUD is in the image, itself in image 2
		bool image2      = false; // there is an image 2
		bool sample      = false; // it belongs to a held-out sample (dump.h) ...
		bool held_out    = false; // ... and is the one kept out: the next real frame overwrites it
	};
	void Add(const Frame& frame);
	bool Interpolates() const { return m_interpolates; } // the last Add made a pair with motion

	// Image 2's HUD goes on the generated frame: it is where image 2 differs from image HudlessOf2.
	bool     PutHudBack() const { return m_hud; }
	uint32_t HudlessOf2() const { return m_hudless; }
	// ... and it is the frame before's: the last frame came without its picture without HUD.
	bool HudIsStale() const { return m_stale; }

private:
	uint32_t m_newer = 0, m_hudless = 0;
	bool     m_has = false, m_interpolates = false, m_hud = false, m_stale = false;
};

} // namespace Picture::FrameGen::Mako
