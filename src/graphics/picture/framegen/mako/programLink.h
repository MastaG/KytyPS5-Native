// MAKO FG's own program and one context of it: what Kyty shares with it and says to it. It is in one hand at a time. PRESENT has it while it is
// Ready, for the frames; whatever takes long, the start, a context, the end, is an errand of the stage's thread, which has it until it is over.
#pragma once
#include "common/standstill.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/mako/copyPass.h"
#include "graphics/picture/framegen/mako/hostProcess.h"
#include "graphics/picture/framegen/mako/latencyLog.h"
#include "graphics/picture/framegen/mako/sharedImage.h"
#include "graphics/picture/framegen/mako/timeline.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Mako {

constexpr uint64_t ToUs(double sec) { return static_cast<uint64_t>(sec * 1e6); } // (common/standstill.h)

class ProgramLink final: public std::enable_shared_from_this<ProgramLink> {
public:
	ProgramLink(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, ProgramSettings settings);

	[[nodiscard]] bool Ready() const { return m_ready.load(std::memory_order_acquire) && !Failed(); }
	[[nodiscard]] bool Failed() const { return m_end.load() != Over::No; }
	[[nodiscard]] Ended HowEnded() const {
		const Over end = m_end.load();
		return !m_settings.patient ? Ended::ForGood : end == Over::Late ? Ended::Late : end == Over::Refused ? Ended::Refused : Ended::ForGood;
	}
	[[nodiscard]] bool Patient() const { return m_settings.patient; }
	// The program refuses, is too slow, has ended or is hung: it is asked for nothing more. Any thread; the first one is told. What it has promised is still
	// its to make, and PRESENT's queue may be waiting for it: only the watch over the program lets that go (Gone).
	void Fail(const std::string& why, Ended how = Ended::ForGood);

	// ---- PRESENT. Each hands it to the stage's thread; `last_tick`: PRESENT's last submission that uses it.
	void Start();                                                                  // the program
	void Open(vk::Extent2D extent, Protocol::Encoding encoding, uint64_t last_tick); // a context for such frames, in place of the one there is
	// For the answer to the frame that PRESENT asked for last, which is late. `frame`: the timeline's value of the generated frame that nobody will
	// show, if one was asked for: the next input may be written only when the program is done with the last ones.
	void AwaitAnswer(std::optional<uint64_t> frame);
	void End(uint64_t last_tick);                                                  // of everything. Also when it is not Ready. The last call

	// ---- PRESENT, while it is Ready
	[[nodiscard]] bool IsFor(vk::Extent2D extent, Protocol::Encoding encoding) const {
		return m_context.IsOpen() && extent == m_extent && encoding == m_encoding;
	}
	void RecordIn(VkCommandBuffer command, VkImageView real, uint32_t input, bool linear);
	void RecordOut(VkCommandBuffer command, VkImageView shown, bool linear);
	Channel&    Context() { return m_context; }
	Timeline&   Shared() { return m_timeline; }
	LatencyLog& Latency() { return m_latency; }

private:
	static constexpr size_t kOutput = 2; // of m_images; before it the inputs A and B

	// The errands' steps. True: that one is over.
	bool StepStart();
	bool StepOpen(vk::Extent2D extent, Protocol::Encoding encoding);
	bool StepClose(uint64_t last_tick);
	bool StepAwait(const std::optional<uint64_t>& frame, bool* answered);

	// For the program, kReplySeconds from BeginWait on. The time once more, but only once, where the machine stood still for most of it (`patient`).
	void               BeginWait();
	[[nodiscard]] bool WaitGoesOn();
	bool StepEnd(uint64_t last_tick);

	void        LeaveContext(); // the program has not closed its end, and nobody waits for it
	void        Gone(const std::string& why, Ended how = Ended::ForGood); // the watch's thread: it has ended, or is stuck. Nothing may wait for it any longer
	std::string Prepare(); // empty: what the program needs of Kyty is there; else what is not
	const char* MakeContext(vk::Extent2D extent, Protocol::Encoding encoding); // null: made, and the program asked to open it
	bool        IsOver(const std::string& why); // an errand that failed
	bool        HandBack();                     // ... that did what it was for

	Libs::Graphics::GraphicContext&   m_graphics;
	Libs::Graphics::CommandScheduler& m_scheduler;
	Errands&                          m_errands;
	const ProgramSettings             m_settings;
	const VkDevice                    m_device = static_cast<VkDevice>(m_graphics.device);

	std::atomic<bool> m_ready {false};   // PRESENT has it
	enum class Over : uint8_t { No, Failed, Late, Refused };
	std::atomic<Over> m_end {Over::No}; // the first one that is told
	std::atomic<bool> m_leaving {false}; // PRESENT has let go of it: what is under way is not worth going on with

	VulkanFunctions            m_vk;
	CopyPass                   m_copy;
	Channel                    m_context; // one at a time, made anew only when the frames' size or encoding changes
	std::array<SharedImage, 3> m_images;
	Timeline                   m_timeline {m_vk, m_device};
	vk::Extent2D               m_extent {};
	Protocol::Encoding         m_encoding {};
	LatencyLog                 m_latency;

	bool                m_prepared = false, m_closing = false; // how far the steps are
	HostProcess::GpuIds m_gpu {};
	double              m_until = 0; // for the program's answer
	// Of BeginWait's. (PRESENT begins one before it hands the program over; from then on it is the stage's thread's.)
	Common::StandstillWatch m_still;
	double              m_next_look = 0;
	bool                m_once_more = false; // it has had it

	HostProcess m_host {m_settings}; // the last: its watch uses what is above, and ends with it
};

} // namespace Picture::FrameGen::Mako
