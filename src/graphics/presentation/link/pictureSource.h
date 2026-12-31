#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTURESOURCE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTURESOURCE_H_

#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/link/coder.h"
#include "graphics/presentation/link/dueTimes.h"
#include "graphics/presentation/link/pictureCompute.h"
#include "graphics/presentation/link/picturePass.h"
#include "graphics/presentation/link/settings.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/sizes.h"
#include "graphics/presentation/presenter.h"
#include "session/hostSession.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Libs::Graphics {
class CommandScheduler;
class MasterSemaphore;
class PostFxPass;
} // namespace Libs::Graphics

namespace Libs::Link {

// The title's pictures on their way to the app: the finished one, as the TV gets it but without Kyty's overlay, or both eyes of a title in VR. A picture in HDR stays so for
// an app whose screen shows it. The colour may change at any time, with the title or with the app's screen; each picture says its own. The threads that
// draw record one more pass, into one of three images here, and never wait; the app's thread takes the newest picture that is ready, codes it and gives it to the
// session. Nothing of it is there without an app.
class PictureSource {
public:
	PictureSource(Graphics::GraphicContext& graphics, KytyLink::HostSession& session, const Settings& settings);
	~PictureSource();
	KYTY_CLASS_NO_COPY(PictureSource);

	// Present thread and GPU thread, under the presenter's lock: the main port's frame and what the title lays over it, with the scheduler that `command`
	// is submitted by. The same frame again does nothing.
	// Without the graphics queue only a picture alone, and only while ByPass says so: another one is not taken.
	void Screen(Graphics::CommandBuffer& command, Graphics::CommandScheduler& scheduler, Graphics::Presenter::Frame& main, const Graphics::Presenter::Layer& over, Comes how);
	void Shown(uint64_t serial, double at);
	// GPU thread, while the title has the app's headset: a flip of the headset's port, `frame` null for a black one.
	void Eyes(Graphics::CommandBuffer& command, Graphics::Presenter::Frame* frame, bool flat, const Vr::DrawnFor& drawn);
	// The title has left the headset: the app is shown the TV's picture.
	void NoEyes();

	// An app is there that is shown the TV's picture, so that every flip has to come by Screen.
	[[nodiscard]] bool TakesScreen() const { return m_open.load(std::memory_order_relaxed) && !EyesNow(); }
	// A screen's picture with nothing laid over it needs no draws: Screen makes it by a compute pass, on whichever queue it is recorded for.
	[[nodiscard]] bool ByPass() const { return m_by_pass.load(std::memory_order_relaxed); }
	// Of all of these there were: also after the last one has gone, for the line at the title's end.
	[[nodiscard]] static ScreenWays Ways() { return {s_by_pass.load(std::memory_order_relaxed), s_drawn.load(std::memory_order_relaxed), s_refused.load(std::memory_order_relaxed)}; }
	// It has not got the one that is there: nothing has been flipped since it came, or for a while.
	[[nodiscard]] bool AsksForScreen() const;

	// The app's thread. Open, then Serve again and again, and Close.
	void Open(uint32_t connection, const KytyLink::AppCan& app, const KytyLink::Agreement& agreed);
	enum class Served : uint8_t { Yes, Nothing, CannotCode, NoRoom }; // the last two with `why`: there will be no pictures for this app
	Served Serve(std::string& why);
	void   Close();
	// After the last Close, before the device goes.
	void End();
	// The title's last picture was SDR, or it is in a headset. False also before its first one: it asks for the screen's values at its start.
	[[nodiscard]] bool TitleIsSdr() const { return m_title_sdr.load(std::memory_order_relaxed); }
	// What is offered has changed: the session is told. Not with m_mutex or m_offer_mutex.
	void Say();
	// Any thread: Serve returns soon.
	void Wake();
	// The app wants its pictures otherwise: a title that stands still is to be drawn once more.
	void Refresh();

	// Pictures that were to go out and that the coder did not get to, or could not code. Any thread.
	struct Missed {
		uint32_t last_second = 0;
		uint64_t in_all      = 0; // since the app came
	};
	[[nodiscard]] Missed Uncoded() const { return {m_missed_lately.load(std::memory_order_relaxed), m_missed.load(std::memory_order_relaxed)}; }

	// What the title gives now, for the session's begin.
	[[nodiscard]] KytyLink::HostOffer Offer();

private:
	struct Slot {
		Graphics::VulkanImage           image;
		vk::ImageView                   view;
		Graphics::MasterSemaphore*      semaphore = nullptr;
		uint64_t                        tick      = 0;
		uint64_t                        ready_us  = 0; // recorded, or when the GPU had drawn it if the coder waited for that
		bool                            hold      = false; // it waits for Shown
		uint64_t                        serial    = 0;     // Frame::serial of a screen's; 0: a headset's
		KytyLink::PictureWanted         wanted;
		KytyLink::PictureFacts          facts;
		std::vector<uint16_t>           tables;
	};

