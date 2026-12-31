#ifndef EMULATOR_INCLUDE_EMULATOR_LIBS_PADPROFILES_H_
#define EMULATOR_INCLUDE_EMULATOR_LIBS_PADPROFILES_H_

#include <SDL3/SDL_gamepad.h>

#include <cstdint>
#include <string>
#include <string_view>

// Controller profiles: settings and button mapping per kind of controller (all Steam Controllers, all DualSenses, all
// Xbox pads, one kind of a headset's controllers, or one USB id), kept in ~/.config/KytyPS5-Native/controllers/<kind> and changed from the Home menu.
//
// File format, a line each (the menu writes it; it can be edited by hand while no game runs):
//   vibration=30                     rumble and haptics strength in percent; absent: the global setting (Steam
//                                    Controllers: half of it, see kSteamVibrationShown)
//   trigger_effects=66               adaptive trigger strength in percent (DualSense)
//   speaker_volume=12                controller speaker volume in percent (DualSense; 100 is the PS5 slider's middle)
//   trackpad_click=50                trackpad click feedback in percent (Steam Controller; absent: 100, 0: off)
//   light_brightness=50              light bar brightness in percent, 10-100 (100 Bright, 50 Medium, 20 Dim; absent:
//                                    100); a DualSense's player lights take the nearest of their own three levels
//   stick_dead_zone=10               both sticks: this percent of the way from the centre is rest, 0-30 (absent: 0,
//                                    off); the way behind it is stretched
//   trigger_start=10                 L2 and R2: up to this percent of its way a trigger is not pulled, 0-50 (absent: 0)
//   trigger_end=80                   from this percent on it is fully pulled, 50-100 (absent: 100). Both before the
//                                    mapping: LeftTrigger=L2@128 gives 128 from there on
//   grip=1                           a headset's controllers, for a title that has them as Sense controllers: how the grip
//                                    gives L1 and R1. 0: pulled half of the way (absent), 1: pressed on beyond the
//                                    pull, where it has a second stage, 2: not at all, where there is a bumper
//   hand_angle=5                     a headset's controllers (not with KYTY_VR_HAND_POSE=0): they point so many degrees
//                                    higher, -30 to 30 (absent: 0)
//   grip_speaker=1                   the pad speaker port plays on the grips (Steam Controller (2026)); 0: on the
//                                    main output; absent: KYTY_STEAM_GRIP_SPEAKER decides (off unless 1)
//   receiver_mono=1                  over the wireless receiver, 8 kHz mono to both grips instead of 4 kHz stereo
//                                    (Steam Controller (2026)); absent: KYTY_STEAM_GRIP_PUCK_MONO decides (off)
//   PPSA07631.vibration=60           one game's strength or switch: any key above, same values, over the line for
//                                    every game (absent: the line for every game decides)
//   map.LeftPaddle1=L2               for every game: this source (keymap source names) gives this control
//   PPSA07631.map.LeftTrigger=L2@128 for one game, over the line for every game. @0-255: the L2 / R2 value
//   PPSA07631.map.Misc1=Disabled     the source does nothing
// A source without a line keeps the keymap's entry (Pad: lines in the emulator config). Lines of other games are kept
// as they are when the menu rewrites the file.
//
// A strength or switch is, first found: this game's line, the line for every game, the global setting (strengths) or
// the env variable (switches). The Home menu's controller page has the mapping page's "Applies to" choice (this game,
// the default when the game is known, or all games) and writes that layer; stepping this game's value to Default
// removes its line, and the line for every game decides again.
//
// The game is the basename of KYTY_MENU_SETTINGS (the run script's ~/.config/KytyPS5-Native/menu/<title id>). Without
// it, mappings for one game are not offered. KYTY_PAD_PROFILES overrides the directory (tests).
//
// Shipped defaults: the game's title-defaults/<title id>.json (beta/title-defaults in the source; looked for next to
// the emulator binary, then in /usr/share/kytyps5-native, like the run script does; KYTY_TITLE_DEFAULTS_DIR overrides
// the directory) can map sources for a kind of controller, and set grip and hand_angle of a headset's, so the game needs no setup on it:
//   "controllers": { "steam": { "LeftTrigger": "L2@128", "LeftPaddle1": "L2" }, "headset": { "grip": 1 } }
// The file is never written. A source's mapping is, first found: the user's line for this game, the shipped line for
// this game, the user's line for every game, the keymap.
// The user's line for this game replaces a shipped one (Disabled turns it off); removing it brings the shipped one back. grip and hand_angle likewise; no other strength
// is looked for in the shipped file.
//
// A headset's controllers: each kind has a file of its own, "headset-" and what OpenXR calls it ("headset-touch_controller"). A kind without one begins with
// the lines of the file "headset", as it was when all of them shared that; "headset" in a title's defaults is for all kinds that it does not name.

