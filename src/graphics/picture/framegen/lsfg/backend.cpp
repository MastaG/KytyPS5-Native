#include "graphics/picture/framegen/lsfg/backend.h"

#include <dlfcn.h>
#include <type_traits>

namespace Picture::FrameGen::Lsfg {
namespace {

std::string Because(const std::array<char, 512>& err, const char* what) {
	return err[0] != '\0' ? err.data() : what;
}

const Api* Loaded(const std::string& path, std::string* why) {
	void* library = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
	if (library == nullptr) {
		const char* error = ::dlerror();
		*why              = error != nullptr ? error : "libkyty-lsfg.so cannot be loaded";
		return nullptr;
	}
	Api        api;
	const auto find = [&](auto& function, const char* name) {
		function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(::dlsym(library, name));
		return function != nullptr;
	};
	if (!find(api.abi_version, "klsfg_abi_version") || api.abi_version() != Api::kVersion) {
		*why = "libkyty-lsfg.so is of another version: build it again from this Kyty's tools/kyty-lsfg";
		return nullptr;
	}
	if (!find(api.create, "klsfg_create") || !find(api.packed_hdr10, "klsfg_packed_hdr10") || !find(api.open, "klsfg_open") ||
	    !find(api.schedule, "klsfg_schedule") || !find(api.history, "klsfg_history") || !find(api.profile, "klsfg_profile") ||
	    !find(api.close, "klsfg_close") || !find(api.destroy, "klsfg_destroy")) {
		*why = "libkyty-lsfg.so lacks a function";
		return nullptr;
	}
	return new Api(api); // (for good, as the library)
}

} // namespace

Host Host::Of(Libs::Graphics::GraphicContext& graphics) {
	return {.instance                       = static_cast<VkInstance>(graphics.instance),
	        .physical_device                = static_cast<VkPhysicalDevice>(graphics.physical_device),
	        .device                         = static_cast<VkDevice>(graphics.device),
	        .queue                          = static_cast<VkQueue>(graphics.queue),
	        .queue_family                   = graphics.queue_family,
	        .get_instance_proc_addr         = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr,
	        .lock                           = [](void* user) { static_cast<Libs::Graphics::GraphicContext*>(user)->queue_mutex.Lock(); },
	        .unlock                         = [](void* user) { static_cast<Libs::Graphics::GraphicContext*>(user)->queue_mutex.Unlock(); },
	        .user                           = &graphics,
	        .shader_float16                 = graphics.shader_float16_enabled ? 1 : 0,
	        .robust_image_access2           = graphics.robust_image_access2_enabled ? 1 : 0,
	        .storage_image_extended_formats = graphics.storage_image_extended_formats_enabled ? 1 : 0};
}

const Api* Api::Load(const std::string& path, std::string* why) {
	static const Api* loaded = nullptr; // (the stage's thread alone; one that could not be loaded is tried again at the next start)
	if (loaded == nullptr) loaded = Loaded(path, why);
	return loaded;
}

std::string Backend::Start(const Api& api, const Host& host, const Settings& settings) {
	std::array<char, 512> err {};
	m_api   = &api;
	m_model = m_api->create(&host, settings.dll.c_str(), settings.half ? 1 : 0, err.data(), static_cast<int>(err.size()));
	return m_model != nullptr ? std::string() : Because(err, "the model could not be read");
}

std::string Backend::Open(const Shared& shared, uint32_t width, uint32_t height, bool hdr10, const Settings& settings) {
	std::array<char, 512> err {};
	m_flow = settings.flow;
	m_open = m_api->open(m_model, shared.sources[0], shared.sources[1], shared.output, shared.timeline, width, height, hdr10 ? 1 : 0, settings.flow,
	                     settings.performance ? 1 : 0, settings.timing ? 1 : 0, &m_flow, err.data(), static_cast<int>(err.size())) != 0;
	return m_open ? std::string() : Because(err, "it could not be set up for frames of this size");
}

std::string Backend::Schedule(bool prime, double interval) {
	std::array<char, 512> err {};
	const auto            ns   = static_cast<int64_t>(interval * 1e9);
	const auto            call = prime ? m_api->history : m_api->schedule;
	return call(m_model, ns, err.data(), static_cast<int>(err.size())) != 0 ? std::string() : Because(err, "it did not take a frame");
}

double Backend::LastMs() const {
	double span = 0, prepass = 0;
	return m_open && m_api->profile(m_model, &span, &prepass) != 0 ? span * 1e-3 : 0;
}

void Backend::Close() {
	if (m_open) m_api->close(m_model);
	m_open = false;
}

void Backend::Destroy() {
	Close();
	if (m_model != nullptr) m_api->destroy(m_model);
	m_model = nullptr;
}

} // namespace Picture::FrameGen::Lsfg
