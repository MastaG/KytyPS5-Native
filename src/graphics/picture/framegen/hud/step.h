// HUD elements that go with the scene in generated pictures (KYTY_FRAMEGEN_HUD_MOVES, live, on; 0 turns it off): the one way for both generators.
//
// The generators make their pictures from the frames without HUD and put the HUD of the newer real frame on, unmoved. That is right for what stands on the
// screen; an element that is tied to a place in the scene (a shop's sign at a door) stands in every generated picture where the next real one has it, and jumps
// against the scene. Here each element of the newer frame is looked for in the older one, and put where it is between the two. What cannot be matched safely is
// put on as before. Nothing of it knows a title: what is HUD the two pictures of a frame say, and which way is the scene's its motion vectors.
//
//   Look  once a real frame: hudMap (cells with HUD), hudCells (elements), hudSeek and hudMatch (each one's way), hudClaim (which of them move)
//   Put   once a generated picture: hudPut. In place of the generator's own way to put the HUD on
//
// With KYTY_FRAMEGEN_HUD_SKIP (live, off) only hudMap goes over the whole picture: it tells whether there is any HUD, the elements are counted, and hudPut lists the
// places that have something to put on. The GPU runs the other passes for as many as that is, for none where there is no HUD (indirect dispatches).
//
// Bounds: one buffer of four words a cell with the lists of 512 elements a frame, 2.1 MiB at 4K and at 1080p; it is there only while the switch is on, for a
// title with pictures without HUD. Every loop of the shaders is bounded; a pair that comes to a bound is left as before, and counted.
#pragma once
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/hud/moves.h"
#include "graphics/picture/framegen/madeAside.h"

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

namespace Picture::FrameGen::Hud {

struct Image { // the whole of one of the frames' size and format
	vk::Image       image  = nullptr;
	vk::ImageLayout layout = vk::ImageLayout::eUndefined;
};

class Step {
public:
	// `passed`: whether the GPU is through the submission of this tick; any thread.
	Step(Libs::Graphics::GraphicContext& graphics, Errands& errands, std::function<bool(uint64_t)> passed);
	~Step();
	Step(const Step&)            = delete;
	Step& operator=(const Step&) = delete;

	// Before each real frame: whether the player wants it now. Off gives all it has back, once the GPU is through it.
	void               Want(Wish wish);
	[[nodiscard]] bool Wanted() const { return m_on; }
	void               Cannot(const char* why); // wanted, and there is nothing for it to do: said once

	struct Frame {
		Size       size;
		vk::Format format = vk::Format::eUndefined;
		Image      real, without_hud;
		vk::Buffer guides = nullptr;
		Motion     motion;
		Limits     limits;
	};
	// A real frame with its picture without HUD. `follows`: pictures are made between the frame before and this one. All that it reads is there for compute
	// shaders to read.
	void Look(vk::CommandBuffer command, const Frame& frame, bool follows);
	void Skip() { m_pair.Broken(); } // one that is not looked at
	// Whether the frame looked at last is one to Put the HUD of. For a generator that has to know before there is a generated picture.
	[[nodiscard]] bool Follows() const { return m_pair.Moves(); }

	// Whether Put is to put the HUD of the frame looked at last (its two pictures again, as they are by now) on `out` (GENERAL). False: the generator does it, as
	// without the switch.
	[[nodiscard]] bool Takes(const Image& real, const Image& without_hud, vk::Image out);
	void               Put(vk::CommandBuffer command, float t); // after a true Takes, and the last writing of `out` by a compute shader; t: 0 the older frame, 1 the newer

	void Submitted(uint64_t tick); // what was recorded since the last call
	void Free();                   // the GPU is idle

private:
	struct View {
		vk::ImageView view;
		uint64_t      tick = 0; // of the submission that reads it; 0: not submitted yet
	};
	[[nodiscard]] Seen See(const Image& image); // for what is being recorded; no view: it could not be made
	void               FreeViews(bool all);
	void               Tell();
	void               Fail(const char* why);

	Libs::Graphics::GraphicContext&                 m_graphics;
	const std::function<bool(uint64_t)>             m_passed;
	const std::shared_ptr<std::atomic<const char*>> m_why; // the last one could not be made
	MadeAside<Moves>                                m_moves;

	bool                     m_on = false, m_skip = false, m_failed = false;
	std::vector<const char*> m_said; // by Cannot
	Pair                     m_pair;
	vk::Format               m_format = vk::Format::eUndefined; // of the frame looked at last, and what the shaders are told of it
	Constants                m_constants;
	Seen                     m_real, m_without_hud, m_out; // what Takes said yes to
	std::deque<View>         m_views;
	bool                     m_recorded  = false; // something of it, that is not submitted yet
	uint64_t                 m_last_tick = 0;     // the last submission with something of it
	uint64_t                 m_generated = 0;     // pictures it was put on, and what was counted when the log was told last
	Counts                   m_told;
};

} // namespace Picture::FrameGen::Hud
