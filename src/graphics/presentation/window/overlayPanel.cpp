#include "graphics/presentation/window/overlayPanel.h"

#include <algorithm>
#include <cstdio>

namespace Libs::Graphics {
namespace {

constexpr uint32_t kStep = 64; // the images' sizes: a number with one digit more needs no other image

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
	return m_graphics.device.createImageView(&view, nullptr, &slot.view) == vk::Result::eSuccess;
}

bool OverlayPanel::Draw(SystemOverlay& overlay, CommandScheduler& presenter, vk::Extent2D display, bool hdr) {
	if (m_failed) return false;
	const auto frame = overlay.PanelOf(display);
	if (!frame) return false;
	const vk::Format format = hdr ? vk::Format::eR16G16B16A16Sfloat : vk::Format::eR8G8B8A8Unorm; // (the display's 10-bit format has 2 bits of alpha)
	const uint64_t   key    = frame->key * 2 + (hdr ? 1 : 0);
	if (key == m_key) return true;
	Slot* free = nullptr;
	for (auto& slot: m_slots) {
		const bool newest = slot.turn == m_turn && m_turn != 0;
		if (!newest && m_scheduler.IsFree(slot.drawn) && presenter.IsFree(slot.read) && (free == nullptr || slot.turn < free->turn)) free = &slot;
	}
	if (free == nullptr) return true; // (the next picture tries again)
	if (!Fit(*free, frame->rect.extent, format)) {
		std::fprintf(stderr, "presenter: no memory for the performance overlay's own image (%ux%u): it is drawn with each picture\n", frame->rect.extent.width,
		             frame->rect.extent.height);
		m_failed = true;
		return false;
	}
	const auto command = m_scheduler.BeginCommand().Handle();
	overlay.RecordPanel(command, free->image.image, free->view, frame->rect, {free->image.extent.width, free->image.extent.height}, format);
	free->drawn = m_scheduler.Submit();
	free->rect  = frame->rect;
	free->turn  = ++m_turn;
	m_key       = key;
	return true;
}

std::optional<OverlayPanel::Shown> OverlayPanel::Newest() {
	Slot* newest = nullptr;
	for (auto& slot: m_slots) {
		if (slot.drawn != 0 && m_scheduler.IsFree(slot.drawn) && (newest == nullptr || slot.turn > newest->turn)) newest = &slot;
	}
	if (newest == nullptr) return std::nullopt;
	return Shown {newest->view, newest->rect, static_cast<size_t>(newest - m_slots.data())};
}

} // namespace Libs::Graphics
