#include "graphics/presentation/headsetLinkHost.h"

#include "graphics/host_gpu/graphicContext.h"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <fmt/format.h>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pyrowave/pyrowave.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#include <vector>

namespace Libs::Vr::Link {

namespace {

constexpr const char* LIBRARY = "libpyrowave-shared.so.1";

// The codec's functions. It is a library of its own with its own Vulkan device: its queue and its shaders stay apart
// from the emulator's.
struct Codec {
	void* library = nullptr;
#define KYTY_PYROWAVE(X)                                                                                               \
	X(create_default_device) X(device_set_queue_type) X(device_destroy) X(image_create) X(image_get_image_view)        \
	X(image_destroy) X(encoder_create) X(encoder_encode_gpu_scaled) X(encoder_compute_num_packets) X(encoder_packetize) \
	X(encoder_destroy)
#define X(name) decltype(&::pyrowave_##name) name = nullptr;
	KYTY_PYROWAVE(X)
#undef X

	bool Load(std::string& why) {
		// Beside the emulator first, then where the system looks.
		char       self[4096];
		const auto length = readlink("/proc/self/exe", self, sizeof(self));
		if (length > 0) {
			const std::string path(self, static_cast<size_t>(length));
			library = dlopen((path.substr(0, path.rfind('/') + 1) + LIBRARY).c_str(), RTLD_NOW | RTLD_LOCAL);
		}
		if (library == nullptr) {
			library = dlopen(LIBRARY, RTLD_NOW | RTLD_LOCAL);
		}
		if (library == nullptr) {
			why = fmt::format("{} is missing", LIBRARY);
			return false;
		}
		bool all = true;
#define X(name)                                                                                                        \
	name = reinterpret_cast<decltype(name)>(dlsym(library, "pyrowave_" #name));                                         \
	all  = all && name != nullptr;
		KYTY_PYROWAVE(X)
#undef X
		if (!all) {
			why = fmt::format("{} is another version", LIBRARY);
		}
		return all;
	}
	// (never unloaded: its Vulkan loader state stays)
};

struct Slot {
	vk::DeviceMemory memory;
	pyrowave_image   shared = nullptr;
};

bool ReadAll(int fd, void* to, size_t size) {
	for (auto* p = static_cast<uint8_t*>(to); size != 0;) {
		const auto n = recv(fd, p, size, 0);
		if (n <= 0) {
			return false;
		}
		p += n;
		size -= static_cast<size_t>(n);
	}
	return true;
}

// All of `size` bytes, by `until` at the latest and only while `run` holds: an app that says a byte now and then keeps neither the next one nor the
// emulator's end waiting.
bool ReadBy(int fd, void* to, size_t size, std::chrono::steady_clock::time_point until, const std::atomic_bool& run) {
	for (auto* p = static_cast<uint8_t*>(to); size != 0;) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
		if (left <= 0 || !run) {
			return false;
		}
		pollfd ready {fd, POLLIN, 0};
		if (poll(&ready, 1, static_cast<int>(std::min<int64_t>(left, 200))) <= 0) {
			continue;
		}
		const auto n = recv(fd, p, size, MSG_DONTWAIT);
		if (n <= 0) {
			return false;
		}
		p += n;
		size -= static_cast<size_t>(n);
	}
	return true;
}

// A quaternion of the length 1, or no pose: the title turns its world by it.
void Tidy(Pose& p) {
	auto&       o      = p.orientation;
	const float square = o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3];
	if (p.valid == 0 || !(square > 0.9f && square < 1.1f)) {
		p = {};
		return;
	}
	if (std::abs(square - 1.0f) > 1e-6f) { // (else as it came)
		for (float& v: o) {
			v /= std::sqrt(square);
		}
	}
}

// What an app says, as a title can have it: it gets these values as they are. False: not to be used at all.
bool Tidy(State& s) {
	const auto sane = [](const auto&... v) {
		const auto one = [](float f) { return std::isfinite(f) && std::abs(f) < 1000.0f; };
		return (std::all_of(std::begin(v), std::end(v), one) && ...);
	};
	const auto& o         = s.optics;
	const float optics[5] = {o.out, o.in, o.top, o.bottom, o.eye_offset_m};
	if (!sane(s.head.orientation, s.head.position, s.origin_in_stage.orientation, s.origin_in_stage.position, s.gaze, optics)) {
		return false;
	}
	for (auto& h: s.hands) {
		const float moved[4] = {h.trigger, h.squeeze, h.stick_x, h.stick_y};
		if (!sane(h.pose.orientation, h.pose.position, moved)) {
			return false;
		}
		if (h.connected == 0) {
			h = {};
		}
		Tidy(h.pose);
		h.trigger = std::clamp(h.trigger, 0.0f, 1.0f);
		h.squeeze = std::clamp(h.squeeze, 0.0f, 1.0f);
		h.stick_x = std::clamp(h.stick_x, -1.0f, 1.0f);
		h.stick_y = std::clamp(h.stick_y, -1.0f, 1.0f);
	}
	Tidy(s.head);
	Tidy(s.origin_in_stage);
	const float square = s.gaze[0] * s.gaze[0] + s.gaze[1] * s.gaze[1] + s.gaze[2] * s.gaze[2];
	if (s.gaze_valid == 0 || !(square > 0.9f && square < 1.1f)) {
		s.gaze_valid = 0;
		s.gaze[0] = s.gaze[1] = 0.0f;
		s.gaze[2]             = -1.0f;
	}
	return true;
}

class HostImpl final: public Host {
public:
	explicit HostImpl(Graphics::GraphicContext& graphics): m_graphics(graphics) {}
	~HostImpl() override {
		Hang();
		if (m_listen >= 0) {
			close(m_listen);
		}
		if (m_fd >= 0) {
			close(m_fd);
		}
	}

