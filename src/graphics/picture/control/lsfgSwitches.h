// LSFG's environment switches and its files, and what they mean. The generator (framegen/lsfg) gets them as values.
//
//   KYTY_FRAMEGEN=lsfg              LSFG makes the generated frames (off by default)
//   KYTY_LSFG_LIB=<path>            libkyty-lsfg.so (tools/kyty-lsfg); else the one beside kyty_emulator, else ~/.local/lib/kyty-lsfg/
//   KYTY_FRAMEGEN_LSFG_DLL=<path>   Lossless.dll; else Lossless Scaling's in Steam's library, else ~/Lossless.dll
//   KYTY_FRAMEGEN_LSFG_PERF=0       the Quality model, not the Performance one
//   KYTY_FRAMEGEN_LSFG_FLOW=0.25..1 the size of its motion analysis against the frame, default 0.5
//   KYTY_FRAMEGEN_LSFG_HUDLESS=0    the HUD of a title with a picture without it is interpolated with the scene
//   KYTY_FRAMEGEN_LSFG_FP16=0       32-bit floats
//   KYTY_FRAMEGEN_LSFG_TIMING=1     the GPU's time for it in the log, every 300 frames (diagnostic)
#pragma once
#include "graphics/picture/framegen/lsfg/settings.h"

#include <string>

namespace Picture::Control::Lsfg {

// LSFG was chosen for this start.
[[nodiscard]] bool Selected();
// Its files are on this PC now.
[[nodiscard]] bool FilesThere();
// It can start during play: at this start it was chosen, or its files were there. Device creation asks for VK_KHR_external_semaphore_fd only then, and is the
// first to ask here; the answer stays.
[[nodiscard]] bool Offered();

// For a generator made now. The files are looked for each time: they can come during play.
[[nodiscard]] Picture::FrameGen::Lsfg::Settings ReadSettings();

// The meaning alone, for any environment (as getenv; an empty variable is an unset one). `beside`: kyty_emulator's folder.
using Environment = const char* (*)(const char* name);
[[nodiscard]] Picture::FrameGen::Lsfg::Settings SettingsFrom(Environment env, bool (*readable)(const std::string& path), const std::string& beside);

} // namespace Picture::Control::Lsfg
