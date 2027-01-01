#include "graphics/presentation/headsetAppLink.h"

#include "common/logging/log.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/presentation/headsetGamepad.h"
#include "graphics/presentation/headsetImages.h"
#include "graphics/presentation/headsetLinkHost.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/headsetSource.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/window/presenterFrames.h"
#include "libs/audioHeadphones.h"
#include "libs/audioTap.h"
#include "libs/hmd2Picture.h"
#include "libs/padPorts.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fmt/format.h>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Libs::Vr {

namespace {

using namespace Libs::Graphics;

struct Staging {
	VulkanImage image;
	uint64_t    tick = 0;
	HeadReading drawn_for;
	// What of the image is shown, whether that is one flat picture, and the tables of squeezed eyes.
	uint32_t                                  width = 0, height = 0; // 0: black
	bool                                      flat  = false;
	std::shared_ptr<const Hmd2::SpreadTables> tables;
};

struct State {
	GraphicContext*             graphics = nullptr;
	std::unique_ptr<Link::Host> link;
	std::thread                 thread; // LinkMain
	std::atomic_bool            open {false};
	std::atomic_bool            there {false}; // an app is

	std::mutex              mutex;
	Staging                 staging[HEADSET_IMAGES];
	int                     latest    = -1;
	int                     held      = -1;
	MasterSemaphore*        semaphore = nullptr;
	std::condition_variable queued;        // a new `latest` or `wanted`, under `mutex`
	bool                    blank = false; // tell the app to show nothing, under `mutex`
	vk::Extent2D            wanted;        // the size the title's pictures need, when the images are too small

	std::atomic_bool shaken {false}; // the controllers shake otherwise

	std::mutex   status_mutex;
	HeadsetFacts facts;
	std::string  why; // the link that was asked for is not open

	// Kyty's menu in that headset.
	std::atomic_bool                overlay_open {false}; // there is an `overlay`
	std::mutex                      overlay_mutex;
	std::shared_ptr<HeadsetOverlay> overlay; // while an app is there
};

State g;

class App final: public HeadsetSource {
public:
	void Picture(CommandBuffer& command, Presenter::Frame* frame, bool flat, const DrawnFor& drawn) override;
	void NoPictures() override {
		{
			std::lock_guard lock(g.mutex);
			g.latest = -1; // (what is queued already is not sent any more)
			g.blank  = true;
		}
		g.queued.notify_all();
	}
	void Shaken() override {
		g.shaken = true;
		g.shaken.notify_one();
	}
	std::shared_ptr<HeadsetOverlay> Overlay() override {
		if (!g.overlay_open) {
			return nullptr;
		}
		std::lock_guard lock(g.overlay_mutex);
		return g.overlay;
	}
};
App g_source;

bool HasTheTitle() {
	std::lock_guard lock(g.status_mutex);
	return g.there && HeadsetCame(g_source, g.facts);
}

// Holds the newest picture that was not sent yet; -1 when none came within a while.
int HoldLatest(uint64_t sent) {
	std::unique_lock lock(g.mutex);
	const auto       fresh = [&] { return g.latest >= 0 && g.staging[g.latest].tick != sent; };
	if (!g.queued.wait_for(lock, std::chrono::milliseconds(100), [&] { return !g.there || g.wanted.width != 0 || fresh(); }) || !g.there || !fresh()) {
		return -1;
	}
	g.held = g.latest;
	return g.held;
}

// Waits until the GPU has done everything up to `tick`. False when it does not get there: the title may be ending.
bool WaitForTick(uint64_t tick) {
	auto* semaphore = [] {
		std::lock_guard lock(g.mutex);
		return g.semaphore;
	}();
	for (int i = 0; i < 20000 && g.open; i++) {
		semaphore->Refresh();
		if (semaphore->IsFree(tick)) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::microseconds(100));
	}
	return false;
}

