// What the start of a game and the game's own threads tell a game's run. These may wait and read files.
#pragma once

#include <cstdint>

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

} // namespace Picture::Run
