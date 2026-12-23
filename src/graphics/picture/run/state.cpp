#include "graphics/picture/run/state.h"

#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/run/desk.h"

namespace NativeUpscaler {

// The first: the others read them while they are made, and some log. Never freed: the run's threads go on until the process has gone.
Picture::Run::Title&     g_title    = *new Picture::Run::Title(kEmulator, InputProven);
const Control::Switches& g_switches = g_title.Switches();

Picture::Run::Choices& g_choices = *new Picture::Run::Choices(g_title, kEmulator);
Control::Refusal      g_refusal; // the upscaler ApplySettings did not take

// ---- Kyty-owned GPU memory: code + descriptor tables (uncached) and linear staging (cached) ------
Picture::Run::OwnPage&    g_page   = *new Picture::Run::OwnPage(g_title);
Picture::Run::Guides&     g_guides = *new Picture::Run::Guides(g_title, g_choices, g_page, kEmulator, [] { return g_frames.StageFacts(); });
Picture::Run::HudPicture& g_hud    = *new Picture::Run::HudPicture(g_title, g_choices, g_guides, g_page);

// One of each for the process, never freed: their threads run until it has gone.
Picture::Run::Upscaler& g_upscaler = *new Picture::Run::Upscaler(g_title, g_choices, g_guides, g_page, kEmulator, [] { g_frames.StartWorker(); });
Picture::Run::Frames&      g_frames = *new Picture::Run::Frames(g_title, g_choices, g_page, g_guides, g_hud, g_upscaler, kEmulator, FirstPacketTaken);
Picture::Run::FlipPairing& g_flips = *new Picture::Run::FlipPairing(g_guides);

} // namespace NativeUpscaler
