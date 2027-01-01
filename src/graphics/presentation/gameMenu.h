#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_GAMEMENU_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_GAMEMENU_H_

#include "graphics/presentation/keyboardKeys.h"
#include "graphics/presentation/overlayLive.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

union SDL_Event;
struct ImFont;
struct ImTextureData;

namespace Libs::Graphics {

// The in-game menu (KytyPS5-Native): the PS button, Share and Options together, or F10 opens it over
// the game, as the PS5's own menu. Resume, monitoring (the performance overlay) and leaving the game,
// all from a gamepad, with nothing of Steam running.

// The title ends as by the menu's Exit game: the run script plays the exit video, and nothing is said of a crash. Any thread.
void ExitGame();

// Window thread. True when the event was the menu's (the game does not get it). Button releases
// always go on to the game, so nothing stays held there while the menu is open.
bool ProcessGameMenuInput(const SDL_Event& event);

// Window thread. The menu does not get this pad's buttons for now: nothing counts as held on it any more, for its release would not be heard.
void                   GameMenuMissesPad(int pad);
[[nodiscard]] bool     GameMenuOpen() noexcept;
// Window thread, after ProcessGameMenuInput: 1 the menu has just opened (the game is to see every pad at
// rest), 2 it has just closed (the game is to see the sticks and triggers as they are now), 0 nothing to do. Once each.
[[nodiscard]] int      TakeGameMenuPadSync() noexcept;
[[nodiscard]] uint64_t GameMenuRevision() noexcept;
// The overlay loads the menu's font and hands it over (null: ImGui's own font).
void                   SetGameMenuFont(ImFont* font) noexcept;
// The menu's font (null before SetGameMenuFont): the performance overlay draws with it too.
[[nodiscard]] ImFont*  GameMenuFont() noexcept;
// The running game from param.sfo: its name (the trademark signs dropped, past 48 bytes cut at a character), title
// ID and version; empty until param.sfo has been loaded (read again until then). Present thread.
struct RunningTitleInfo {
	std::string name;
	std::string id;
	std::string version;
};
[[nodiscard]] const RunningTitleInfo& RunningTitle() noexcept;
// What the game renders at, what upscales it and to what, as it runs now (PictureLine): the performance overlay's line. Kept by GameMenuTick; empty until known. Any thread.
[[nodiscard]] std::string GamePictureLine();
// The same in parts, for the new overlay (overlayLive.h). Nothing until known. Any thread.
[[nodiscard]] std::optional<OverlayLive::PictureNow> GameOverlayPicture();
// The local time as HH:MM.
[[nodiscard]] std::string ClockNow();
// Present thread: the overlay is to draw a frame although nothing shows (the menu just closed and its trophy icons
// are still to be released by the backend).
[[nodiscard]] bool     GameMenuWantsFrame() noexcept;
// Present thread, every overlay frame (also when nothing draws): the menu file's move to the image pipeline's keys
// once at start (Picture::Control::MigrateMenu); the plan file for the Decky plugin (every 5 s when it changed).
void                   GameMenuTick() noexcept;
// On unless KYTY_FALLBACK_TICK=0: GameMenuTick also from a present with no overlay and from a direct flip, four
// times a second at most, so a fallback's notice, the upscaler row's fallback (NativeUpscaler::FallbackTick) and the
// plan file do not wait for an overlay to show (gaps.md G95). Any thread; a tick that finds another running is skipped.
// KYTY_FALLBACK_TICK=2: the same four ticks a second from a thread of their own (kyty-menu-tick), started by the first
// call here, so the present and flip threads carry none of it. GameMenuTick logs its cost (KYTY_FALLBACK_TICK_LOG).
void                   GameMenuIdleTick() noexcept;
// Present thread, inside the ImGui frame: a PNG decoded and shrunk to px x px (area average), registered with ImGui
// as a user texture; null when it cannot be decoded. Shared by the menu's trophy list and the trophy popup.
[[nodiscard]] std::unique_ptr<ImTextureData> DecodeMenuIcon(const std::vector<std::byte>& png, int px);

// The game's message box (Libs::Dialog::SystemDialog, Kind::Message) as one of the menu's dialog cards; the boxes with a title (sign-in, error,
// Kyty's own notice) too. Present thread, as DrawGameMenu.
struct MessageCard {
	std::string              title; // empty: the text is the message itself
	std::string              text;
	std::vector<std::string> buttons;
	int                      focus  = 0;
	float                    bar    = -1.0f; // 0..1: a progress bar
	float                    scroll = 0.0f;  // pixels
	std::string              circle;         // what Circle does, for the hint; empty: not said
};
struct MessageCardResult {
	int   hovered    = -1;   // the button under the mouse
	float max_scroll = 0.0f; // 0: the text fits
};
MessageCardResult DrawMessageCard(const MessageCard& message, vk::Extent2D extent);
// The game's list of saves (Kind::SaveList) in the same style: the rows around the one with the focus, its details under them. Gives the
// row under the mouse, -1 for none.
struct SaveCardRow {
	std::string title;
	std::string sub_title;
	std::string detail;
	std::string when;
};
int DrawSaveListCard(const std::string& title, const std::vector<SaveCardRow>& rows, int focus, const std::string& circle, vk::Extent2D extent);

// The on-screen keyboard (keyboardKeys.h) in the same style, in the place the title gives it: nothing behind it is darkened, the title shows
// there what the text is for. Gives the key under the mouse.
struct KeyboardCard {
	std::string            title; // empty: none
	std::u16string         text;
	size_t                 caret = 0; // in `text`
	std::string            hint;      // in place of an empty text
	std::string            count;     // "3 / 16"; empty: not said
	bool                   multiline = false;
	bool                   pad       = true; // the title lets a controller type
	const Keyboard::Rows*  rows      = nullptr;
	Keyboard::At           focus;
	float                  x = 0, y = 0, width = 0, height = 0;
	float                  scale = 1.0f; // 1: a picture of 2160 lines
};
std::optional<Keyboard::At> DrawKeyboardCard(const KeyboardCard& card);

// The code that a new device has to type (link/linkedDevices.h), over the game and over the menu: in tiles of its own at the top, away from `device`, the name that this
// device gives itself.
void DrawCodeCard(const std::string& code, const std::string& device, const PerformanceOverlayEdges& performance, vk::Extent2D extent); // below the overlay where they would meet

// Present thread, between ImGui::NewFrame() and ImGui::Render().
void DrawGameMenu(vk::Extent2D extent);

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_GAMEMENU_H_
