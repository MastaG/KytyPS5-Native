#ifndef EMULATOR_GRAPHICS_NATIVE_GPU_NATIVEPATHPARTS_H_
#define EMULATOR_GRAPHICS_NATIVE_GPU_NATIVEPATHPARTS_H_

#include <cstdlib>

namespace Libs::Graphics::NativeGpu {

// The switches of the native path's parts (G69; user, 2026-12-19): KYTY_NATIVE_PATH=1 turns every part on that has no
// value of its own; a part's own switch set to 0 turns that part off, set to anything else turns it on. KYTY_NATIVE_PATH
// is off while the parts are tried; it becomes default on with the commit that says what was measured.
inline bool NativePathAll() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_NATIVE_PATH");
		return v != nullptr && v[0] != '\0' && v[0] != '0';
	}();
	return on;
}
// Read once by the caller (a static). `env`: the part's own switch.
inline bool NativePathPart(const char* env) {
	const char* v = std::getenv(env);
	if (v != nullptr && v[0] != '\0') {
		return v[0] != '0';
	}
	return NativePathAll();
}

} // namespace Libs::Graphics::NativeGpu

#endif