	bool Start(uint16_t port, std::string& why) {
		if (!m_codec.Load(why)) {
			return false;
		}
		m_listen        = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		const int   on  = 1;
		sockaddr_in at {};
		at.sin_family      = AF_INET;
		at.sin_port        = htons(port);
		at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (m_listen < 0 || setsockopt(m_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) != 0 ||
		    bind(m_listen, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) != 0 || listen(m_listen, 1) != 0) {
			why = fmt::format("port {}: {}", port, std::strerror(errno));
			return false;
		}
		return true;
	}

	bool Accept(Hello& hello, const std::atomic_bool& run) override {
		while (run) {
			pollfd ready {m_listen, POLLIN, 0};
			if (poll(&ready, 1, 200) <= 0) {
				continue;
			}
			const int fd = accept4(m_listen, nullptr, nullptr, SOCK_CLOEXEC);
			if (fd < 0) {
				continue;
			}
			const int     on = 1, buffer = 256 * 1024; // (more would only let old pictures queue up)
			const timeval patience {2, 0};
			setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
			setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
			setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof(patience));
			setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
			const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(patience.tv_sec); // for all of the greeting
			Header     header;
			header.magic = 0;
			if (ReadBy(fd, &header, sizeof(header), until, run) && header.magic == MAGIC && header.version == VERSION && header.kind == Kind::Hello &&
			    header.size == sizeof(Hello) && ReadBy(fd, &hello, sizeof(hello), until, run) && hello.bits_per_pixel >= 0.1f && hello.bits_per_pixel <= 8.0f &&
			    hello.picture_bytes >= 16384 && hello.picture_bytes <= MAX_MESSAGE / 2) {
				hello.name[sizeof(hello.name) - 1] = '\0';
				std::lock_guard lock(m_mutex);
				if (m_fd >= 0) {
					close(m_fd);
				}
				m_fd       = fd;
				m_received = 0;
				return true;
			}
			// Both ends say it: ours in the log, the app when it reads our version.
			const uint32_t theirs = header.magic == MAGIC ? header.version : 0u;
			if (theirs != m_refused) {
				m_refused = theirs;
				std::fprintf(stderr, "headset link: an app was refused: %s (version %u, this is %u)\n",
				             theirs == VERSION ? "its greeting is wrong" : theirs != 0 ? "another version of the link" : "it does not speak the link", theirs, unsigned {VERSION});
			}
			const Header ours;
			(void)send(fd, &ours, sizeof(ours), MSG_NOSIGNAL);
			close(fd);
		}
		return false;
	}

