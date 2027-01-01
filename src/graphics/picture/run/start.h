// What the start of a game and the game's own threads tell a game's run. These may wait and read files.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "graphics/picture/gpu/call.h"
#include "graphics/picture/upscale/qssr/copyFacts.h"

namespace Loader {
class SymbolDatabase;
}

namespace Picture::Upscale {
class InFrame;
}

namespace Picture::Run {

// The main thread, once, when the title id is known and before the first picture: reads the title's profile and the plan of this start, so that no
// thread of the game's frames has to.
void ReadTitleFiles();
// Before the first translated stream, for what the translator must not do: makes the memory that the work at a packet needs, and reads what an
// earlier start of the game has found out about its TAA.
void PreparePssr();
// The game has made a shader of the code at `code` (sceAgcCreateShader): what was known of another one at that address is forgotten. Any thread.
void ShaderCreated(uint64_t code);
// From AgcCbDispatch, on the thread that calls it: `pc` its return address, `frame` its frame address, `packet` the guest command
// buffer cursor where its DISPATCH_DIRECT goes. The four jobs of a game's own FSR 3 are read here.
void CaptureHost(uint64_t pc, uint64_t frame, uint64_t packet);
// With QSSR on (KYTY_QSSR), once: a game that brings a build of the QSSR library that Kyty knows leaves a copy with Kyty (upscale/qssr/library.h). `game`: its folder or the
// root of its archive. Then Kyty's look at the best copy, where that is still to be made (upscale/qssr/lookByItself.h). Returns at once.
void TakeQssr(const std::filesystem::path& game);
// The work of it. `tell`, on a thread of its own: what is known of the copy and of the last run with QSSR, and once more when Kyty has looked at the copy.
void TakeCopy(const std::filesystem::path& game, std::function<void(const Upscale::Qssr::CopyFacts&)> tell);
// For Emulator::qssr: QSSR beside the running title, from the copy that Kyty has (upscale/qssr/host.h). It loads nothing yet. `title`: its id, for the mark of the run.
Upscale::InFrame* MakeQssr(std::string title);
// The game ends in order, and Kyty with it, or goes on as another program: an upscaler that works in the game's frame is stopped first, for its next start asks
// whether the last run with it ended so. GameWillEnd asks it to and does not wait, so whatever else has to end can do so meanwhile. GameEnds waits until it has:
// two seconds at most from the first of the two on, and none without such a one.
void GameWillEnd();
void GameEnds();
// A signal ends the process, and the GPU has finished all that it was given: for such an upscaler that is an end in order, too. It may wait for the disk.
void EndsWithTheGpuIdle();
// The same on the process's own way out (exit, a restart as another program), where the GPU is stopped after GameEnds: by then it has got through what it had not in
// those two seconds. It comes here from a failed check of Kyty's too, so it counts only after GameWillEnd.
void GameEndedWithTheGpuIdle();

// kyty_emulator --qssr-check, without a game running (upscale/qssr/check.h). It writes to stdout; the answer is the program's.
// `functions`: Kyty's (Libs::InitAll). `walk`: the translator's look at commands (native_gpu/libraryCall.h).
// `missing`: only what the copy has no yes for.
int CheckQssr(const Loader::SymbolDatabase& functions, Gpu::CallWalk walk, bool missing);

} // namespace Picture::Run
