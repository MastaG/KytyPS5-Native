#include "graphics/presentation/headsetOverlay.h"

#include "common/logging/log.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"
#include "graphics/presentation/headsetLinkHost.h"
#include "graphics/presentation/headset.h"
#include "graphics/presentation/overlayCode.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/vrInput.h"

#include <chrono>
#include <cstring>
#include <utility>

namespace Libs::Vr {

namespace {

int64_t NowUs() {
	return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// By headsetLink.h, in messages of its own.
class HeadsetLinkEnd final: public OverlayEnd {
public:
	explicit HeadsetLinkEnd(Link::Host& link): m_link(link) {}

	bool Show(const uint8_t* pixels, OverlaySize size, bool wants_input, const OverlayFigures& /*figures*/, size_t& bytes) override {
		const size_t               row = size_t {size.width} * 4;
		std::optional<OverlayPart> part;
		if (m_order.Whole(size) || m_sent.size() != row * size.height) {
			m_sent.assign(pixels, pixels + row * size.height);
			part = OverlayPart {0, 0, size.width, size.height};
		} else if (part = ChangedPart(m_sent.data(), pixels, size); part) {
			for (uint32_t y = part->y; y < part->y + part->height; y++) {
				const size_t at = row * y + size_t {part->x} * 4;
				std::memcpy(m_sent.data() + at, pixels + at, size_t {part->width} * 4);
			}
		}
		for (const auto& message: m_order.Show(size, part, wants_input)) {
			Link::EncodeOverlay(m_sent.data() + row * message.y + size_t {message.x} * 4, row, message.part_width, message.part_height, m_code);
			if (!m_link.SendOverlay(message, m_code)) {
				return false;
			}
			bytes += m_code.size();
		}
		return true;
	}
	void Gone() override {
		if (const auto gone = m_order.Gone()) {
			(void)m_link.SendOverlay(*gone, {});
		}
	}
	void Forget() override {
		m_sent = {};
		m_code = {};
	}

private:
	Link::Host&          m_link;
	std::vector<uint8_t> m_sent; // what the app has
	std::vector<uint8_t> m_code;
	OverlayOrder         m_order;
};

} // namespace

HeadsetOverlay::HeadsetOverlay(Graphics::GraphicContext& graphics, std::unique_ptr<OverlayEnd> end)
    : m_graphics(graphics), m_end(std::move(end)), m_thread([this] { Main(); }) {}

HeadsetOverlay::HeadsetOverlay(Graphics::GraphicContext& graphics, Link::Host& link): HeadsetOverlay(graphics, std::make_unique<HeadsetLinkEnd>(link)) {}

// Whether the present thread still draws an overlay, and the player wants the headset if it goes to one.
bool HeadsetOverlay::Showing() const {
	return (HeadsetSwitchedOn() || !m_end->InRoom()) && (Graphics::GetSystemOverlayVisualState().active || Graphics::PerformanceOverlayEnabled());
}

void HeadsetOverlay::Stop() {
	{
		std::lock_guard lock(m_mutex);
		m_run = false;
	}
	m_wake.notify_all();
	if (m_thread.joinable()) {
		m_thread.join();
	}
}

std::optional<HeadsetOverlay::Target> HeadsetOverlay::Begin(OverlaySize size) {
	std::lock_guard lock(m_mutex);
	const auto      now = NowUs();
	if (!m_run || m_state != State::Free || !m_pace.Due(now) || now < m_retry || size == OverlaySize {}) {
		return std::nullopt;
	}
	m_nothing = false;
	if (m_size != size) {
		m_want = size;
		m_wake.notify_all();
		return std::nullopt;
	}
	m_pace.Taken(now);
	m_state = State::Drawing;
	return Target {m_image.image, m_view, m_buffer, m_size};
}

bool HeadsetOverlay::Fresh(uint64_t key, bool wants_input, const OverlayFigures& figures) {
	std::lock_guard lock(m_mutex);
	if (m_key == key && m_wants_input == wants_input && m_figures == figures) {
		m_state = State::Free;
		m_wake.notify_all();
		return false;
	}
	m_key         = key;
	m_wants_input = wants_input;
	m_figures     = figures;
	return true;
}

void HeadsetOverlay::Submitted(Graphics::MasterSemaphore& semaphore, uint64_t tick) {
	{
		std::lock_guard lock(m_mutex);
		m_semaphore = &semaphore;
		m_tick      = tick;
		m_state     = State::Drawn;
	}
	m_wake.notify_all();
}

void HeadsetOverlay::Nothing() {
	std::lock_guard lock(m_mutex);
	m_nothing = true; // (looked at within 20 ms while there is a picture)
	m_want    = {};
}

void HeadsetOverlay::Main() {
	std::unique_lock lock(m_mutex);
	bool             ok = true;
	while (true) {
		const auto work = [this] { return !m_run || m_state == State::Drawn || (m_state == State::Free && m_want != OverlaySize {}); };
		if (m_size == OverlaySize {}) {
			m_wake.wait(lock, work);
		} else {
			m_wake.wait_for(lock, std::chrono::milliseconds(20), work);
		}
		if (!m_run) {
			break;
		}
		if (m_state == State::Drawn) {
			auto&      semaphore   = *m_semaphore;
			const auto tick        = m_tick;
			const bool wants_input = m_wants_input;
			const auto figures     = m_figures;
			m_state                = State::Busy;
			lock.unlock();
			if (!WaitForGpu(semaphore, tick, 2000)) {
				// What the app shows would stand there until the GPU is done, also after the menu closed.
				LOGF("headset link: the GPU has not finished the menu's picture for 2 s: the menu is gone from the headset until it has\n");
				m_end->Gone();
				bool done = false;
				lock.lock();
				while (m_run && !done) {
					lock.unlock();
					done = WaitForGpu(semaphore, tick, 100);
					lock.lock();
				}
				m_state = done ? State::Free : State::Drawn; // (Drawn: it may still write to the memory, see the end)
				m_key.reset();                               // that picture is old by now: the next one is drawn and goes whole
				if (done) {
					continue;
				}
				break;
			}
			const auto before = m_bytes;
			const auto start  = NowUs();
			ok                = Send(wants_input, figures);
			const auto now    = NowUs();
			m_most_ms         = std::max(m_most_ms, static_cast<float>(now - start) / 1000.0f);
			lock.lock();
			m_pace.Sent(now, m_bytes - before);
			if (!ok) {
				break; // (the connection is gone)
			}
			m_state = State::Free;
			continue;
		}
		if (m_state != State::Free) {
			continue;
		}
		const auto want = std::exchange(m_want, {});
		m_state         = State::Busy;
		lock.unlock();
		const bool made   = want != OverlaySize {};
		bool       failed = false;
		bool       gone   = false;
		if (made) {
			Free();
			failed = !Make(want);
		}
		const bool showing = Showing();
		lock.lock();
		gone = failed || !showing || m_nothing;
		if (gone) {
			m_nothing = false;
			m_size    = {};
		} else if (made) {
			m_size = want;
		}
		if (gone || made) {
			m_key.reset();
		}
		m_retry = failed ? NowUs() + 5000000 : m_retry;
		if (gone) {
			lock.unlock();
			Free();
			m_end->Gone();
			lock.lock();
		}
		m_state = State::Free;
	}
	m_run = false;
	if (m_state == State::Drawing) {
		m_wake.wait_for(lock, std::chrono::seconds(2), [this] { return m_state != State::Drawing; });
	}
	auto*      semaphore = m_state == State::Drawn ? m_semaphore : nullptr;
	const auto tick      = m_tick;
	const bool drawing   = m_state == State::Drawing;
	m_state              = State::Busy;
	m_size               = {};
	lock.unlock();
	if (!drawing && (semaphore == nullptr || WaitForGpu(*semaphore, tick, 2000))) {
		Free();
	} else {
		LOGF("headset link: the GPU still uses the menu's picture: its memory stays\n");
	}
	if (m_pictures != 0) {
		LOGF("headset link: %llu pictures of the menu sent, about %llu KB together, comparing, coding and sending took %.1f ms at most\n",
		     static_cast<unsigned long long>(m_pictures), static_cast<unsigned long long>(m_bytes / 1024), static_cast<double>(m_most_ms));
	}
}

bool HeadsetOverlay::Make(OverlaySize size) {
	vk::ImageCreateInfo info {};
	info.imageType   = vk::ImageType::e2D;
	info.format      = vk::Format::eR8G8B8A8Unorm;
	info.extent      = vk::Extent3D {size.width, size.height, 1};
	info.mipLevels   = 1;
	info.arrayLayers = 1;
	info.samples     = vk::SampleCountFlagBits::e1;
	info.tiling      = vk::ImageTiling::eOptimal;
	info.usage       = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc;
	vk::BufferCreateInfo buffer {};
	buffer.size  = vk::DeviceSize {size.width} * size.height * 4;
	buffer.usage = vk::BufferUsageFlagBits::eTransferDst;
	VmaAllocationCreateInfo where {};
	where.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
	where.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT; // (random: cached, it is read)
	VmaAllocationInfo mapped {};
	VkBuffer          made = VK_NULL_HANDLE;
	bool              ok   = m_graphics.CreateImage(info, m_image);
	if (ok) {
		vk::ImageViewCreateInfo view {};
		view.image            = m_image.image;
		view.viewType         = vk::ImageViewType::e2D;
		view.format           = info.format;
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		ok = m_graphics.device.createImageView(&view, nullptr, &m_view) == vk::Result::eSuccess &&
		     vmaCreateBuffer(m_graphics.allocator, static_cast<const VkBufferCreateInfo*>(buffer), &where, &made, &m_memory, &mapped) == VK_SUCCESS;
	}
	m_buffer = made;
	m_pixels = static_cast<const uint8_t*>(mapped.pMappedData);
	if (!ok || m_pixels == nullptr) {
		LOGF("headset link: no memory for the menu's picture (%ux%u); tried again in 5 s\n", size.width, size.height);
		return false;
	}
	return true;
}

void HeadsetOverlay::Free() {
	if (m_view != nullptr) {
		m_graphics.device.destroyImageView(m_view, nullptr);
		m_view = nullptr;
	}
	if (m_image.image != nullptr) {
		m_graphics.DeleteImage(m_image);
	}
	if (m_buffer != nullptr) {
		vmaDestroyBuffer(m_graphics.allocator, static_cast<VkBuffer>(m_buffer), m_memory);
		m_buffer = nullptr;
		m_memory = nullptr;
	}
	m_pixels = nullptr;
	m_end->Forget();
}

bool HeadsetOverlay::WaitForGpu(Graphics::MasterSemaphore& semaphore, uint64_t tick, int64_t ms) const {
	for (const auto end = NowUs() + ms * 1000; NowUs() < end;) {
		semaphore.Refresh();
		if (semaphore.IsFree(tick)) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::microseconds(200));
	}
	return false;
}

// What differs from what the app has. False when the connection is gone.
bool HeadsetOverlay::Send(bool wants_input, const OverlayFigures& figures) {
	(void)vmaInvalidateAllocation(m_graphics.allocator, m_memory, 0, VK_WHOLE_SIZE);
	size_t     bytes = 0;
	const bool ok    = m_end->Show(m_pixels, {m_image.extent.width, m_image.extent.height}, wants_input, figures, bytes);
	m_bytes += bytes;
	m_pictures += bytes != 0 ? 1 : 0;
	return ok;
}

} // namespace Libs::Vr
