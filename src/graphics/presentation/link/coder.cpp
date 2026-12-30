#include "graphics/presentation/link/coder.h"

#include "common/logging/log.h"

#include <algorithm>
#include <dlfcn.h>
#include <pyrowave/pyrowave.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Libs::Link {

namespace {

constexpr const char* LIBRARY = "libpyrowave-shared.so.1";

constexpr int COARSE_BANDS = 3; // the coarsest parts of a picture: they go out twice

std::string BesideTheEmulator() {
	char       self[4096];
	const auto length = readlink("/proc/self/exe", self, sizeof(self));
	if (length <= 0) {
		return {};
	}
	const std::string path(self, static_cast<size_t>(length));
	return path.substr(0, path.rfind('/') + 1) + LIBRARY;
}

// Why an image could not be made. For the player in `why`, with the number for the log.
Coder::Made Failed(const char* what, vk::Result result, std::string& why) {
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: {}: Vulkan says {}\n", what, static_cast<int>(result)));
	const bool memory = result == vk::Result::eErrorOutOfDeviceMemory || result == vk::Result::eErrorOutOfHostMemory || result == vk::Result::eErrorTooManyObjects;
	why               = memory ? "No memory" : "No pictures";
	return memory ? Coder::Made::NoRoom : Coder::Made::Cannot;
}

} // namespace

struct Coder::Library {
#define KYTY_PYROWAVE(X)                                                                                               \
	X(create_default_device) X(device_set_queue_type) X(device_destroy) X(image_create) X(image_get_image_view)        \
	X(image_destroy) X(encoder_create) X(encoder_encode_gpu_scaled) X(encoder_compute_num_packets)                     \
	X(encoder_compute_num_critical_packets) X(encoder_packetize) X(encoder_destroy)
#define X(name) decltype(&::pyrowave_##name) name = nullptr;
	KYTY_PYROWAVE(X)
#undef X