// The link's buttons are taken as they are (GotState).
static_assert(std::array<uint32_t, 12> {VR_BUTTON_A, VR_BUTTON_B, VR_BUTTON_X, VR_BUTTON_Y, VR_BUTTON_UP, VR_BUTTON_DOWN, VR_BUTTON_LEFT, VR_BUTTON_RIGHT, VR_BUTTON_BUMPER, VR_BUTTON_MENU,
                                        VR_BUTTON_VIEW, VR_BUTTON_STICK} ==
              std::array<uint32_t, 12> {Link::HAND_A, Link::HAND_B, Link::HAND_X, Link::HAND_Y, Link::HAND_UP, Link::HAND_DOWN, Link::HAND_LEFT, Link::HAND_RIGHT, Link::HAND_BUMPER, Link::HAND_MENU,
                                        Link::HAND_VIEW, Link::HAND_STICK});

void GotState(const Link::State& s) {
	const auto pose = [](const Link::Pose& p) {
		return VrPose {p.valid != 0, {p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]}, {p.position[0], p.position[1], p.position[2]}};
	};
	const auto&     o        = s.optics;
	const float     left[4]  = {o.out, o.in, o.top, o.bottom};
	const float     right[4] = {o.in, o.out, o.top, o.bottom};
	if (!HasTheTitle()) {
		return;
	}
	auto&           shared = Shared();
	std::lock_guard lock(shared.input_mutex);
	shared.state_ms        = HeadsetNowMs();
	shared.head            = pose(s.head);
	shared.origin_in_stage = pose(s.origin_in_stage);
	shared.gaze            = {s.gaze_valid != 0, {s.gaze[0], s.gaze[1], s.gaze[2]}};
	shared.state           = s.sequence;
	shared.worn            = s.worn != 0;
	for (int i = 0; i < 2; i++) {
		const auto& h = s.hands[i];
		auto&       c = shared.input[i];
		c             = {};
		c.connected   = h.connected != 0;
		c.pose        = pose(h.pose);
		c.trigger     = h.trigger;
		c.squeeze     = (h.buttons & Link::HAND_BUMPER) != 0 ? 1.0f : h.squeeze;
		c.stick_x     = h.stick_x;
		c.stick_y     = h.stick_y;
		c.stick_click = (h.buttons & Link::HAND_STICK) != 0;
		c.buttons     = h.buttons;
		c.has         = h.has;
	}
	shared.come_back.Step(shared.input); // (it is not new after a gap in the link: a throttle held through it is still held)
	SenseButtons(shared.input);
	shared.input[0].at_ms = shared.input[1].at_ms = shared.clock.Step(shared.state_ms);
	shared.motion.Step(shared.state, shared.state_ms, shared.head, shared.input, shared.origin_in_stage);
	Controller::g_headset_vibration_port.store(shared.input[0].connected || shared.input[1].connected, std::memory_order_relaxed);
	(void)CombineEyes(left, right, o.eye_offset_m * 2.0f, shared.optics);
}

// No commands are recorded into the link's images from here on (the caller sees to that), and those recorded before have been carried out. False when the
// GPU does not get there. Under no lock.
bool LinkImagesAtRest() {
	uint64_t last = 0;
	{
		std::lock_guard lock(g.mutex);
		g.latest = -1;
		for (const auto& slot: g.staging) {
			last = std::max(last, slot.tick);
		}
	}
	return last == 0 || WaitForTick(last);
}

// Images large enough for what the title shows.
bool LinkImages(VulkanImage* const (&slots)[Link::Host::SLOTS]) {
	vk::Extent2D size;
	{
		std::lock_guard lock(g.mutex); // (nothing is recorded into them while `wanted` is set)
		size = {std::max(g.wanted.width, slots[0]->image != nullptr ? slots[0]->extent.width : 0u), std::max(g.wanted.height, slots[0]->image != nullptr ? slots[0]->extent.height : 0u)};
	}
	if (!LinkImagesAtRest() || !g.link->MakeImages(size.width, size.height, slots)) {
		return false;
	}
	std::lock_guard lock(g.mutex);
	g.wanted = {};
	return true;
}

