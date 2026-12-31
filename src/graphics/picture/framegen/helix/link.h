// HelixSR's frame generation in its program (the upscalers' helper in its other mode, under Wine): what Kyty shares with it and says to it. PRESENT has it while it is Ready; the start, a
// change of the frames' size and the end are errands of the stage's thread.
//
// The program owns the shared images. One timeline semaphore of Kyty's orders the work: PRESENT's submission signals `input` when a frame's images are written, a
// thread here waits for that, has the program make the picture, and signals `input` + 1. It signals that also when the program has failed or gone, so that
// no submission waits for ever: the one picture that was being waited for then shows what its image held before.
#pragma once
#include "common/childLauncher.h"
#include "common/standstill.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/helix/settings.h"
#include "graphics/picture/framegen/helix/wire.h"
#include "graphics/picture/framegen/mako/copyPass.h"
#include "graphics/picture/framegen/mako/sharedImage.h"
#include "graphics/picture/framegen/mako/vulkanFunctions.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Helix {

class Link final: public std::enable_shared_from_this<Link> {
public:
	struct Kind { // of frames, for which the program is started
		vk::Extent2D extent {}, planes {};
		bool         hdr = false, ten_bit = false, inverted = false; // ten_bit: A2B10G10R10, with or without PQ
		bool         operator==(const Kind&) const = default;
	};
	Link(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, Settings settings)
	    : m_graphics(graphics), m_scheduler(scheduler), m_errands(errands), m_settings(std::move(settings)) {}

	[[nodiscard]] bool Ready() const { return m_ready.load(std::memory_order_acquire) && !Failed(); }
	[[nodiscard]] bool Failed() const { return m_over.load() != Over::No; }
	[[nodiscard]] Ended HowEnded() const { return m_over.load() == Over::Late ? Ended::Late : Ended::ForGood; } // it has Failed: what that says about another program
	void               Fail(const std::string& why, bool late = false); // any thread; the first one is told and counts

	// ---- PRESENT. `last_tick`: its last submission that uses the images
	void Start();
	void Open(const Kind& kind, uint64_t last_tick);
	void End(uint64_t last_tick); // the last call

	// ---- PRESENT, while it is Ready
	[[nodiscard]] bool               IsFor(const Kind& kind) const { return m_socket && m_kind == kind; }
	[[nodiscard]] vk::Semaphore      Timeline() const { return static_cast<vk::Semaphore>(m_timeline); }
	[[nodiscard]] const Mako::SharedImage& Image(Wire::Image image) const { return m_images[image]; }
	const Mako::CopyPass&            Copies() const { return m_copy; }
	VkResult                         Await(uint64_t value); // on the CPU, until the timeline has it: also after a failure it gets there, but for a lost device
	[[nodiscard]] bool               Reached(uint64_t value) const; // the timeline has it, or never will: the device is lost
	void                             Ask(uint64_t input, const Wire::Frame& frame); // the submission that signals `input` has been made

private:
	enum class At : uint8_t { Spawn, Connect, Answer };
	enum class Over : uint8_t { No, Late, Failed };
	struct Job {
		uint64_t    input;
		Wire::Frame frame;
	};
	// The errands' steps. True: that one is over.
	bool StepStart();
	bool StepOpen(const Kind& kind);
	bool StepClose(uint64_t last_tick);
	bool StepEnd(uint64_t last_tick);

	bool        IsOver(const std::string& why, bool late = false);
	bool        Spawn(std::string* why);
	bool        Connect(const Kind& kind, std::string* why, bool* late); // false and an empty `why`: not yet
	std::string TakeImages(const Kind& kind);                // the answer is there
	bool        Import(Wire::Image which, const Kind& kind, uint64_t bytes, int fd);

	void Work();
	bool AnswerIsThere();
	bool Make(const Job& job); // one picture, by the program. False: it has Failed
	void Signal(uint64_t value);

	Libs::Graphics::GraphicContext&   m_graphics;
	Libs::Graphics::CommandScheduler& m_scheduler;
	Errands&                          m_errands;
	const Settings                    m_settings;
	const VkDevice                    m_device = static_cast<VkDevice>(m_graphics.device);

	std::atomic<bool> m_ready {false}, m_leaving {false};
	std::atomic<Over> m_over {Over::No};

	Mako::VulkanFunctions                         m_vk;
	Mako::CopyPass                                m_copy {m_vk, m_device};
	std::array<Mako::SharedImage, Wire::kImages>  m_images;
	VkSemaphore                                   m_timeline = VK_NULL_HANDLE;
	Kind                                          m_kind;
	OwnedFd                                       m_socket;
	Common::ChildLauncher::Child                  m_child;
	At                                            m_at    = At::Spawn;
	double                                        m_until = 0;
	bool                                          m_closing = false;

	std::mutex              m_mutex; // of the two below
	std::condition_variable m_more;
	std::deque<Job>         m_jobs;
	bool                    m_stop = false;
	std::thread             m_worker;
	uint64_t                m_made = 0; // the worker's
	bool                    m_told = false;
	Common::StandstillWatch m_still;
};

} // namespace Picture::FrameGen::Helix
