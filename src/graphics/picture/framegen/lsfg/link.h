// The model and what Kyty shares with it. As MAKO FG's program (mako/programLink.h) it is in one hand at a time: PRESENT has it while it is Ready, for the
// frames; whatever takes long, the start, a context, the end, is an errand of the stage's thread, which has it until it is over.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/lsfg/backend.h"
#include "graphics/picture/framegen/lsfg/hudPass.h"
#include "graphics/picture/framegen/mako/copyPass.h"
#include "graphics/picture/framegen/mako/sharedImage.h"
#include "graphics/picture/framegen/mako/timeline.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Lsfg {

class Link final: public std::enable_shared_from_this<Link> {
public:
	// `api`: in place of the library (a test); null: Settings::library is loaded.
	Link(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, Settings settings, const Api* api);

	[[nodiscard]] bool Ready() const { return m_ready.load(std::memory_order_acquire) && !Failed(); }
	[[nodiscard]] bool Failed() const { return m_failed.load(); }
	void               Fail(const std::string& why); // it is asked for nothing more. Any thread; the first one is told

	// ---- PRESENT. Each hands it to the stage's thread; `last_tick`: PRESENT's last submission that uses it.
	void Start();
	void Open(vk::Extent2D extent, bool hdr, uint64_t last_tick); // for such frames, in place of what there is
	void End(uint64_t last_tick);                                 // of everything. Also when it is not Ready. The last call

	// ---- PRESENT, while it is Ready
	[[nodiscard]] bool IsFor(vk::Extent2D extent, bool hdr) const { return m_backend.IsOpen() && extent == m_extent && hdr == m_hdr; }
	[[nodiscard]] bool Hdr() const { return m_hdr; } // the shared images are A2B10G10R10 with PQ; else R8G8B8A8
	Backend&                   Model() { return m_backend; }
	Mako::Timeline&            Shared() { return m_timeline; }
	// The real frame, or its picture without HUD, into that source, and the output into a frame of the presenter's; with `hud` what that source lacks of the
	// real frame goes on top.
	void RecordIn(VkCommandBuffer command, VkImageView real, uint32_t source, bool linear) const { m_copy.In(command, m_scheduler.RecordingFamily(), real, m_images[source], m_extent, linear); }
	void RecordInHudless(VkCommandBuffer command, const HudPass::Hudless& from, uint32_t source) const;
	void RecordOut(VkCommandBuffer command, VkImageView shown, bool linear) const { m_copy.Out(command, m_scheduler.RecordingFamily(), m_images[kOutput], shown, m_extent, linear); }
	void RecordHud(VkCommandBuffer command, HudPass::Paste from, uint32_t source, VkImageView shown) const;

private:
	static constexpr size_t kOutput = 2; // of m_images; before it the two sources

	// The errands' steps. True: that one is over.
	bool        StepStart();
	bool        StepOpen(vk::Extent2D extent, bool hdr);
	bool        StepClose(uint64_t last_tick);
	bool        StepEnd(uint64_t last_tick);
	std::string Prepare(); // empty: all that does not go by the frames is there; else what is not
	std::string MakeContext();

	void Watch(); // its thread: PRESENT's queue must not wait for ever for a frame that does not come

	Libs::Graphics::GraphicContext&   m_graphics;
	Libs::Graphics::CommandScheduler& m_scheduler;
	Errands&                          m_errands;
	const Settings                    m_settings;
	const Api*                        m_api;
	const VkDevice                    m_device = static_cast<VkDevice>(m_graphics.device);

	std::atomic<bool> m_ready {false}; // PRESENT has it
	std::atomic<bool> m_failed {false};
	std::atomic<bool> m_leaving {false}; // PRESENT has let go of it

	Mako::VulkanFunctions            m_vk;
	Mako::CopyPass                   m_copy {m_vk, m_device, m_graphics.queue_family};
	HudPass                          m_hud {m_vk, m_device};
	std::array<Mako::SharedImage, 3> m_images;
	Mako::Timeline                   m_timeline {m_vk, m_device};
	Backend                          m_backend;
	vk::Extent2D                     m_extent {};
	bool                             m_hdr = false;

	std::mutex              m_watch_mutex; // of the next one
	bool                    m_watch_ends = false;
	std::condition_variable m_watch_over;
	std::thread             m_watch;
};

} // namespace Picture::FrameGen::Lsfg