	bool MakeImages(uint32_t width, uint32_t height, Graphics::VulkanImage* const (&slots)[SLOTS]) override {
		if (m_encoder != nullptr && m_width == width && m_height == height) {
			return true;
		}
		FreeImages(slots);
		if (m_device == nullptr) {
			if (const auto r = m_codec.create_default_device(&m_device); r != PYROWAVE_SUCCESS) {
				m_device = nullptr;
				std::fprintf(stderr, "headset link: PyroWave cannot use this GPU (%d)\n", static_cast<int>(r));
				return false;
			}
			(void)m_codec.device_set_queue_type(m_device, VK_QUEUE_COMPUTE_BIT);
		}
		vk::ExternalMemoryImageCreateInfo external {};
		external.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eOpaqueFd;
		vk::ImageCreateInfo info {};
		info.pNext       = &external;
		info.imageType   = vk::ImageType::e2D;
		info.format      = vk::Format::eR8G8B8A8Unorm;
		info.extent      = vk::Extent3D {width, height, 1};
		info.mipLevels   = 1;
		info.arrayLayers = 1;
		info.samples     = vk::SampleCountFlagBits::e1;
		info.tiling      = vk::ImageTiling::eOptimal;
		// (storage: keeps the driver from compressing it, so both devices see one layout)
		info.usage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage;
		VkImageCreateInfo theirs = static_cast<VkImageCreateInfo>(info);
		theirs.pNext             = nullptr;
		for (int i = 0; i < SLOTS; i++) {
			auto& out = *slots[i];
			if (m_graphics.device.createImage(&info, nullptr, &out.image) != vk::Result::eSuccess) {
				out.image = nullptr;
				return false;
			}
			out.format = info.format;
			out.extent = info.extent;
			out.usage  = info.usage;
			const auto need   = m_graphics.device.getImageMemoryRequirements(out.image);
			const auto memory = m_graphics.physical_device.getMemoryProperties();
			vk::MemoryDedicatedAllocateInfo dedicated {};
			dedicated.image = out.image;
			vk::ExportMemoryAllocateInfo exported {};
			exported.pNext       = &dedicated;
			exported.handleTypes = external.handleTypes;
			vk::MemoryAllocateInfo allocate {};
			allocate.pNext           = &exported;
			allocate.allocationSize  = need.size;
			allocate.memoryTypeIndex = VK_MAX_MEMORY_TYPES;
			for (uint32_t t = 0; t < memory.memoryTypeCount && allocate.memoryTypeIndex == VK_MAX_MEMORY_TYPES; t++) {
				if ((need.memoryTypeBits >> t & 1u) != 0 && (memory.memoryTypes[t].propertyFlags & vk::MemoryPropertyFlagBits::eDeviceLocal)) {
					allocate.memoryTypeIndex = t;
				}
			}
			int                    fd = -1;
			vk::MemoryGetFdInfoKHR get {};
			if (allocate.memoryTypeIndex == VK_MAX_MEMORY_TYPES ||
			    m_graphics.device.allocateMemory(&allocate, nullptr, &m_slots[i].memory) != vk::Result::eSuccess) {
				m_slots[i].memory = nullptr;
				return false;
			}
			get.memory     = m_slots[i].memory;
			get.handleType = vk::ExternalMemoryHandleTypeFlagBits::eOpaqueFd;
			if (m_graphics.device.bindImageMemory(out.image, m_slots[i].memory, 0) != vk::Result::eSuccess ||
			    m_graphics.device.getMemoryFdKHR(&get, &fd) != vk::Result::eSuccess) {
				return false;
			}
			const pyrowave_image_create_info create {m_device, static_cast<pyrowave_os_handle>(fd), VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, &theirs};
			if (m_codec.image_create(&create, &m_slots[i].shared) != PYROWAVE_SUCCESS) { // (it takes the descriptor)
				m_slots[i].shared = nullptr;
				return false;
			}
		}
		const pyrowave_encoder_create_info create {m_device, static_cast<int>(width), static_cast<int>(height), PYROWAVE_CHROMA_SUBSAMPLING_420};
		if (m_codec.encoder_create(&create, &m_encoder) != PYROWAVE_SUCCESS) {
			m_encoder = nullptr;
			return false;
		}
		m_width  = width;
		m_height = height;
		return true;
	}

