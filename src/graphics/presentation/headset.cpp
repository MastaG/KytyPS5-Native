#include "graphics/presentation/headset.h"

#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "graphics/presentation/headsetAppLink.h"
#include "graphics/presentation/headsetGamepad.h"
#include "graphics/presentation/headsetLenses.h"
#include "graphics/presentation/headsetSource.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/settings.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/openxrHeadset.h"
#include "libs/controller.h"
#include "libs/padPorts.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <mutex>
#include <string>
#include <utility>

namespace Libs::Vr {

namespace {

HeadsetShared               g;
std::atomic<HeadsetSource*> g_source {nullptr}; // that has the title. Changed under g.input_mutex, as the next
HeadsetFacts                g_facts;            // what its headset can do; stays when it is gone, but for the name: the pictures under way are still made for it
std::atomic_bool            g_switched_on {true};
std::atomic_bool            g_title_shows {false}; // TitleShowsInHeadset

uint64_t NowMs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// Under input_mutex. One that says whether it is worn may stop saying anything and still take pictures: after a second it counts as taken off and its
// controllers as put down.
bool HeadsetTalksLocked() {
	return !g_facts.says_worn || NowMs() - g.state_ms < 1000;
}

bool WornLocked() {
	return g_source != nullptr && (!g_facts.says_worn || g.worn) && HeadsetTalksLocked();
}

// KYTY_VR_VIRTUAL=1 (test): --vr alone is a worn headset that nobody has, with player 1's pad as its controllers and the eyes in the window.
bool VirtualHeadset() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_VIRTUAL");
		return e != nullptr && std::strcmp(e, "1") == 0;
	}();
	return on;
}

// One on another machine may come, whose lenses were kept from the last time.
bool AppMayCome() {
	return Libs::Link::On() || AppLink::Asked();
}

} // namespace

// ---- The sources. A further one is named here and nowhere else above.

bool HeadsetMayCome() {
	return AppMayCome() || OpenXr::Asked() || VirtualHeadset();
}

// There is no headset at this machine. When none can come from elsewhere either, the title runs as one that is started without VR.
static void NoneHere() {
	if (!AppMayCome() && !VirtualHeadset()) {
		Config::SetVrEnabled(false);
	}
}

void HeadsetInit() {
	if (Config::VrEnabled() && OpenXr::Asked() && !OpenXr::Find()) {
		NoneHere();
	}
}

void HeadsetExtensions(std::vector<const char*>& out, const std::vector<vk::ExtensionProperties>& available, bool device) {
	OpenXr::Extensions(out, available, device);
}

bool HeadsetGpu(vk::Instance instance, vk::PhysicalDevice& out) {
	return OpenXr::Gpu(instance, out);
}

void HeadsetStart(Graphics::GraphicContext& graphics) {
	if (!Config::VrEnabled()) {
		return; // (KytyLink begins by itself, for every title: window/vulkanWindow.cpp)
	}
	if (!OpenXr::Start(graphics)) {
		NoneHere();
	}
	if (AppLink::Asked()) {
		AppLink::Start(graphics);
	} else {
		AppLink::SayLeftOut();
	}
}

void HeadsetStop() {
	AppLink::Stop();
	OpenXr::Stop();
}

LinkStatus GetLinkStatus() {
	return !Libs::Link::On() && Config::VrEnabled() && AppLink::Asked() ? AppLink::Status() : Libs::Link::Status(); // (which also says that a build has no KytyLink)
}

// ---- For the sources

bool HeadsetCame(HeadsetSource& source, const HeadsetFacts& facts) {
	{
		std::lock_guard lock(g.input_mutex);
		if (g_source != nullptr) {
			return g_source == &source;
		}
		g_facts   = facts;
		g_source  = &source;
		g.running = true;
	}
	g_headset_revision++;
	return true;
}

void HeadsetGone(HeadsetSource& source) {
	{
		std::lock_guard lock(g.input_mutex);
		if (g_source != &source) {
			return;
		}
		g_source  = nullptr;
		g.running = false;
		g_facts.name.clear();
		g.worn      = false;
		g.come_back = {};
		g.input[0] = g.input[1] = {};
		g.hands_kind.clear();
		g.head                  = {};
		g.gaze                  = {};
		g.motion                = {};
		g.shake                 = {}; // (one that comes back must not shake with what the title set before)
		Controller::g_headset_vibration_port.store(false, std::memory_order_relaxed);
	}
	g_headset_revision++;
	StepHeadsetGamepad(); // (lets go of everything)
}

bool HeadsetWorn(const HeadsetSource& source) {
	std::lock_guard lock(g.input_mutex);
	return g_source == &source && WornLocked();
}

