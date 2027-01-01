#include "graphics/presentation/link/link.h"

#include "common/logging/log.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/link/host.h"
#include "graphics/presentation/link/linkedDevices.h"
#include "graphics/presentation/linkFigures.h"

#include <atomic>
#include <chrono>
#include <semaphore>
#include <thread>

namespace Libs::Link {

namespace {

// Made by the window's thread, and never freed: others may ask in the moment in which the title ends (Host::End).
std::atomic<Host*> g_host {nullptr};

// Which library this is built with (CMakeLists.txt has it from the library's own). Whole in the program's file, for the Decky plugin looks for it there (main.py, KYTYLINK_VERSION_MARK).
[[gnu::used]] constexpr char LIBRARY[] = "KytyLink library " KYTYLINK_VERSION;
constexpr size_t             BEFORE    = sizeof("KytyLink library ") - 1;

} // namespace

bool On() {
	return Asked().on;
}

void Start(Graphics::GraphicContext& graphics) {
	if (On()) {
		g_host              = new Host(graphics, Asked());
		Vr::g_app_may_leave = [] {
			auto* host = g_host.load();
			return host == nullptr || host->AppMayLeave();
		};
	}
}

void Stop() {
	if (auto* host = g_host.load(); host != nullptr) {
		host->End();
	}
}

bool StopWithin(int ms, Ends how) {
	auto* host = g_host.load();
	if (host == nullptr) {
		return true;
	}
	const auto done = std::make_shared<std::binary_semaphore>(0);
	std::thread([host, done, how] {
		host->End(how);
		done->release();
	}).detach();
	return done->try_acquire_for(std::chrono::milliseconds(ms));
}

Vr::LinkStatus Status() {
	if (!On()) {
		return {};
	}
	auto* host   = g_host.load();
	auto  status = host != nullptr ? host->Status() : Vr::LinkStatus {Vr::LinkStatus::Kind::NotRunning};
	status.version = LIBRARY + BEFORE;
	return status;
}

std::optional<Figures> GetFigures() {
	auto* host = g_host.load();
	return host != nullptr ? host->Seen() : std::nullopt;
}

void Screen(Graphics::CommandBuffer& command, Graphics::CommandScheduler& scheduler, Graphics::Presenter::Frame& main, const Graphics::Presenter::Layer& over, Comes how) {
	if (auto* host = g_host.load(); host != nullptr) {
		host->Pictures().Screen(command, scheduler, main, over, how);
	}
}

void Shown(uint64_t serial, double at) {
	if (auto* host = g_host.load(); host != nullptr) {
		host->Pictures().Shown(serial, at);
	}
}

bool TakesScreen() {
	auto* host = g_host.load();
	return host != nullptr && host->Pictures().TakesScreen();
}

bool TakesByPass() {
	auto* host = g_host.load();
	return host != nullptr && host->Pictures().ByPass();
}

ScreenWays GetScreenWays() {
	return PictureSource::Ways();
}

bool AsksForScreen() {
	auto* host = g_host.load();
	return host != nullptr && host->Pictures().AsksForScreen();
}


std::vector<LinkedDevice> LinkedDevices() {
	auto* host = g_host.load();
	return host != nullptr ? host->Linked() : std::vector<LinkedDevice> {};
}

void Unpair(const std::string& id) {
	if (auto* host = g_host.load(); host != nullptr) {
		host->Unpair(id);
	}
}

NewDevices GetNewDevices() {
	auto* host = g_host.load();
	return host != nullptr ? host->New() : NewDevices {};
}

void LetAsk(bool on) {
	if (auto* host = g_host.load(); host != nullptr) {
		host->LetAsk(on);
	}
}

void TurnAway() {
	if (auto* host = g_host.load(); host != nullptr) {
		host->TurnAway();
	}
}

std::shared_ptr<Vr::HeadsetOverlay> Overlay() {
	auto* host = g_host.load();
	return host != nullptr ? host->Overlay() : nullptr;
}

} // namespace Libs::Link