	void Close(Graphics::VulkanImage* const (&slots)[SLOTS]) override {
		FreeImages(slots);
		if (m_device != nullptr) {
			m_codec.device_destroy(m_device);
			m_device = nullptr;
		}
		m_bits = {};
	}

	void FreeImages(Graphics::VulkanImage* const (&slots)[SLOTS]) {
		if (m_encoder != nullptr) {
			m_codec.encoder_destroy(m_encoder);
			m_encoder = nullptr;
		}
		for (int i = 0; i < SLOTS; i++) {
			if (m_slots[i].shared != nullptr) {
				m_codec.image_destroy(m_slots[i].shared);
			}
			m_graphics.device.destroyImage(slots[i]->image, nullptr);
			m_graphics.device.freeMemory(m_slots[i].memory, nullptr);
			slots[i]->image = nullptr;
			m_slots[i]      = {};
		}
	}

	void Listen(const std::function<void(const State&)>& got) override {
		const int fd = m_fd;
		Header    header;
		State     state;
		Received  received;
		while (ReadAll(fd, &header, sizeof(header)) && header.magic == MAGIC && header.version == VERSION) {
			if (header.kind == Kind::Received && header.size == sizeof(received) && ReadAll(fd, &received, sizeof(received))) {
				{
					std::lock_guard lock(m_mutex);
					m_received = std::max(m_received, received.number);
				}
				m_got.notify_all();
				continue;
			}
			if (header.kind != Kind::State || header.size != sizeof(State) || !ReadAll(fd, &state, sizeof(state))) {
				break;
			}
			if (Tidy(state)) {
				got(state);
			}
		}
		Hang();
	}

	bool WaitReceived(uint64_t number) override {
		std::unique_lock lock(m_mutex);
		return m_got.wait_for(lock, std::chrono::milliseconds(100), [&] { return m_received >= number; });
	}

	bool Send(int slot, Picture& picture, std::span<const uint16_t> tables, uint32_t bytes) override {
		m_bits.resize(std::max(m_bits.size(), size_t {bytes} + 65536));
		const auto                  start = std::chrono::steady_clock::now();
		pyrowave_scaled_encode_info from {};
		if (bytes != 0 && m_codec.image_get_image_view(m_slots[slot].shared, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_USAGE_SAMPLED_BIT, &from.view) != PYROWAVE_SUCCESS) {
			return false;
		}
		from.input_color_space         = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR; // the same on both sides: only to Y'CbCr, BT.709
		from.output_color_space        = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
		from.intermediate_plane_format = VK_FORMAT_R8_UNORM;
		from.ycbcr_chroma_midpoint     = 0.5f;
		from.force_linear_filtering    = true;
		from.skip_dither               = true;
		const pyrowave_gpu_external_reference image {m_slots[slot].shared, VK_QUEUE_FAMILY_EXTERNAL};
		const pyrowave_gpu_sync_operation     acquire {&image, 1, {VK_NULL_HANDLE, 0}};
		const pyrowave_rate_control           rate {bytes};
		pyrowave_packet                       packet {};
		size_t                                packets = 0;
		if (bytes != 0 &&
		    (m_codec.encoder_encode_gpu_scaled(m_encoder, &acquire, nullptr, &from, &rate) != PYROWAVE_SUCCESS ||
		    m_codec.encoder_compute_num_packets(m_encoder, m_bits.size(), &packets) != PYROWAVE_SUCCESS || packets != 1 ||
		    m_codec.encoder_packetize(m_encoder, &packet, m_bits.size(), &packets, m_bits.data(), m_bits.size()) != PYROWAVE_SUCCESS)) {
			std::fprintf(stderr, "headset link: a picture could not be coded\n");
			return false;
		}
		picture.width     = m_width;
		picture.height    = m_height;
		picture.encode_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
		Header header;
		header.kind = Kind::Picture;
		header.size = static_cast<uint32_t>(sizeof(picture) + tables.size_bytes() + packet.size);
		iovec  parts[4] {{&header, sizeof(header)}, {&picture, sizeof(picture)}, {const_cast<uint16_t*>(tables.data()), tables.size_bytes()}, {m_bits.data() + packet.offset, packet.size}};
		return SendParts(parts, 4);
	}