// The tables of both eyes as the link carries them.
std::vector<uint16_t> LinkTables(const Hmd2::SpreadTables& t) {
	std::vector<uint16_t> out;
	out.reserve(2 * (t.columns[0].size() + t.rows[0].size()));
	for (size_t eye = 0; eye < 2; eye++) {
		for (const auto* table: {&t.columns[eye], &t.rows[eye]}) {
			for (const float v: *table) {
				out.push_back(static_cast<uint16_t>(v * 65535.0f + 0.5f));
			}
		}
	}
	return out;
}

// The machine's sound on its way to the app: the audio thread leaves it here and must not wait for the network.
class SoundSender {
public:
	SoundSender() {
		m_thread = std::thread([this] { Main(); });
		Audio::Tap::Listen([this](std::span<const float> stereo, int rate, int) { return Take(stereo, rate); });
	}
	~SoundSender() {
		Audio::Tap::Stop();
		Audio::Headphones::SetHeadset(false);
		{
			std::lock_guard lock(m_mutex);
			m_run = false;
		}
		m_more.notify_all();
		m_thread.join();
		LOGF("headset link: %llu ms of sound sent, %llu pieces left out\n", static_cast<unsigned long long>(m_sent_ms), static_cast<unsigned long long>(m_left_out));
	}
	SoundSender(const SoundSender&)            = delete;
	SoundSender& operator=(const SoundSender&) = delete;

private:
	struct Piece {
		uint32_t             rate = 0;
		std::vector<int16_t> stereo;
	};
	// Audio thread. The headset gets the sound while the title is in it.
	bool Take(std::span<const float> stereo, int rate) {
		if (HeadsetNow() != HeadsetState::Worn || stereo.size() / 2 > Link::MAX_SOUND_FRAMES) {
			return false;
		}
		Piece piece;
		piece.rate = static_cast<uint32_t>(rate);
		piece.stereo.resize(stereo.size());
		std::transform(stereo.begin(), stereo.end(), piece.stereo.begin(), [](float v) { return static_cast<int16_t>(std::lround(v * 32767.0f)); });
		{
			std::lock_guard lock(m_mutex);
			if (m_pieces.size() >= MOST) {
				m_pieces.pop_front(); // the network is behind: old sound is worth nothing
				m_left_out++;
			}
			m_pieces.push_back(std::move(piece));
		}
		m_more.notify_one();
		return true;
	}
	void Main() {
		std::unique_lock lock(m_mutex);
		while (true) {
			m_more.wait(lock, [this] { return !m_run || !m_pieces.empty(); });
			if (!m_run) {
				return;
			}
			const Piece piece = std::move(m_pieces.front());
			m_pieces.pop_front();
			lock.unlock();
			const bool ok = g.link->SendSound(piece.rate, piece.stereo); // (a lost connection is noticed by the pictures' side)
			lock.lock();
			m_sent_ms += ok ? piece.stereo.size() * 500 / piece.rate : 0;
		}
	}
	static constexpr size_t MOST = 16; // pieces: a tenth to a third of a second
	std::thread             m_thread;
	std::mutex              m_mutex;
	std::condition_variable m_more;
	std::deque<Piece>       m_pieces;
	bool                    m_run      = true;
	uint64_t                m_sent_ms  = 0;
	uint64_t                m_left_out = 0;
};

