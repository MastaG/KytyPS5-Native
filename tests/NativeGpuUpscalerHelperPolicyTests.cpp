// The rules of the upscaler helper's life (upscaler/helperPolicy.h): pure, so it runs everywhere.
#include "graphics/native_gpu/upscaler/helperPolicy.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

using namespace NativeUpscaler::HelperPolicy;

int g_checks = 0;
void Check(bool value, const char* message) {
	g_checks++;
	if (!value) {
		std::fprintf(stderr, "NativeGpuUpscalerHelperPolicyTests: failed: %s\n", message);
		std::abort();
	}
}

void TestStop() {
	for (int state = -1; state <= 2; state++) Check(StopStep(false, state) == Stop::Keep, "no stop asked: nothing done");
	Check(StopStep(true, 1) == Stop::Keep, "asked during a start: kept until the start has ended");
	Check(StopStep(true, 2) == Stop::Check, "a running helper is stopped");
	Check(StopStep(true, 0) == Stop::Clear && StopStep(true, -1) == Stop::Clear, "nothing runs: the request is over");
	Check(StopNeeded(true, 1) && StopNeeded(true, 2), "a change stops a running helper and one that is starting");
	Check(!StopNeeded(true, 0) && !StopNeeded(true, -1) && !StopNeeded(false, 2), "nothing to stop, or nothing changed");
}

void TestStarting() {
	Check(Starting(true, true, 1, false, -1) && Starting(true, true, 0, false, -1), "starting, or about to");
	Check(Starting(true, true, 2, false, -1) && !Starting(true, true, 2, false, 0), "until its first frame");
	Check(Starting(true, true, 2, true, 0), "a restart");
	Check(!Starting(true, true, -1, false, -1), "a failed start is over");
	Check(!Starting(true, false, 0, false, -1) && !Starting(false, true, 0, false, -1), "stopped after an error, or not wanted");
}

void TestNames() {
	using NativeUpscaler::UpscalerKind;
	Check(std::strcmp(HelperName(UpscalerKind::HlxDlss), "hlx_dlss_e") == 0, "the word hlx_vulkan.cpp compares");
	Check(std::strcmp(HelperName(UpscalerKind::Hlx), "hlx_dlss_e") != 0 && std::strcmp(HelperName(UpscalerKind::HlxFull), "hlx_dlss_e") != 0,
	      "FSR 4 never takes the DLSS route");
}

} // namespace

int main() {
	TestStop();
	TestStarting();
	TestNames();
	std::printf("NativeGpuUpscalerHelperPolicyTests: %d checks passed\n", g_checks);
	return 0;
}