	bool SendSound(uint32_t rate, std::span<const int16_t> stereo) override {
		const Sound sound {rate, static_cast<uint32_t>(stereo.size() / 2)};
		Header      header;
		header.kind = Kind::Sound;
		header.size = static_cast<uint32_t>(sizeof(sound) + stereo.size_bytes());
		iovec parts[3] {{&header, sizeof(header)}, {const_cast<Sound*>(&sound), sizeof(sound)}, {const_cast<int16_t*>(stereo.data()), stereo.size_bytes()}};
		return SendParts(parts, 3);
	}

	bool SendOverlay(const Overlay& overlay, std::span<const uint8_t> code) override {
		if (sizeof(overlay) + code.size() > MAX_MESSAGE) {
			return false;
		}
		Header header;
		header.kind = Kind::Overlay;
		header.size = static_cast<uint32_t>(sizeof(overlay) + code.size());
		iovec parts[3] {{&header, sizeof(header)}, {const_cast<Overlay*>(&overlay), sizeof(overlay)}, {const_cast<uint8_t*>(code.data()), code.size()}};
		return SendParts(parts, code.empty() ? 2 : 3);
	}

	// One whole message: pictures, sound and the menu are sent from threads of their own.
	bool SendParts(iovec* parts, size_t count) {
		std::lock_guard lock(m_sending);
		msghdr          message {};
		message.msg_iov    = parts;
		message.msg_iovlen = count;
		while (message.msg_iovlen != 0) {
			auto n = sendmsg(m_fd, &message, MSG_NOSIGNAL);
			if (n <= 0) {
				shutdown(m_fd, SHUT_RDWR); // (half a message may be on its way: nothing may follow it)
				return false;
			}
			while (message.msg_iovlen != 0 && static_cast<size_t>(n) >= message.msg_iov->iov_len) {
				n -= static_cast<ssize_t>(message.msg_iov->iov_len);
				message.msg_iov++;
				message.msg_iovlen--;
			}
			if (message.msg_iovlen != 0) {
				message.msg_iov->iov_base = static_cast<uint8_t*>(message.msg_iov->iov_base) + n;
				message.msg_iov->iov_len -= static_cast<size_t>(n);
			}
		}
		return true;
	}

	bool SendVibrate(const Vibrate& v) override {
		struct {
			Header  header;
			Vibrate v;
		} message;
		message.header.kind = Kind::Vibrate;
		message.header.size = sizeof(v);
		message.v           = v;
		static_assert(sizeof(message) == sizeof(Header) + sizeof(Vibrate));
		iovec part {&message, sizeof(message)};
		return SendParts(&part, 1);
	}

	void Hang() override {
		std::lock_guard lock(m_mutex);
		if (m_fd >= 0) {
			shutdown(m_fd, SHUT_RDWR); // (closed when the next one comes: another thread may still read from it)
		}
	}

private:
	Graphics::GraphicContext& m_graphics;
	Codec                     m_codec;
	pyrowave_device           m_device  = nullptr; // from the first picture for an app until Close
	pyrowave_encoder          m_encoder = nullptr;
	Slot                      m_slots[SLOTS];
	uint32_t                  m_width = 0, m_height = 0;
	std::vector<uint8_t>      m_bits;
	int                       m_listen = -1;
	std::mutex                m_mutex; // m_fd's changes, m_received
	std::condition_variable   m_got;
	std::mutex                m_sending; // a message goes out whole
	uint32_t                  m_refused = ~0u; // the version refused last, said once
	uint64_t                  m_received = 0; // the last picture the app has
	int                       m_fd = -1;
};

} // namespace

std::unique_ptr<Host> Host::Open(Graphics::GraphicContext& graphics, uint16_t port, std::string& why) {
	auto host = std::make_unique<HostImpl>(graphics);
	if (!host->Start(port, why)) {
		return nullptr;
	}
	return host;
}

} // namespace Libs::Vr::Link
