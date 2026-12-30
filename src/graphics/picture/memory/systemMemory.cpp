#include "graphics/picture/memory/systemMemory.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "common/standstill.h"

namespace Picture::Memory {
namespace {
// The whole of a small /proc or /sys file; empty when it cannot be read.
std::string ReadAll(const char* path) {
	std::string out;
	FILE*       f = std::fopen(path, "r");
	if (f == nullptr) return out;
	char   part[4096];
	size_t n = 0;
	while ((n = std::fread(part, 1, sizeof(part), f)) != 0) out.append(part, n);
	std::fclose(f);
	return out;
}
// The number behind `key` at the start of a line; false when no line has it.
bool Find(std::string_view text, std::string_view key, double* out) {
	for (size_t at = 0; at < text.size();) {
		const size_t           end  = std::min(text.find('\n', at), text.size());
		const std::string_view line = text.substr(at, end - at);
		if (line.starts_with(key)) {
			const std::string rest(line.substr(key.size()));
			char*             stop = nullptr;
			const double      v    = std::strtod(rest.c_str(), &stop);
			if (stop == rest.c_str()) return false;
			*out = v;
			return true;
		}
		at = end + 1;
	}
	return false;
}
long MiBOfKiB(std::string_view text, std::string_view key, long unknown) {
	double kb = 0;
	return Find(text, key, &kb) ? static_cast<long>(kb) / 1024 : unknown;
}
long MiBOfBytes(const std::string& path) {
	double bytes = 0;
	return Find(ReadAll(path.c_str()), "", &bytes) ? static_cast<long>(bytes / 1048576.0) : -1;
}
// The board's graphics device under /sys/class/drm (vendor device 0x13fe), empty when there is none.
const std::string& DeviceDir() {
	static const std::string dir = [] {
		for (int i = 0; i < 8; i++) {
			const std::string d = "/sys/class/drm/card" + std::to_string(i) + "/device/";
			if (ReadAll((d + "device").c_str()).starts_with("0x13fe")) return d;
		}
		return std::string();
	}();
	return dir;
}
} // namespace

SystemMemory ParseSystemMemory(std::string_view meminfo, std::string_view self_status, std::string_view pressure) {
	SystemMemory m;
	m.available         = MiBOfKiB(meminfo, "MemAvailable:", -1);
	const long anon     = MiBOfKiB(meminfo, "AnonPages:", 0);
	const long own_anon = MiBOfKiB(self_status, "RssAnon:", 0);
	m.swap_free         = MiBOfKiB(meminfo, "SwapFree:", -1);
	m.swappable         = std::max(0L, std::min(m.swap_free, anon - own_anon));
	Find(pressure, "full avg10=", &m.stall);
	if (const auto us = Common::FullStallUs(pressure)) m.stalled_ms = static_cast<double>(*us) / 1e3;
	return m;
}

SystemMemory ReadSystemMemory(bool with_gpu) {
	SystemMemory m = ParseSystemMemory(ReadAll("/proc/meminfo"), ReadAll("/proc/self/status"), ReadAll("/proc/pressure/memory"));
	if (with_gpu && !DeviceDir().empty()) {
		// (every buffer in the GPU's system-memory window, the kernel's own included, against its size)
		m.gpu       = MiBOfBytes(DeviceDir() + "mem_info_gtt_used");
		m.gpu_limit = MiBOfBytes(DeviceDir() + "mem_info_gtt_total");
	}
	return m;
}

long AvailableMiB() {
	return MiBOfKiB(ReadAll("/proc/meminfo"), "MemAvailable:", -1);
}

} // namespace Picture::Memory