bool HeadsetMayLeave() {
	auto* source = g_source.load(); // (never freed)
	return source == nullptr || source->MayLeave();
}

Controller::FarPad::Choice HeadsetChosen() {
	auto* source = g_source.load();
	return source != nullptr ? source->Chosen() : Controller::FarPad::Choice {};
}

void HeadsetNoPlace() {
	if (auto* source = g_source.load(); source != nullptr) {
		source->NoPlace();
	}
}

HeadsetShake::Hands ControllersShake(const HeadsetSource& source) {
	std::lock_guard lock(g.input_mutex);
	return g.shake.Now(g_source == &source && WornLocked(), NowMs());
}

HeadsetShared& Shared() {
	return g;
}

uint64_t HeadsetNowMs() {
	return NowMs();
}

static std::string LensesPath() {
	const char* config = std::getenv("XDG_CONFIG_HOME");
	const char* home   = std::getenv("HOME");
	return (config != nullptr && config[0] != '\0' ? std::string(config) : std::string(home != nullptr ? home : ".") + "/.config") + "/KytyPS5-Native/headset-lenses";
}

// Writes the headset's lenses down when they changed, for a title that asks for them before a headset is there.
void KeepLenses() {
	VrOptics now;
	{
		std::lock_guard lock(g.input_mutex);
		now = g.optics;
	}
	static auto& file = *new LensFile(LensesPath()); // (the link's thread only, which may still run while exit destroys what is static)
	file.Keep(now, NowMs());
}

// ---- For the title, its controllers and the menu

// KYTY_VR_OVERLAY=0 (with KytyLink KYTY_KYTYLINK_MENU=0 as well): Kyty's menu stays on the TV, and with the pads of this machine.
bool HeadsetHasMenu() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_OVERLAY");
		return (e == nullptr || std::strcmp(e, "0") != 0) && (!Libs::Link::On() || Libs::Link::Asked().menu);
	}();
	return on;
}

HeadReading ReadHead() {
	std::lock_guard   lock(g.input_mutex);
	const HeadReading reading {g.running ? g.head : VrPose {}, g.optics, g.state, g.running ? g.motion.Head(HeadsetNowMs()) : VrMotion {}};
	if (reading.pose.valid) {
		g.last_read = reading;
	}
	return reading;
}

// GPU thread: what the picture that is queued now was drawn for. The next one has to say its own.
static DrawnFor TakeDrawnFor() {
	DrawnFor out;
	{
		std::lock_guard lock(g.input_mutex);
		out.reading = ShownFor(g.picture_head, g.last_read, g.picture_drawn);
	}
	out.tables = std::exchange(g.picture_tables, nullptr);
	g.picture_head.reset();
	g.picture_drawn.reset();
	return out;
}

uint32_t Recentred() {
	std::lock_guard lock(g.input_mutex);
	return g.recentred;
}

bool AskToRecentre() {
	auto* source = g_source.load(); // (never freed)
	return source != nullptr && HeadsetNow() == HeadsetState::Worn && source->Recentre();
}

void PictureHead(const std::optional<HeadReading>& head, const std::optional<FieldOfView>& drawn, std::shared_ptr<const Hmd2::SpreadTables> tables) {
	g.picture_head   = head;
	g.picture_drawn  = drawn;
	g.picture_tables = std::move(tables);
}

void ShowInHeadset(Graphics::CommandBuffer& command, Graphics::Presenter::Frame* frame, bool flat) {
	const auto drawn = TakeDrawnFor(); // (whatever becomes of the picture: the next one has its own)
	if (frame != nullptr && g_switched_on) {
		g_title_shows = true;
	}
	if (auto* source = g_source.load(); source != nullptr && g_switched_on) {
		source->Picture(command, frame, flat, drawn);
	}
}

void HeadsetShowsNothing() {
	g_title_shows = false;
	if (auto* source = g_source.load(); source != nullptr) {
		source->NoPictures();
	}
}

bool TitleShowsInHeadset() {
	return g_title_shows;
}

std::shared_ptr<HeadsetOverlay> OverlayElsewhere() {
	auto* source = g_source.load();
	auto  own    = source != nullptr ? source->Overlay() : nullptr;
	return own != nullptr ? own : Libs::Link::Overlay(); // (KytyLink's app has the menu with a headset and without)
}

bool HeadsetVibrates() {
	std::lock_guard lock(g.input_mutex);
	return g_facts.vibrates;
}

bool HeadsetSpreadsOut() {
	std::lock_guard lock(g.input_mutex);
	return g_facts.spreads_out;
}

