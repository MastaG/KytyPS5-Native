// For headset_tests: what the loader of OpenXR's takes for a runtime. It says that it was loaded, and has no headset.
#include <cstdio>
#include <cstdlib>

__attribute__((constructor)) static void Loaded() {
	if (const char* path = std::getenv("TEST_LOADED"); path != nullptr) {
		if (std::FILE* f = std::fopen(path, "w"); f != nullptr) {
			std::fclose(f);
		}
	}
}

extern "C" __attribute__((visibility("default"))) int xrNegotiateLoaderRuntimeInterface(const void*, void*) {
	return -1; // XR_ERROR_VALIDATION_FAILURE
}
