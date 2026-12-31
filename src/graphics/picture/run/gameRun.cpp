#include "graphics/picture/run/gameRun.h"

#include "graphics/picture/run/emulator.h"

namespace Picture::Run {

GameRun::GameRun(const Emulator& emulator)
    : title(emulator, [this] { changes.InputProven(); }), choices(title, emulator), page(title), tone(title, choices, page),
      guides(title, choices, page, emulator, [this] { return frames.StageFacts(); }), hud(title, choices, guides, page),
      upscaler(title, choices, guides, page, emulator, [this] { frames.StartWorker(); }),
      frames(title, choices, page, guides, hud, upscaler, emulator, [this] { changes.FirstPacketTaken(); }), flips(guides),
      changes(title, choices, guides, upscaler, frames, emulator), notices(title, choices, guides, hud, upscaler, frames, changes, tone, emulator),
      menu_room(title, choices, guides, upscaler, {}) {}

} // namespace Picture::Run