vk::Extent2D HeadsetEyeSize() {
	std::lock_guard lock(g.input_mutex);
	return g_source != nullptr ? g_facts.eye : vk::Extent2D {};
}

std::string HeadsetName() {
	std::lock_guard lock(g.input_mutex);
	return g_source != nullptr && g_facts.name.empty() ? "Headset" : g_facts.name; // (one that does not say it)
}

void VibrateHand(int hand, float strength) {
	std::lock_guard lock(g.input_mutex);
	g.shake.Motor(hand, strength, NowMs());
}

void VibrateSound(const HandTouch& left, const HandTouch& right) {
	{
		std::lock_guard lock(g.input_mutex);
		g.shake.Sound(left, right, NowMs());
	}
	if (auto* source = g_source.load(); source != nullptr) {
		source->Shaken();
	}
}

void SwitchHeadset(bool on) {
	if (g_switched_on.exchange(on) != on) {
		Log::WriteToConsoleAndLog(fmt::format("headset: switched {}\n", on ? "on" : "off"));
		if (!on) {
			HeadsetShowsNothing();
		}
		Controller::PadPartsChanged(); // (a title's Sense controllers are an ordinary pad without it)
		HeadsetAppChanged(on);
	}
}

bool HeadsetSwitchedOn() {
	return g_switched_on;
}

bool HeadsetThere() {
	return g.running;
}

HeadsetState HeadsetNow() {
	if (!Config::VrEnabled() || !g_switched_on) {
		return HeadsetState::Absent;
	}
	{
		std::lock_guard lock(g.input_mutex);
		if (g_source != nullptr) {
			return WornLocked() ? HeadsetState::Worn : HeadsetState::NotWorn;
		}
	}
	return VirtualHeadset() && !AppMayCome() ? HeadsetState::Worn : HeadsetState::Absent;
}

// KYTY_VR_TEST_GAZE
static VrGaze TestGaze() {
	static const std::string value = [] {
		const char* e = std::getenv("KYTY_VR_TEST_GAZE");
		return std::string(e != nullptr ? e : "");
	}();
	float x = 0.0f, y = 0.0f;
	if (value == "sweep") {
		const double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		x              = 0.6f * static_cast<float>(std::cos(t * 6.2831853 / 12.0));
		y              = 0.6f * static_cast<float>(std::sin(t * 6.2831853 / 12.0));
	} else if (value.empty() || std::sscanf(value.c_str(), "%f,%f", &x, &y) != 2) {
		return {};
	}
	const float length = std::sqrt(x * x + y * y + 1.0f);
	return {true, {x / length, y / length, -1.0f / length}};
}

VrGaze ReadGaze() {
	if (const auto test = TestGaze(); test.valid) {
		return test;
	}
	if (!g.running) {
		return {};
	}
	std::lock_guard lock(g.input_mutex);
	return g.gaze;
}

static void LoadLenses() {
	const auto lenses = LensFile(LensesPath()).Load();
	if (!lenses) {
		return;
	}
	const auto&     o = *lenses;
	std::lock_guard lock(g.input_mutex);
	if (g.state_ms == 0) { // (else the headset itself has said them)
		g.optics = o;
		std::fprintf(stderr, "headset: the lenses of the last one: %.3f out, %.3f in, %.3f up, %.3f down, %.1f mm apart\n", o.out, o.in, o.top, o.bottom, o.eye_offset_m * 2000.0f);
	}
}

VrOptics ReadOptics() {
	if (Config::VrEnabled() && AppMayCome()) {
		static std::once_flag once;
		std::call_once(once, LoadLenses);
	}
	std::lock_guard lock(g.input_mutex);
	return g.optics;
}

VrPose OriginInStage() {
	if (!g.running) {
		return {};
	}
	std::lock_guard lock(g.input_mutex);
	return g.origin_in_stage;
}

void TitleGotPresses(const char* as, uint32_t buttons) {
	static std::atomic<uint64_t> told {0};
	const uint64_t               now = g_headset_revision.load(std::memory_order_relaxed) + 1;
	if (buttons != 0 && told.load(std::memory_order_relaxed) != now && told.exchange(now) != now) {
		Log::WriteToConsoleAndLog(fmt::format("headset: the first press of its controllers has reached the title, as {} ({:#x})\n", as, buttons));
	}
}

VrControllerInput ReadController(int hand) {
	if (!g.running) {
		return {};
	}
	std::lock_guard lock(g.input_mutex);
	if (!HeadsetTalksLocked()) {
		return {};
	}
	auto input   = g.input[hand];
	input.motion = g.motion.Hand(static_cast<size_t>(hand), HeadsetNowMs());
	return input;
}

} // namespace Libs::Vr