// Sends how the controllers shake: at each piece of the title's haptic sound (about 190 a second), when its motors change, and twice a second as a
// sign of life, by which the app sees that the emulator is there.
class ShakeSender {
public:
	ShakeSender(): m_thread([this] { Main(); }) {}
	~ShakeSender() {
		m_run    = false;
		g.shaken = true;
		g.shaken.notify_all();
		m_thread.join();
	}
	ShakeSender(const ShakeSender&)            = delete;
	ShakeSender& operator=(const ShakeSender&) = delete;
	// A look at the motors, which come without a sign of their own.
	static void Look() {
		g.shaken = true;
		g.shaken.notify_one();
	}

private:
	void Main() {
		Link::Vibrate last;
		uint64_t      last_ms = 0;
		while (true) {
			g.shaken.wait(false);
			g.shaken = false;
			if (!m_run) {
				return;
			}
			const auto          shake = ControllersShake(g_source);
			const Link::Vibrate now {shake.left, shake.right, shake.left_hz, shake.right_hz};
			if (std::memcmp(&now, &last, sizeof(now)) != 0 || HeadsetNowMs() - last_ms > 500) {
				last    = now;
				last_ms = HeadsetNowMs();
				(void)g.link->SendVibrate(now); // (a lost connection is noticed by the pictures' side)
			}
		}
	}
	std::atomic_bool m_run {true};
	std::thread      m_thread; // last: it uses what stands above
};

