#ifndef EMULATOR_INCLUDE_EMULATOR_STEAM_GRIP_HAPTICS_H_
#define EMULATOR_INCLUDE_EMULATOR_STEAM_GRIP_HAPTICS_H_

#include <cstdint>

// A title's DualSense haptics (the pad's vibration audio port) play on the grip actuators of a Steam Controller (2026)
// as PCM, instead of being reduced to the rumble motors. On by default; KYTY_STEAM_GRIP_HAPTICS=0 turns it off.
// Only for a pad SDL reports as 28DE:1302 (USB) or 28DE:1304 (wireless dongle), on that pad's own hidraw node (SDL's
// path for it, checked for the ids and output report 0x88), so with several Steam Controllers each plays its own.
// Bluetooth (28DE:1303) is not measured on Linux and keeps the rumble. Protocol (reports 0x86 / 0x88, mu-law,
// 31 samples per grip, rates) from RenHDrum's research
// (docs/research/08-steam-controller-haptics.md, measured by iafx; LiveHaptics); the code is Kyty's own.
// Level: the game's signal x the controller profile's "Haptics strength" (vibration; the one control the player has,
// Home menu and Decky) x KYTY_STEAM_GRIP_GAIN (default 0.56, -5 dB against a DualSense; 0 to 4). The variable is a
// calibration for testing and has no menu or Decky row.
namespace Libs::Controller::SteamGrip {

// Whether `controller` (an SDL joystick instance id) is a Steam Controller (2026) whose grips take the haptics.
bool Claims(int controller);
// Queues `frames` stereo frames (left, right; already scaled by the title's volume) at `freq` Hz. Returns the
// microseconds they cover, or 0 when the grips did not take them. `speaker`: the frames are the pad speaker port
// (KYTY_STEAM_GRIP_SPEAKER=1), mixed with the haptics on both grips (mono) instead of replacing them.
uint64_t Queue(int controller, const float* stereo, uint32_t frames, uint32_t freq, bool speaker = false);
// Whether the pad speaker port (on PS5 the DualSense's speaker, e.g. radio chatter) plays on the grips of
// `controller`, mixed with the haptics, instead of on the main output. Off by default: the pad menu's "Speaker on
// grips" (grip_speaker in the Steam Controller profile) decides, else KYTY_STEAM_GRIP_SPEAKER=1. Read at each call.
// KYTY_STEAM_GRIP_SPEAKER_GAIN (default 1.0, 0 to 4) scales it on top of the grip gain.
bool SpeakerEnabled(int controller);
// Whether `controller` is a Steam Controller (2026) by USB or dongle and grip haptics are on (KYTY_STEAM_GRIP_HAPTICS
// not 0): the pad menu offers the grip rows for it.
bool Supported(int controller);
// Whether `controller` is a Steam Controller (2026) on the wireless receiver (28DE:1304) with grip haptics on.
bool OnReceiver(int controller);
// Whether its grips get 8 kHz mono (report 0x89) over the receiver instead of 4 kHz stereo (0x88): the pad menu's
// "Receiver audio" (receiver_mono in the profile), else KYTY_STEAM_GRIP_PUCK_MONO=1. Off by default. Read when the
// grip sender starts.
bool ReceiverMono(int controller);
// The grip sender of `controller` stops and starts again with the current settings at the next sound (a gap of
// ~0.2 s), e.g. after "Receiver audio" changed. Nothing happens for a pad without a sender.
void Restart(int controller);
// Whether the grips played haptics in the last 250 ms (the pad's rumble motors are left alone meanwhile).
bool Busy(int controller);
// A haptic tick on one side of a Steam Controller (2026) (side 1 left, 2 right: SDL's controller_structs.h), the
// controller's own effect (output report 0x82, command 1), `gain_db` relative to its default. For trackpad clicks; works
// without the grip sender, on the pad's own hidraw node (SDL's path, checked like the grips'). False when the pad is not
// a Steam Controller (2026) by USB or dongle, or the write failed.
bool Tick(int controller, int side, int gain_db);
// The pad disconnected: its claim goes and its grip sender stops (joined at the next claim or at shutdown).
void Forget(int controller);
void Shutdown();

} // namespace Libs::Controller::SteamGrip

#endif // EMULATOR_INCLUDE_EMULATOR_STEAM_GRIP_HAPTICS_H_
