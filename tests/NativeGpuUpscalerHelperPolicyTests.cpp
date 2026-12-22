// The rules of the upscaler helper's life (upscaler/helperPolicy.h): pure, so it runs everywhere.
#include "graphics/native_gpu/upscaler/helperPolicy.h"

#include <cstdio>
#include <cstdlib>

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

} // namespace

int main() {
	TestStop();
	std::printf("NativeGpuUpscalerHelperPolicyTests: %d checks passed\n", g_checks);
	return 0;
}
