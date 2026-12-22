// What nativePm4.cpp needs from the emulator (nativePassCapture.cpp, nativeShadow.cpp, nativeWwatch.cpp), switched off, for
// tests that link nativePm4.cpp only for a table of it (NativeGpuSafeFormsTests: Pm4Translator::UconfigAllowed). The same
// stubs as NativeGpuPm4TranslatorTests.cpp's.

#include "graphics/native_gpu/nativePassCapture.h"

#include <cstdint>

namespace NativePassCapture {
bool Active() { return false; }
void Submit(const Pass&) {}
} // namespace NativePassCapture

namespace Libs::Graphics::NativeGpu {
bool CmdTrapOn() { return false; }
void CmdTrapNote(uint64_t /*va*/, uint64_t /*bytes*/) {}
bool WwatchOn() { return false; }
bool WwatchArmed() { return false; }
void WwatchArm(uint64_t /*x*/) {}
void WwatchGpuWrite(uint64_t /*addr*/, uint64_t /*bytes*/, uint64_t /*value*/, bool /*compute*/, bool /*gpu*/) {}
} // namespace Libs::Graphics::NativeGpu