// The headset of an app on another machine: its state comes in on a thread of its own, the pictures go out here, always
// the newest. Between two apps the title sees no headset tracking, as without a runtime.
void LinkMain() {
	VulkanImage* const slots[Link::Host::SLOTS] = {&g.staging[0].image, &g.staging[1].image, &g.staging[2].image};
	static_assert(Link::Host::SLOTS == HEADSET_IMAGES);
	while (g.open) {
		Link::Hello hello;
		if (!g.link->Accept(hello, g.open)) {
			break;
		}
		{
			std::lock_guard lock(g.mutex);
			g.latest  = -1;
			g.held    = -1;
			g.blank   = false;
		}
		const std::string name = LinkAppName(hello.name); // (it goes into the log and the menu)
		{
			std::lock_guard lock(g.status_mutex);
			g.facts = {.name = name, .eye = {}, .says_worn = true, .vibrates = true, .spreads_out = true};
		}
		g.there = true;
		(void)HasTheTitle();
		g_link_revision++;
		Log::WriteToConsoleAndLog(fmt::format("headset link: '{}' connected, shows {}x{} an eye, {:.2f} bits a pixel and at most {} bytes a picture\n", name, hello.eye_width,
		                                      hello.eye_height, hello.bits_per_pixel, hello.picture_bytes));
		std::atomic_bool there {true};
		bool             pause = false;
		std::thread      listener([&] {
            g.link->Listen([](const Link::State& s) {
                GotState(s);
                StepHeadsetGamepad();
            });
            there = false;
        });
		std::optional<SoundSender> sound;
		if (hello.sound != 0) {
			sound.emplace();
		}
		uint64_t      sent = 0, number = 0;
		std::optional<ShakeSender> shake;
		shake.emplace();
		if (HeadsetHasMenu()) {
			std::lock_guard lock(g.overlay_mutex);
			g.overlay      = std::make_shared<HeadsetOverlay>(*g.graphics, *g.link);
			g.overlay_open = true;
		}
		float    sum = 0.0f, most = 0.0f;
		while (there && g.open) {
			bool too_small = false;
			{
				std::lock_guard lock(g.mutex);
				too_small = g.wanted.width != 0;
			}
			if (too_small) {
				const bool  made = LinkImages(slots);
				std::string was;
				{
					std::lock_guard lock(g.status_mutex);
					was = std::exchange(g.why, made ? "" : "No GPU or memory");
				}
				if (made != was.empty()) { // not as before
					g_link_revision++;
				}
				if (!made) {
					if (was.empty()) { // (once: the app comes again and again)
						Log::WriteToConsoleAndLog("headset link: nothing to code the title's pictures with, or no memory for them; tried again every 5 s\n");
					}
					pause = true;
					break;
				}
			}
			if (sound) { // (a title that asks is told headphones)
				const bool worn = HeadsetNow() == HeadsetState::Worn;
				if (worn != Audio::Headphones::g_headset) {
					Audio::Headphones::SetHeadset(worn);
				}
			}
			if (std::strcmp(hello.name, "test") != 0) { // (a made-up headset's are not kept)
				KeepLenses();
			}
			ShakeSender::Look();
			StepHeadsetGamepad();
			const bool ready = g.link->WaitReceived(number);
			bool       blank = false;
			if (ready) {
				std::lock_guard lock(g.mutex);
				blank = std::exchange(g.blank, false);
			}
			if (blank) {
				Link::Picture nothing;
				nothing.number = ++number;
				if (!g.link->Send(0, nothing, {}, 0)) {
					break;
				}
				continue;
			}
			const int index = ready ? HoldLatest(sent) : -1;
			if (index < 0) {
				continue;
			}
			const auto&   slot = g.staging[index];
			const auto& [h, o, state, motion] = slot.drawn_for;
			Link::Picture picture;
			picture.number = ++number;
			picture.state  = state;
			picture.head   = {h.valid ? 1u : 0u, {h.orientation[0], h.orientation[1], h.orientation[2], h.orientation[3]}, {h.position[0], h.position[1], h.position[2]}};
			picture.optics = {o.out, o.in, o.top, o.bottom, o.eye_offset_m};
			(slot.flat ? picture.flat_width : picture.eye_width)   = slot.flat ? slot.width : slot.width / 2;
			(slot.flat ? picture.flat_height : picture.eye_height) = slot.height;
			std::vector<uint16_t> tables;
			if (slot.tables != nullptr && !slot.flat) {
				tables          = LinkTables(*slot.tables);
				picture.columns = static_cast<uint32_t>(slot.tables->columns[0].size());
				picture.rows    = static_cast<uint32_t>(slot.tables->rows[0].size());
			}
			const auto bytes = static_cast<uint32_t>(std::min<double>(hello.picture_bytes, static_cast<double>(slot.width) * slot.height * hello.bits_per_pixel / 8.0)) & ~3u;
			const bool ok  = WaitForTick(slot.tick) && g.link->Send(index, picture, tables, slot.width != 0 ? std::max(bytes, 16384u) : 0u);
			sent           = slot.tick;
			sum += picture.encode_ms;
			most = std::max(most, picture.encode_ms);
			if (number % 3600 == 0) {
				LOGF("headset link: %llu pictures sent, coding takes %.2f ms on average, %.2f at most\n", static_cast<unsigned long long>(number),
				     static_cast<double>(sum / 3600.0f), static_cast<double>(most));
				sum = most = 0.0f;
			}
			std::lock_guard lock(g.mutex);
			g.held = -1;
			if (!ok) {
				break;
			}
		}
		g.link->Hang();
		if (const auto overlay = [] {
			    std::lock_guard lock(g.overlay_mutex);
			    g.overlay_open = false;
			    return std::exchange(g.overlay, nullptr);
		    }();
		    overlay != nullptr) {
			overlay->Stop();
		}
		sound.reset();
		shake.reset();
		listener.join();
		{
			std::lock_guard lock(g.mutex);
			g.there  = false;
			g.wanted = {};
		}
		HeadsetGone(g_source);
		g_link_revision++;
		Log::WriteToConsoleAndLog(fmt::format("headset link: the app is gone after {} pictures\n", number));
		// The codec and its images are only there for an app. (`there` is off: nothing is recorded into them.) When the GPU does not get through what was
		// recorded they stay, for the next app or the end.
		if (LinkImagesAtRest()) {
			g.link->Close(slots);
		}
		for (int i = 0; i < 50 && pause && g.open; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}
}

// The next picture for the app, pixel for pixel; without a frame it is black.
void App::Picture(CommandBuffer& command, Presenter::Frame* frame, bool flat, const DrawnFor& drawn) {
	std::lock_guard lock(g.mutex);
	if (!g.there) {
		return;
	}
	const VulkanImage* const source = frame != nullptr ? &frame->image : nullptr;
	// The image has to hold the title's picture as it is.
	const vk::Extent2D need  = source != nullptr ? vk::Extent2D {(source->extent.width + 3u) & ~3u, (source->extent.height + 1u) & ~1u} : vk::Extent2D {256, 256};
	const auto&        first = g.staging[0].image;
	if (need.width > 2 * Link::MAX_EYE_SIZE || need.height > Link::MAX_EYE_SIZE) {
		return;
	}
	if (g.wanted.width != 0 || first.image == nullptr || first.extent.width < need.width || first.extent.height < need.height) {
		g.wanted = {std::max(g.wanted.width, need.width), std::max(g.wanted.height, need.height)};
		g.queued.notify_all();
		return; // (this picture is not sent; the next ones are, once there are images)
	}
	const int  index      = FreeImage(g.held, g.latest);
	auto&      slot       = g.staging[index];
	const auto vk_command = command.Handle();
	slot.drawn_for        = drawn.reading;
	slot.flat             = flat || source == nullptr;
	slot.width            = source != nullptr ? source->extent.width : 0;
	slot.height           = source != nullptr ? source->extent.height : 0;
	slot.tables           = drawn.tables;
	Barrier(vk_command, slot.image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal, 1, TRANSFER, TRANSFER_WRITE);
	ClearBlack(vk_command, slot.image.image);
	if (source != nullptr) {
		const auto blit = BlitInto(source->extent, {}, {static_cast<int32_t>(source->extent.width), static_cast<int32_t>(source->extent.height), 1});
		vk_command.blitImage(source->image, vk::ImageLayout::eTransferSrcOptimal, slot.image.image, vk::ImageLayout::eTransferDstOptimal, 1, &blit, vk::Filter::eLinear);
	}
	// Handed over to the codec's device.
	Barrier(vk_command, slot.image.image, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral, 1, TRANSFER_WRITE, NO_ACCESS, g.graphics->queue_family, VK_QUEUE_FAMILY_EXTERNAL);
	auto& scheduler = command.GetContext().GetCommandScheduler();
	slot.tick       = scheduler.CurrentTick();
	g.semaphore     = &scheduler.GetMasterSemaphore();
	g.latest        = index;
	g.queued.notify_all();
}

LinkPort AskedLink() {
	return LinkPortFrom(std::getenv("KYTY_VR_LINK"));
}

} // namespace

