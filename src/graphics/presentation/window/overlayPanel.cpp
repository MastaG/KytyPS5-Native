#include "graphics/presentation/window/overlayPanel.h"

#include <algorithm>
#include <cstdio>

namespace Libs::Graphics {
namespace {

constexpr auto     kRetry = std::chrono::seconds(5);
constexpr uint32_t kStep  = 64; // the images' sizes: a number with one digit more needs no other image

uint32_t RoundedUp(uint32_t n) {
	return (n + kStep - 1) / kStep * kStep;
}

} // namespace

OverlayPanel::~OverlayPanel() {
	m_scheduler.Shutdown();
	for (auto& slot: m_slots) Free(slot);
}

void OverlayPanel::Free(Slot& slot) {
	m_graphics.device.destroyImageView(slot.view, nullptr);
	if (slot.image.image != nullptr) m_graphics.DeleteImage(slot.image);
	slot.view         = nullptr;
	slot.image.extent = vk::Extent3D {}; // (image.image is null: Fit makes another)
	slot.drawn = slot.read = slot.turn = 0;
}

bool OverlayPanel::Fit(Slot& slot, vk::Extent2D size, vk::Format format) {
	if (slot.image.image != nullptr && slot.image.format == format && slot.image.extent.width >= size.width && slot.image.extent.height >= size.height) return true;
	Free(slot);
	vk::ImageCreateInfo create {};
	create.imageType   = vk::ImageType::e2D;
	create.extent      = {RoundedUp(size.width), RoundedUp(size.height), 1};
	create.mipLevels   = 1;
	create.arrayLayers = 1;
	create.format      = format;
	create.tiling      = vk::ImageTiling::eOptimal;
	create.usage       = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled;
	create.sharingMode = vk::SharingMode::eExclusive;
	create.samples     = vk::SampleCountFlagBits::e1;
	m_graphics.ShareWithPresentQueue(create);
	if (!m_graphics.CreateImage(create, slot.image)) return false;
	vk::ImageViewCreateInfo view {};
	view.image            = slot.image.image;
	view.viewType         = vk::ImageViewType::e2D;
	view.format           = format;
	view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	if (m_graphics.device.createImageView(&view, nullptr, &slot.view) == vk::Result::eSuccess) return true;
	Free(slot);
	return false;
}

bool OverlayPanel::Draw(SystemOverlay& overlay, CommandScheduler& presenter, vk::Extent2D display, bool hdr) {
	const auto now    = std::chrono::steady_clock::now();
	const bool failed = m_failed.time_since_epoch().count() != 0;
	if (failed && now - m_failed < kRetry) return false;
	const auto frame = overlay.PanelOf(display);
	if (!frame) return false;
	const vk::Format format = hdr ? vk::Format::eR16G16B16A16Sfloat : vk::Format::eR8G8B8A8Unorm; // (the display's 10-bit format has 2 bits of alpha)
	const uint64_t   key    = (frame->key ^ (uint64_t {display.width} << 32u | display.height)) * 2 + (hdr ? 1 : 0);
	m_waits                 = false;
	if (key == m_key) return true;
	const Slot* const newest = NewestSlot(display, hdr); // (it is shown until a later one is done, however many of those wait for the title's frame)
	Slot*             free   = nullptr;
	for (auto& slot: m_slots) {
		if (&slot != newest && m_scheduler.IsFree(slot.drawn) && presenter.IsFree(slot.read) && (free == nullptr || slot.turn < free->turn)) free = &slot;
	}
	if (free == nullptr) {
		m_waits = true;
		return true; // (the next picture tries again)
	}
	if (!Fit(*free, frame->rect.extent, format)) {
		if (!failed) {
			std::fprintf(stderr, "presenter: no memory for the performance overlay's own image (%ux%u): it is drawn with each picture for now\n", frame->rect.extent.width,
			             frame->rect.extent.height);
		}
		m_failed = now;
		return false;
	}
	m_failed = {};
	const auto command = m_scheduler.BeginCommand().Handle();
	overlay.RecordPanel(command, free->image.image, free->view, frame->rect, {free->image.extent.width, free->image.extent.height}, format);
	free->drawn = m_scheduler.Submit();
	free->rect    = frame->rect;
	free->display = display;
	free->hdr     = hdr;
	free->turn    = ++m_turn;
	m_key       = key;
	return true;
}

OverlayPanel::Slot* OverlayPanel::NewestSlot(vk::Extent2D display, bool hdr) {
	Slot* newest = nullptr;
	for (auto& slot: m_slots) {
		if (slot.turn > m_forgotten && slot.display == display && slot.hdr == hdr && m_scheduler.IsFree(slot.drawn) && (newest == nullptr || slot.turn > newest->turn)) {
			newest = &slot;
		}
	}
	return newest;
}

bool OverlayPanel::Behind() {
	return m_waits || std::ranges::any_of(m_slots, [&](const Slot& slot) { return slot.turn != 0 && slot.turn == m_turn && !m_scheduler.IsFree(slot.drawn); });
}

std::optional<OverlayPanel::Shown> OverlayPanel::Newest(vk::Extent2D display, bool hdr) {
	Slot* const newest = NewestSlot(display, hdr);
	if (newest == nullptr) return std::nullopt;
	return Shown {newest->view, newest->rect, static_cast<size_t>(newest - m_slots.data())};
}

} // namespace Libs::Graphics
