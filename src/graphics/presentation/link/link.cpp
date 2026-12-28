#include "graphics/presentation/link/link.h"

#include "common/logging/log.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/link/host.h"
#include "graphics/presentation/link/linkedDevices.h"

#include <atomic>
#include <chrono>
#include <semaphore>
#include <thread>

namespace Libs::Link {

namespace {

// Made by the window's thread, and never freed: others may ask in the moment in which the title ends (Host::End).
std::atomic<Host*> g_host {nullptr};

} // namespace

bool On() {
	return Asked().on;
}

void Start(Graphics::GraphicContext& graphics) {
	if (On()) {
		g_host = new Host(graphics, Asked());
	}
}

void Stop() {
	if (auto* host = g_host.load(); host != nullptr) {
		host->End();
	}
}

bool StopWithin(int ms, bool goes_on) {
	auto* host = g_host.load();
	if (host == nullptr) {
		return true;
	}
	const auto done = std::make_shared<std::binary_semaphore>(0);
	std::thread([host, done, goes_on] {
		host->End(goes_on);
		done->release();
	}).detach();
	return done->try_acquire_for(std::chrono::milliseconds(ms));
}

Vr::LinkStatus Status() {
	auto* host = g_host.load();
	return !On() ? Vr::LinkStatus {} : host != nullptr ? host->Status() : Vr::LinkStatus {Vr::LinkStatus::Kind::NotRunning, {}};
}

void Screen(Graphics::CommandBuffer& command, Graphics::CommandScheduler& scheduler, Graphics::Presenter::Frame& main, const Graphics::Presenter::Layer& over) {
	if (auto* host = g_host.load(); host != nullptr) {
		host->Pictures().Screen(command, scheduler, main, over);
	}
}

bool TakesScreen() {
	auto* host = g_host.load();
	return host != nullptr && host->Pictures().TakesScreen();
}

bool AsksForScreen() {
	auto* host = g_host.load();
	return host != nullptr && host->Pictures().AsksForScreen();
}

void Eyes(Graphics::CommandBuffer& command, Graphics::Presenter::Frame* frame, bool flat) {
	if (auto* host = g_host.load(); host != nullptr) {
		host->Pictures().Eyes(command, frame, flat);
	}
}

void NoEyes() {
	if (auto* host = g_host.load(); host != nullptr) {
		host->Pictures().NoEyes();
	}
}

void Shaken() {
	if (auto* host = g_host.load(); host != nullptr) {
		host->Shaken();
	}
}

std::vector<LinkedDevice> LinkedDevices() {
	auto* host = g_host.load();
	return host != nullptr ? host->Linked() : std::vector<LinkedDevice> {};
}

bool Unpair(const std::string& id) {
	auto* host = g_host.load();
	return host != nullptr && host->Unpair(id);
}

std::shared_ptr<Vr::HeadsetOverlay> Overlay() {
	auto* host = g_host.load();
	return host != nullptr ? host->Overlay() : nullptr;
}

} // namespace Libs::Link
