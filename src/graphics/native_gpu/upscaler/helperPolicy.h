#pragma once

// Rules of the upscaler helper's life that need no GPU and no helper process (nativeUpscaler.cpp calls them).
// Tests: tests/NativeGpuUpscalerHelperPolicyTests.cpp.

namespace NativeUpscaler::HelperPolicy {

// g_dev.state: -1 its start failed, 0 none, 1 starting, 2 running.
enum class Stop { Keep, Clear, Check };
// What the worker does about a stop asked for: Keep it (none asked, or a start is under way: it waits for that), Clear it
// (nothing runs), or Check the frames in flight and stop the helper.
inline Stop StopStep(bool asked, int state) {
	return !asked || state == 1 ? Stop::Keep : state == 2 ? Stop::Check : Stop::Clear;
}
// Whether a change of the choice needs a stop: a helper runs, or one is starting for the old choice.
inline bool StopNeeded(bool changed, int state) {
	return changed && (state == 1 || state == 2);
}

} // namespace NativeUpscaler::HelperPolicy