namespace AppLink {

bool Asked() {
	return !Libs::Link::On() && AskedLink().asked;
}

void SayLeftOut() {
	if (Libs::Link::On() && AskedLink().asked) {
		Log::WriteToConsoleAndLog(fmt::format("headset link: off: KytyLink is on, and only one of the two runs: KYTY_VR_LINK={} is left out\n", std::getenv("KYTY_VR_LINK")));
	}
}

void Start(GraphicContext& graphics) {
	const auto  port = AskedLink().port;
	std::string why  = fmt::format("KYTY_VR_LINK={} is no port", std::getenv("KYTY_VR_LINK"));
	if (port != 0) {
		g.link = Link::Host::Open(graphics, port, why);
	}
	g_link_revision++;
	if (g.link == nullptr) {
		Log::WriteToConsoleAndLog(fmt::format("headset link: off: {}\n", why));
		std::lock_guard lock(g.status_mutex);
		g.why = why;
		return;
	}
	Log::WriteToConsoleAndLog(fmt::format("headset link: waiting for a headset app on 127.0.0.1:{}\n", port));
	g.graphics = &graphics;
	g.open     = true;
	g.thread   = std::thread(LinkMain);
}

void Stop() {
	if (g.link == nullptr) {
		return;
	}
	g.open  = false;
	g.there = false;
	g.link->Hang();
	g.queued.notify_all();
	g.thread.join();
	g.graphics->WaitIdle();
	g.link->Close({&g.staging[0].image, &g.staging[1].image, &g.staging[2].image});
	g.link.reset();
	g.graphics = nullptr;
}

LinkStatus Status() {
	std::lock_guard lock(g.status_mutex);
	if (g.link == nullptr || !g.why.empty()) {
		return {LinkStatus::Kind::NotRunning, g.why};
	}
	return g.there ? LinkStatus {LinkStatus::Kind::Connected, g.facts.name} : LinkStatus {LinkStatus::Kind::Ready, {}};
}

} // namespace AppLink

} // namespace Libs::Vr
