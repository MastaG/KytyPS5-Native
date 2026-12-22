#ifndef KYTY_LOADER_GRAPHICS_SETTINGS_H_
#define KYTY_LOADER_GRAPHICS_SETTINGS_H_

// PPSA38500 (01.002.001 and 01.003.001, one address table per version) graphics settings: the game's own quality tiers and tunables, read back from its globals
// and, when the user asks for it, changed through byte-checked code patches at start (restart settings) or writes to its
// globals at a flip (live settings).
//
// Ported from David's (dmorazasanchez) KytyPS5-Native fork, commit e1dbd8364 "Beta 14: independent per-game graphics
// settings" (src/loader/graphicsSettings.{h,cpp}; the PPSA38500 part is unchanged through b1fdfccaa, v0.1.5). The patch sites,
// fingerprints and globals are his; the LOD lock's 13 sites are credited in his code to an "Issue #20". Changed here: PPSA38500
// only; read only by default through a per-title file (below); a live apply writes only the settings that changed and
// gives a setting back to the game only while our value is still in place (his wrote every live setting's start-of-game
// value back on each apply); read-only sharpening diagnostics; no cheat/preset conflict scan, smoke test, last-working
// snapshot or file redirection.
//
// Settings file: KYTY_GRAPHICS_SETTINGS=<path to a JSON file>, or when unset ~/.config/KytyPS5-Native/graphics/
// <title id>.graphics.json, created as {} for PPSA38500. KYTY_GRAPHICS_SETTINGS=0 (or off), any other title, or another
// build of the executable: nothing in the game is read or written and OnFrameBoundary is one relaxed atomic load. A file
// holding {} only reads: values go to the log, and with the variable set also to <path>.status.json with the
// sharpening chain. Format (the same as David's launcher writes):
//   {"schema": "kyty-graphics-settings-v1", "title_id": "PPSA38500", "version": "01.002.001",
//    "values": {"directional_shadow_map": 3, "sharpen_enabled": true, "lod_scale": 1.2}}

#include <cstdint>
#include <string>
#include <vector>

namespace Loader {

struct Program;

namespace GraphicsSettings {

enum class ApplyMode : uint8_t {
	Live,    // a write to a game global at the next flip
	Restart, // a code patch in the game's ApplySettings, applied at start
};

enum class ControlKind : uint8_t {
	Toggle,
	Selector,
	FloatSlider,
	IntSlider,
};

struct SettingView {
	std::string id;
	std::string category;
	std::string label;
	std::string description;
	ControlKind kind       = ControlKind::Toggle;
	ApplyMode   apply_mode = ApplyMode::Restart;
	bool        has_override        = false; // in effect (or saved, for a restart setting)
	bool        staged_has_override = false; // chosen in the menu, not applied yet
	bool        effective_known     = false;
	bool        original_known      = false;
	bool        pending_restart     = false;
	bool        overwritten_by_game = false; // a live value of ours the game has since replaced
	std::string formatted_staged;            // what the menu row shows
	std::string formatted_effective;         // read from the game's memory ("n/a" when not readable)
	std::string formatted_original;          // the game's own value, read before any change of ours ("" unknown)
};

struct MenuSnapshot {
	bool                     active = false; // a settings file is loaded and the game matched
	std::string              game_name;
	std::string              status_message;
	std::string              last_action_message;
	bool                     has_staged_changes  = false;
	bool                     any_pending_restart = false;
	std::vector<SettingView> settings;
};

// RuntimeLinker::Execute, after the game's patches and before its entry: matches the title, version and code
// fingerprints, loads the settings file and applies the restart patches it asks for.
void Initialize(Program* main_program);
void Clear();

// Every flip request (VideoOutSubmitFlip, SubmitFlipFromGpu, VideoOutDriver::SubmitEopFlip: sceVideoOutSubmitEopFlip
// and libSceAgc's SetFlip, which calls the driver directly). One relaxed load when inactive.
void OnFrameBoundary();

// The in-game menu (window thread). None of these touch the game's memory: live changes are written at the next flip.
[[nodiscard]] MenuSnapshot Snapshot();
[[nodiscard]] uint64_t     Revision() noexcept; // changes when Snapshot() would show something new
bool                       StageStep(const std::string& id, int delta);
bool                       ApplyStaged(std::string* message);
bool                       SaveConfig(std::string* message);
bool                       RestoreGameValues(std::string* message);
void                       RefreshReadbackNow();

} // namespace GraphicsSettings

} // namespace Loader

#endif // KYTY_LOADER_GRAPHICS_SETTINGS_H_