	// (never unloaded: its Vulkan loader's state stays)
	bool Load(std::string& why) {
		void* library = dlopen(BesideTheEmulator().c_str(), RTLD_NOW | RTLD_LOCAL);
		if (library == nullptr) {
			library = dlopen(LIBRARY, RTLD_NOW | RTLD_LOCAL);
		}
		if (library == nullptr) {
			why = std::string(LIBRARY) + " is missing";
			return false;
		}
		bool all = true;
#define X(name)                                                                                                        \
	name = reinterpret_cast<decltype(name)>(dlsym(library, "pyrowave_" #name));                                         \
	all  = all && name != nullptr;
		KYTY_PYROWAVE(X)
#undef X
		if (!all) {
			why = std::string(LIBRARY) + " is another version";
		}
		return all;
	}
};

struct Coder::Parts {
	struct Slot {
		vk::DeviceMemory memory;
		pyrowave_image   shared = nullptr;
	};

	Library                      library;
	bool                         loaded  = false;
	pyrowave_device              device  = nullptr;
	pyrowave_encoder             encoder = nullptr;
	std::array<Slot, SLOTS>      slots;
	uint32_t                     width = 0, height = 0;
	bool                         hdr = false, fine = false, full = false;
	std::vector<pyrowave_packet> packets;
};

Coder::Coder(Graphics::GraphicContext& graphics): m_graphics(graphics), m(std::make_unique<Parts>()) {}

Coder::~Coder() = default;

bool Coder::IsThere(std::string& why) {
	Library library;
	return access(BesideTheEmulator().c_str(), R_OK) == 0 || library.Load(why);
}

Coder::Made Coder::Make(uint32_t width, uint32_t height, bool hdr, bool fine, bool full, const Images& images, std::string& why) {
	if (m->encoder != nullptr && m->width == width && m->height == height && m->hdr == hdr && m->fine == fine && m->full == full) {
		return Made::Yes;
	}
	Free(images);
	if (!m->loaded && !(m->loaded = m->library.Load(why))) {
		return Made::Cannot;
	}
	if (m->device == nullptr) {
		if (m->library.create_default_device(&m->device) != PYROWAVE_SUCCESS) {
			m->device = nullptr;
			why       = "PyroWave cannot use this GPU";
			return Made::Cannot;
		}
		(void)m->library.device_set_queue_type(m->device, VK_QUEUE_COMPUTE_BIT); // beside the title's work
	}
	m->full = full;
	m->fine = fine;
	m->hdr  = hdr; // (another colour, or more bits, takes another encoder as well: PyroWave keeps to the planes of its first picture)
	const pyrowave_encoder_create_info create {m->device, static_cast<int>(width), static_cast<int>(height), full ? PYROWAVE_CHROMA_SUBSAMPLING_444 : PYROWAVE_CHROMA_SUBSAMPLING_420};
	Made                               made = Made::Yes;
	for (int i = 0; i < SLOTS && images[static_cast<size_t>(i)] != nullptr && made == Made::Yes; i++) {
		made = MakeImage(i, width, height, *images[static_cast<size_t>(i)], why);
	}
	if (made == Made::Yes && m->library.encoder_create(&create, &m->encoder) != PYROWAVE_SUCCESS) {
		m->encoder = nullptr;
		why        = "No memory"; // (it has one word for all that fails there, and all that it does is to take memory)
		made       = Made::NoRoom;
	}
	if (made != Made::Yes) {
		Free(images);
		return made;
	}
	m->width  = width;
	m->height = height;
	return Made::Yes;
}

Coder::Made Coder::MakeImage(int slot, uint32_t width, uint32_t height, Graphics::VulkanImage& image, std::string& why) {
	const auto device = m_graphics.device;
	auto&      s      = m->slots[static_cast<size_t>(slot)];
	vk::ExternalMemoryImageCreateInfo external {};
	external.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eOpaqueFd;
	vk::ImageCreateInfo info {};
	info.pNext       = &external;
	info.imageType   = vk::ImageType::e2D;
	info.format      = Format(m->hdr, m->fine);
	info.extent      = vk::Extent3D {width, height, 1};
	info.mipLevels   = 1;
	info.arrayLayers = 1;
	info.samples     = vk::SampleCountFlagBits::e1;
	info.tiling      = vk::ImageTiling::eOptimal;
	// (storage: keeps the driver from compressing it, so both devices see one layout)
	info.usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage;
	VkImageCreateInfo theirs = static_cast<VkImageCreateInfo>(info);
	theirs.pNext             = nullptr;
	if (const auto result = device.createImage(&info, nullptr, &image.image); result != vk::Result::eSuccess) {
		image.image = nullptr;
		return Failed("no image", result, why);
	}
	image.format      = info.format;
	image.extent      = info.extent;
	image.usage       = info.usage;
	const auto  need   = device.getImageMemoryRequirements(image.image);
	const auto& memory = m_graphics.physical_device_memory_properties;
	vk::MemoryDedicatedAllocateInfo dedicated {};
	dedicated.image = image.image;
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
	if (allocate.memoryTypeIndex == VK_MAX_MEMORY_TYPES) {
		return Failed("no kind of memory for an image", vk::Result::eErrorFeatureNotPresent, why);
	}
	if (const auto result = device.allocateMemory(&allocate, nullptr, &s.memory); result != vk::Result::eSuccess) {
		s.memory = nullptr;
		return Failed("no memory for an image", result, why);
	}
	get.memory     = s.memory;
	get.handleType = vk::ExternalMemoryHandleTypeFlagBits::eOpaqueFd;
	auto result = device.bindImageMemory(image.image, s.memory, 0);
	if (result == vk::Result::eSuccess) {
		result = device.getMemoryFdKHR(&get, &fd);
	}
	if (result != vk::Result::eSuccess) {
		return Failed("an image cannot be shared", result, why);
	}
	struct stat file {}, now {};
	const bool  known = fstat(fd, &file) == 0;
	const pyrowave_image_create_info create {m->device, static_cast<pyrowave_os_handle>(fd), VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, &theirs};
	if (const auto said = m->library.image_create(&create, &s.shared); said != PYROWAVE_SUCCESS) {
		s.shared = nullptr;
		// With success the descriptor is its. pyrowave.h does not say whose it is otherwise, and there is one error for all: mostly Vulkan has not taken it, and it is still ours. If
		// it failed after that it is closed, and the number may be another thread's by now. So: only if it is still the same file.
		if (known && fstat(fd, &now) == 0 && now.st_dev == file.st_dev && now.st_ino == file.st_ino) {
			close(fd);
		}
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: PyroWave does not take an image of {}x{}: {}\n", width, height, static_cast<int>(said)));
		why = "No pictures"; // (not the memory: it is there already, and shared)
		return Made::Cannot;
	}
	return Made::Yes;
}

bool Coder::Code(int slot, uint32_t bytes, uint32_t most_packet, KytyLink::CoderOutput& out) {
	const auto&                 library = m->library;
	pyrowave_scaled_encode_info from {};
	if (m->encoder == nullptr || most_packet == 0 ||
	    library.image_get_image_view(m->slots[static_cast<size_t>(slot)].shared, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_USAGE_SAMPLED_BIT, &from.view) != PYROWAVE_SUCCESS) {
		return false;
	}
	// The same on both sides: only to Y'CbCr, by BT.709 or BT.2020. PQ's numbers stay as they are.
	from.input_color_space = from.output_color_space = m->hdr ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	from.intermediate_plane_format = m->hdr || m->fine ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
	from.ycbcr_chroma_midpoint     = 0.5f;
	from.force_linear_filtering    = true;
	from.skip_dither               = true;
	const pyrowave_gpu_external_reference image {m->slots[static_cast<size_t>(slot)].shared, VK_QUEUE_FAMILY_EXTERNAL};
	const pyrowave_gpu_sync_operation     acquire {&image, 1, {VK_NULL_HANDLE, 0}};
	const pyrowave_rate_control           rate {bytes & ~3u};
	size_t                                packets = 0, coarse = 0;
	if (library.encoder_encode_gpu_scaled(m->encoder, &acquire, nullptr, &from, &rate) != PYROWAVE_SUCCESS ||
	    library.encoder_compute_num_packets(m->encoder, most_packet, &packets) != PYROWAVE_SUCCESS || packets == 0 ||
	    library.encoder_compute_num_critical_packets(m->encoder, COARSE_BANDS, most_packet, 0, &coarse) != PYROWAVE_SUCCESS) {
		return false;
	}
	// (one block is not divided, so a few packets are larger than asked for: the session cuts those)
	m->packets.resize(packets);
	m_bits.resize(std::max(m_bits.size(), packets * most_packet + bytes));
	if (library.encoder_packetize(m->encoder, m->packets.data(), most_packet, &packets, m_bits.data(), m_bits.size()) != PYROWAVE_SUCCESS) {
		return false;
	}
	m_places.clear();
	for (size_t i = 0; i < packets; i++) {
		m_places.push_back({static_cast<uint32_t>(m->packets[i].offset), static_cast<uint32_t>(m->packets[i].size)});
	}
	out = {.bytes = m_bits, .packets = m_places, .coarse = static_cast<uint32_t>(std::min(coarse, packets))};
	return true;
}

void Coder::Free(const Images& images) {
	if (m->encoder != nullptr) {
		m->library.encoder_destroy(m->encoder);
		m->encoder = nullptr;
	}
	for (size_t i = 0; i < images.size() && images[i] != nullptr; i++) {
		auto& s = m->slots[i];
		if (s.shared != nullptr) {
			m->library.image_destroy(s.shared);
		}
		m_graphics.device.destroyImage(images[i]->image, nullptr);
		m_graphics.device.freeMemory(s.memory, nullptr);
		images[i]->image = nullptr;
		s                = {};
	}
}

void Coder::Close(const Images& images) {
	Free(images);
	if (m->device != nullptr) {
		m->library.device_destroy(m->device);
		m->device = nullptr;
	}
	m_bits     = {};
	m_places   = {};
	m->packets = {};
}

} // namespace Libs::Link
