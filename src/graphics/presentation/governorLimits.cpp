#include "graphics/presentation/governorLimits.h"

#include <cstdint>
#include <cstdio>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace Libs::Graphics {

#if defined(__linux__)

namespace {

// libsystemd's sd-bus, as much of it as is used here. Opened when it is there: Kyty does not need it.
struct Bus;
struct Api {
	int (*open)(Bus**)                                                                                                   = nullptr;
	int (*patience)(Bus*, uint64_t us)                                                                                   = nullptr;
	int (*get)(Bus*, const char* who, const char* path, const char* interface, const char* name, void* error, char type, void* to) = nullptr;
	Bus* (*close)(Bus*)                                                                                                  = nullptr;

	template <typename T>
	static bool Find(void* library, const char* name, T& function) {
		function = reinterpret_cast<T>(dlsym(library, name));
		return function != nullptr;
	}
	bool Load() {
		void* library = dlopen("libsystemd.so.0", RTLD_NOW | RTLD_LOCAL);
		return library != nullptr && Find(library, "sd_bus_open_system", open) && Find(library, "sd_bus_set_method_call_timeout", patience) &&
		       Find(library, "sd_bus_get_property_trivial", get) && Find(library, "sd_bus_flush_close_unref", close);
	}
};

} // namespace

std::optional<OverlayRules::Heat::Limits> AskGovernor() {
	Api  api;
	Bus* bus = nullptr;
	if (!api.Load() || api.open(&bus) < 0 || bus == nullptr) {
		return std::nullopt;
	}
	(void)api.patience(bus, 500000);
	const auto ask = [&](const char* path, const char* interface, const char* name) {
		uint32_t value = 0;
		return api.get(bus, "com.cyanskillfish.Governor", path, interface, name, nullptr, 'u', &value) >= 0 ? value : 0;
	};
	constexpr const char* MODE = "com.cyanskillfish.Governor.PerformanceMode";
	OverlayRules::Heat::Limits limits;
	limits.throttles = ask("/com/cyanskillfish/Governor", MODE, "TemperatureThrottling");
	if (limits.throttles > 0) {
		limits.recovers = ask("/com/cyanskillfish/Governor", MODE, "TemperatureRecovery");
		limits.most_mhz = ask("/com/cyanskillfish/Governor/Range/Current", "com.cyanskillfish.Governor.Range", "Max");
	}
	(void)api.close(bus);
	if (limits.throttles <= 0 || limits.recovers <= 0 || limits.most_mhz <= 0) {
		std::fprintf(stderr, "performance overlay: no governor tells its temperatures: they get no colour\n");
		return std::nullopt;
	}
	std::fprintf(stderr, "performance overlay: the governor takes clock away at %.0f C until %.0f C, from %.0f MHz\n", limits.throttles, limits.recovers, limits.most_mhz);
	return limits;
}

#else

std::optional<OverlayRules::Heat::Limits> AskGovernor() {
	return std::nullopt;
}

#endif

} // namespace Libs::Graphics
