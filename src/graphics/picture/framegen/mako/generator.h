// What the presenter drives when MAKO FG makes the frame between two real ones. Two implementations, one interface:
//
//   MakeProgram (program.cpp)  MAKO FG's own program
//   MakeRuntime (runtime.cpp)  Kyty's runtime for MAKO FG's model
//
// Kyty frame generation, presenter side: MAKO FG (by Eugenio Segala, github.com/eugeniosegala/MAKO), a frame
// interpolation model that runs in its own program, mako-fg-host. The user installs that program (binary-only,
// non-commercial terms; the setting that turns it on must name "MAKO FG"); KYTY_MAKO_FG_HOST gives its path. Kyty links
// none of its code: it starts the program, talks to it over a socket in the program's documented message format and
// shares frames with it as exported Vulkan images and one timeline semaphore.
//
// MAKO FG (by Eugenio Segala, github.com/eugeniosegala/MAKO) blends three candidates per pixel with a small learned
// network: frame A and frame B read along the motion, and their cross-fade. Its weights (weights.bin) and its GPU
// shaders are published under CC BY-NC 4.0, which allows porting them to another runtime for non-commercial use with
// credit and a statement of changes. Kyty ships none of them: it loads transport.spv and weights.bin at run time from
// the user's MAKO FG package (KYTY_MAKO_FG_PACKAGE, else the model directory next to KYTY_MAKO_FG_HOST). Changed when
// loaded: the output image format word of transport.spv (rgba8 -> rgb10a2) for HDR10 frames. Nothing of MAKO's
// private runtime (its motion search, HUD and camera-motion stages) is used.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/mako/settings.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <cstdint>
#include <memory>

namespace Libs::Graphics {
class CommandScheduler;
struct SubmitInfo;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Mako {

struct FrameRef {
	vk::ImageView view = nullptr;
	vk::Extent2D  extent {};
	bool          hdr    = false; // BT.2100 PQ in A2B10G10R10
	bool          linear = false; // linear SDR values
	vk::Format    format = vk::Format::eUndefined;
	uint64_t      guides = 0;       // the boundary of the frame's guides (depth, motion, picture without HUD); 0: not known, kNoGuides: it has none
	vk::Image     image  = nullptr; // the view's image: a dump copies the generated frame from it
	vk::Rect2D    marked {};        // as Fsr3::Target's: belongs to the scene, though the picture without HUD does not have it; empty: nothing
};

// PRESENT only. Whatever a call records reads or writes images of the generator's own, so the presenter reports the tick of
// every submission (Submitted) before it destroys the generator.
class Generator {
public:
	virtual ~Generator() = default;

	// It could not start or was lost: no frame generation until the presenter makes a new one.
	[[nodiscard]] virtual bool Failed() const = 0;
	// False: it is not there yet, or has failed. It is given no frame then, and asked for none.
	[[nodiscard]] virtual bool Ready() const = 0;
	// The next frame starts a new history (a pause, an unusable frame): it is not interpolated with the one before.
	virtual void Reset() = 0;

	// 2x. Step 1, with `real` in SHADER_READ_ONLY_OPTIMAL: records the copy of the real frame into the history and adds what the
	// submission signals to `submit`. False: nothing recorded (present `real` alone).
	[[nodiscard]] virtual bool RecordInput(vk::CommandBuffer command, const FrameRef& real, Libs::Graphics::SubmitInfo* submit) = 0;
	// Step 2, after that submission. True: a frame halfway between the last two inputs is coming, and RecordOutput must follow (in
	// a later command buffer). False on the first frame of a history or after a failure.
	[[nodiscard]] virtual bool Schedule() = 0;
	// Step 3, with `output` (storage usage, same extent) in GENERAL: records the generated frame into it and adds what the submission
	// waits for to `submit`.
	virtual void RecordOutput(vk::CommandBuffer command, const FrameRef& output, Libs::Graphics::SubmitInfo* submit) = 0;
	// The presenter's tick of a submission that used the generator's images (they are freed only after it).
	virtual void Submitted(uint64_t tick) = 0;
	// Before each real frame: whether HUD elements go with the scene in the generated ones (hud/step.h).
	virtual void SetHudMoves(bool on) = 0;

	// Records what a compute queue does not run (a blit).
	[[nodiscard]] virtual bool NeedsGraphicsQueue() const { return true; }

	// The dynamic cadence, in place of steps 1 to 3, only of one that CanDynamic: guides are taken when a real frame is queued (TakeGuides,
	// held until its pair is formed; GuideSource::release drops them), each real frame goes in once, in order (RecordInputDynamic consumes `guides`; null:
	// none), Schedule says whether the pair can be interpolated, and any number of frames at times t in (0, 1) may follow
	// (RecordOutputAt, in the same or later command buffers) until the next input.
	[[nodiscard]] virtual bool CanDynamic() const                                                                                              = 0;
	[[nodiscard]] virtual bool TakeGuides(GuideFrame* out, uint64_t boundary)                                                     = 0;
	[[nodiscard]] virtual bool RecordInputDynamic(vk::CommandBuffer command, const FrameRef& real, const GuideFrame* guides)      = 0;
	// False: no picture to show there (nothing recorded).
	[[nodiscard]] virtual bool RecordOutputAt(vk::CommandBuffer command, const FrameRef& output, float t) = 0;
	// Whether the submission with the input has to be made before RecordOutputAt records (into another command buffer), and what the submission of the
	// command buffer recorded into last waits for and signals. For one whose pictures are made elsewhere.
	[[nodiscard]] virtual bool InTwo() const { return false; }
	// Returns when the last picture that a submission up to `tick` waits for has been signalled, by one that signals from a thread here (a present may not depend on a signal
	// that is still to come).
	virtual void AwaitPicture(uint64_t /*tick*/) {}
	// Whether it is given the pairs too that the cadence passes by (two frames that come close together): for one that loses more than a picture when it starts over.
	[[nodiscard]] virtual bool WantsEveryPair() const { return false; }
	virtual void               AddTo(Libs::Graphics::SubmitInfo* /*submit*/) {}
};

// MAKO FG's own program. It needs only the two real frames and the time between them: no depth, motion vectors or HUD-less frame, so
// it works for titles without a frame-generation profile. 2x only. The program is started at once, and a context opened with the first real
// frame, as errands; so is what follows a change of the frames' size, and the end.
[[nodiscard]] std::unique_ptr<Generator> MakeProgram(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler,
                                                     Errands& errands, ProgramSettings settings);
// Kyty's runtime for MAKO FG's model. What Kyty supplies instead of MAKO's private stages: the motion (optical flow between the frames,
// or the title's motion vectors) with the title's depth, so only titles whose profile gives the frame generation guides, a zero HUD
// mask and no camera-motion model (both switch the compositor's HUD and camera paths off). It runs on Kyty's device and queue, in the
// presenter's submissions: no second process, device or shared memory. The model is read and its shaders are compiled as an errand. `unusable`: told
// of every frame that it can make nothing from.
[[nodiscard]] std::unique_ptr<Generator> MakeRuntime(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler,
                                                     Errands& errands, const GuideSource& guides, TellUnusable unusable, RuntimeSettings settings);

} // namespace Picture::FrameGen::Mako
