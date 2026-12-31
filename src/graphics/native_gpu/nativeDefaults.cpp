#include "graphics/native_gpu/nativeOnly.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/native_gpu/renderNode.h"
#include "libs/dialog.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include <sys/utsname.h>
#include <unistd.h>

namespace Libs::Graphics::NativeGpu {

namespace {

std::string ReadLine(const std::string& path) {
	std::string line;
	if (std::FILE* f = std::fopen(path.c_str(), "r"); f != nullptr) {
		char buf[128];
		if (std::fgets(buf, sizeof(buf), f) != nullptr) {
			line = buf;
			while (!line.empty() && (line.back() == '\n' || line.back() == ' ')) {
				line.pop_back();
			}
		}
		std::fclose(f);
	}
	return line;
}

// One line on what the system gives the native backend, so a log shows the mode a game ran in: the
// kernel, CPUs, the BIOS VRAM split, GTT and the amdgpu queue settings (README, Requirements).
bool PrintSystem(const std::string& device_dir, bool bc250) {
	auto mib = [&](const char* name) { return std::strtoull(ReadLine(device_dir + name).c_str(), nullptr, 10) >> 20u; };
	auto param = [](const char* name) {
		std::string v = ReadLine(std::string("/sys/module/amdgpu/parameters/") + name);
		return v.empty() ? std::string("?") : v;
	};
	utsname uts {};
	uname(&uts);
	const bool        patched = !ReadLine("/sys/module/amdgpu/parameters/bc250_gfx_queues").empty();
	const auto        gtt     = mib("mem_info_gtt_total");
	const std::string sched   = param("sched_policy");
	const std::string vm      = param("vm_update_mode");
	const std::string cwsr    = param("cwsr_enable");
	const std::string uma     = param("bc250_dynamic_uma");
	// Less than 512 MiB of VRAM is enough only where the kernel keeps it for the screen.
	const bool share       = !bc250 || mib("mem_info_vram_total") >= 512 || uma == "1";
	const bool recommended = gtt >= 14336 && sched == "2" && (patched || (vm == "0" && cwsr == "0")) && share;
	std::fprintf(stderr,
	             "system: kernel %s, %ld CPUs (max %llu MHz), VRAM %llu MiB, GTT %llu MiB, amdgpu sched_policy=%s "
	             "vm_update_mode=%s cwsr_enable=%s bc250_dynamic_uma=%s (%s amdgpu), kernel config %s\n",
	             uts.release, sysconf(_SC_NPROCESSORS_ONLN),
	             std::strtoull(ReadLine("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq").c_str(), nullptr, 10) / 1000,
	             mib("mem_info_vram_total"), gtt, sched.c_str(), vm.c_str(), cwsr.c_str(), uma.c_str(), patched ? "patched" : "stock",
	             recommended ? "recommended" : "NOT the recommended one");
	return recommended;
}

} // namespace

// A title's GPU work runs on the PS5's APU alone, submitted to amdgpu as it is: the BC-250 (PCI 1002:13fe) and a PS5
// running Linux (1002:13da or 1002:13fc). Anything else ends here, with the reason. Runs before guest memory is set up.
void ApplyNativeDefaults() {
	for (int card = 0; card < 16; card++) {
		const std::string dir    = "/sys/class/drm/card" + std::to_string(card) + "/device/";
		const uint32_t    device = ReadSysfsHex(dir + "device");
		if (!IsPs5Apu(ReadSysfsHex(dir + "vendor"), device)) {
			continue;
		}
		if (!PrintSystem(dir, device == kBc250DeviceId)) {
			Libs::Dialog::SystemDialog::HostNotice(
			    "System settings not recommended",
			    "The kernel's amdgpu options, GTT size or VRAM share differ from the recommended ones: expect lower performance "
			    "or hangs.\nApply the recommended settings from the README (Requirements) and reboot.");
		}
		// The ways to Kyty's Vulkan renderer, which is gone: said once, so that an old settings file does not mislead.
		for (const auto& [name, off]: {std::pair {"KYTY_NATIVE_GPU", "0"}, {"KYTY_NATIVE_GPU_GEM", "0"}, {"KYTY_NATIVE_GPU_PRIMARY", "0"},
		                               {"KYTY_NATIVE_GPU_ACB", "0"}, {"KYTY_NATIVE_GPU_ACB", "dry"}, {"KYTY_NATIVE_GPU_ON_HANG", "disable"},
		                               {"KYTY_PRESENT_DIRECT_DETILE", "0"}}) {
			if (const char* v = std::getenv(name); v != nullptr && std::strcmp(v, off) == 0) {
				std::fprintf(stderr, "native GPU: %s=%s has no effect: there is no Vulkan renderer to go back to\n", name, v);
			}
		}
		setenv("KYTY_NATIVE_GPU_GEM", "1", 1);
		setenv("KYTY_NATIVE_GPU_PRIMARY", "1", 1);
		// The validated gfx1013 replacements target BC-250. A PS5 keeps its
		// native PS5 ISA.
		setenv("KYTY_NATIVE_GPU_INTEGER_PATCH", device == kBc250DeviceId ? "1" : "0", 0);
		std::fprintf(stderr, "native GPU: %s (1002:%04x)\n", device == kBc250DeviceId ? "BC-250" : "PS5", device);
		return;
	}
	EndWithReason(kExitNativeStart, "This computer cannot run the game", "Kyty needs the PS5's chip: a BC-250, or a PS5 running Linux",
	              "No such GPU was found.");
}

} // namespace Libs::Graphics::NativeGpu