	// What images are made for.
	struct Kind {
		Size size;
		bool hdr  = false;
		bool fine = false; // SDR with 10 bits a colour
		bool full = false; // coded in 4:4:4

		bool operator==(const Kind&) const = default;
	};

	[[nodiscard]] bool EyesNow() const;
	Slot*              Take(const KytyLink::PictureWanted& wanted, bool fine, Graphics::MasterSemaphore& semaphore);
	void               Begin(vk::CommandBuffer command, Slot& slot, bool by_pass = false);
	void               Finish(vk::CommandBuffer command, Slot& slot, Graphics::CommandScheduler& scheduler, bool by_pass = false);
	void               NotSent(uint64_t number, const char* why) const; // for FKAT's lines (framegen/paceLog.h, X)
	bool               Rest(); // nothing uses the images any more
	Served             MakeImages(const Kind& kind, std::string& why);
	void               NoFullColour(const char* why); // for this app: it gets 4:2:0
	void               FreeViews();
	[[nodiscard]] bool MayGo() const { return !m_waiting.IsEmpty() && !m_slots[static_cast<size_t>(m_waiting.First())].hold; } // under m_mutex: the first one waits for no display
	bool               WaitFor(Graphics::MasterSemaphore& semaphore, uint64_t tick) const;
	[[nodiscard]] Coder::Images Images();

	static inline std::atomic<uint64_t> s_by_pass {0}, s_drawn {0}, s_refused {0};

	Graphics::GraphicContext& m_graphics;
	KytyLink::HostSession&    m_session;
	const Settings&           m_settings;

	std::atomic_bool      m_open {false};
	std::atomic_bool      m_by_pass {false}; // m_compute is there
	std::atomic_bool      m_two_eyes {false}; // the app can show them
	std::atomic_bool      m_title_sdr {false};
	FrameWish             m_ask;
	std::atomic<uint64_t> m_eyes_at {0};   // when the title gave the last picture for a headset

	std::mutex  m_say_mutex;   // from the copy of an offer until the session has it: several threads say one, and the last to say it has the newest. Before m_offer_mutex
	std::mutex  m_offer_mutex; // for these
	Size        m_screen {1920, 1080};
	bool        m_screen_hdr = false; // it is PQ
	Size        m_eyes;
	uint32_t    m_rate  = 60000;
	MostSize    m_most; // for want of memory
	bool        m_no_full = false; // the same: no 4:4:4, before the size gives way

	PictureRate m_screen_rate; // Screen's alone
	uint64_t    m_screen_seen = 0;
	PictureRate m_eyes_rate; // Eyes' alone

	std::mutex              m_mutex; // the slots and what follows. The threads that draw hold it while they record, the app's thread for a moment only
	std::condition_variable m_news;
	std::array<Slot, Coder::SLOTS>          m_slots;
	std::unique_ptr<PicturePass>            m_pass;
	std::unique_ptr<PictureCompute>         m_compute; // KYTY_KYTYLINK_PASS, while an app is there; null: all is drawn
	std::unique_ptr<Graphics::PostFxPass>   m_postfx; // from the first picture that needs it
	bool                                    m_effects = true; // false: there is no memory for it, and this app's pictures go without
	Waiting<Coder::SLOTS>   m_waiting; // for the coder
	std::atomic<bool>       m_holds = false; // one of them waits for Shown
	std::atomic<bool>       m_tells_due = false; // the app asks when its pictures are due
	DueTimes                m_due;
	int                     m_held   = -1;
	Kind                    m_made;      // the images
	Kind                    m_need;      // others are wanted
	Kind                    m_refused;   // there was no memory for these
	bool                    m_no_fine = false; // nor for 10 bits a colour: this app gets 8
	uint64_t                m_screen_done = 0; // Frame::serial of the last one that was taken
	uint64_t                m_screen_asked = 0; // and of the last one that was offered
	uint64_t                m_number = 0;
	bool                    m_wake   = false;

	// The app's thread.
	Coder    m_coder;
	uint32_t m_connection = 0;
	uint32_t m_failed     = 0; // pictures in a row that could not be coded
	bool     m_told       = false; // that one was not taken
	uint64_t m_sent_at    = 0;
	uint64_t m_coded = 0, m_code_us = 0, m_code_most_us = 0, m_wait_us = 0;
	uint64_t m_missed_from = 0, m_missed_before = 0; // of the second that runs

	std::atomic<uint64_t> m_missed {0};
	std::atomic<uint32_t> m_missed_lately {0};
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTURESOURCE_H_
