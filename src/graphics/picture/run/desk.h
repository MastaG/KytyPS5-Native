// A change of the player's choices during play, by the menu or by the automatic start: what has to stop, to start or to be forgotten for it.
#pragma once

namespace NativeUpscaler {

void FirstPacketTaken(); // (told by Picture::Run::Frames, on RECORD)
void InputProven(); // (told by Picture::Run::Title, on a thread of its own)

} // namespace NativeUpscaler