namespace Libs::Controller::PadProfiles {

enum class Strength {
	Vibration,
	TriggerEffects,
	SpeakerVolume,
	TrackpadClick,
	LightBrightness,
	StickDeadZone,
	TriggerStart,
	TriggerEnd,
	Grip,
	HandAngle, // counted from its least: 0 is 30 degrees down (HandAngle below)
	Count
};

// Steam Controllers: the Home menu and the Decky plugin show the vibration line times this (a line of 50 shows as
// 100%, 100 as 200%), and without a line their haptics and rumble play at the global setting divided by it, shown
// as the global setting's percent (100% unless changed). The line keeps its meaning: percent of full strength.
constexpr int kSteamVibrationShown = 2;

// The kind a pad belongs to: "steam" (Valve, USB vendor 28DE), "dualsense" (SDL's PS5 type), "xbox" (SDL's Xbox 360
// and Xbox One types), else "usb-vvvv-pppp".
std::string KindFor(uint16_t vendor, uint16_t product, SDL_GamepadType type);
// The menu's name for a kind: "Steam Controllers", "DualSense controllers", ...
std::string KindLabel(std::string_view kind);

// A pad connects (its kind is known from then on, and its profile is read) or disconnects.
void NotePad(int id, uint16_t vendor, uint16_t product, SDL_GamepadType type);
void ForgetPad(int id);
// The pad that a headset's controllers are together: kind "headset-<which>", or "headset" when that is not known. Again with others, when they change.
void NoteHeadset(int id, std::string_view which = {});
[[nodiscard]] bool IsHeadset(std::string_view kind);
// "" when the pad has not been noted.
std::string PadKind(int id);

// The game's title id, "" when unknown.
const std::string& Title();

// Percent for the pad's kind in this game (this game's line, else the line for every game), -1: the global setting.
int  StrengthPercent(int id, Strength strength);
// Sets the line for every game; -1 removes it. Values are bounded to the key's range (vibration, trigger_effects
// 0-100; speaker_volume, trackpad_click 0-200; light_brightness 10-100; stick_dead_zone 0-30; trigger_start 0-50;
// trigger_end 50-100; grip 0-2; hand_angle 0-60 for -30 to 30 degrees, as -1 is no line).
void SetStrengthPercent(int id, Strength strength, int percent);
// One layer only (this game: title true), -1 when it has no line. Setting this game's layer needs a known title.
int  StrengthPercentIn(int id, Strength strength, bool title);
// What the title's defaults set for this game, -1: nothing.
int  ShippedStrength(int id, Strength strength);
// How many degrees higher a headset's controllers are to point, in this game.
int  HandAngle(int id);
constexpr int kHandAngleLeast = -30;
void SetStrengthPercentIn(int id, Strength strength, bool title, int percent);

// Switches for the pad's kind, kept like the strengths (same layers): -1 (no line) leaves the default (an env
// variable), else 0 off, 1 on. Set values are bounded to 0-1.
enum class Option { GripSpeaker, ReceiverMono, Count };
int  OptionValue(int id, Option option);
void SetOptionValue(int id, Option option, int value);
int  OptionValueIn(int id, Option option, bool title);
void SetOptionValueIn(int id, Option option, bool title, int value);

// The mapping of one source (a keymap source name), in the order above. "" when no layer has a line (the keymap's
// entry).
std::string Target(int id, std::string_view source);
// The shipped line for this game, "" when there is none.
std::string ShippedTarget(int id, std::string_view source);
// The line in one layer only (this game: title true), "" when there is none.
std::string TargetIn(int id, std::string_view source, bool title);
// Sets (target non-empty) or removes the line in one layer, and saves the file.
void SetTarget(int id, std::string_view source, bool title, std::string_view target);
// Removes every mapping line of one layer, and saves the file.
void ResetMapping(int id, bool title);
// True when the pad's kind has any mapping line, in any layer (shipped included).
bool HasMapping(int id);

// Goes up on every change, for caches and the menu.
uint64_t Revision();

// Tests: forget every pad and profile, read the environment again.
void ResetForTests();

// The menu's lists. Sources: keymap source names with the SDL button or axis they come from (only those the pad has
// are offered). Targets: what a source can give; "" is the keymap's entry.
struct SourceInfo {
	const char*       name;
	const char*       label;
	SDL_GamepadButton button; // SDL_GAMEPAD_BUTTON_INVALID for a trigger
	SDL_GamepadAxis   axis;   // SDL_GAMEPAD_AXIS_INVALID for a button
};
struct TargetInfo {
	const char* target;
	const char* label;
};
extern const SourceInfo kSources[];
extern const int        kSourceCount;
extern const TargetInfo kTargets[];
extern const int        kTargetCount;

} // namespace Libs::Controller::PadProfiles

#endif /* EMULATOR_INCLUDE_EMULATOR_LIBS_PADPROFILES_H_ */
