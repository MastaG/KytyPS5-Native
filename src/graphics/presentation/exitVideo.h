#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_EXITVIDEO_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_EXITVIDEO_H_

struct SDL_Window;

namespace Libs::Graphics {

// `kyty_emulator --play-video <file>`: the launch wrapper plays the exit video with it while the game
// shuts down. A missing file plays nothing.
int PlayExitVideo(const char* path);

// Called when the user leaves the game from the in-game menu: creates the file named by KYTY_EXIT_MARKER,
// so the wrapper can start the exit video at once. Nothing without the variable.
void MarkUserExit();
// It was called.
bool UserLeft();

// Restart game (the in-game menu): the launch wrapper names the exit status it starts the game again on in
// KYTY_RESTART_EXIT_CODE (kytyps5-run.sh gives 75). This parses it: 0 when the variable is missing or holds no usable
// status, and then the menu has no Restart game row. Usable: 2 to 125 in decimal, other than 65 (a fatal error's
// _Exit(321)) and 70 (the native GPU watch's exit); 0, 1 and 126 and up are taken by a normal exit, LoadExec,
// the shell and signals.
inline int ParseRestartExitCode(const char* text) {
	if (text == nullptr || *text == '\0') {
		return 0;
	}
	int value = 0;
	for (const char* c = text; *c != '\0'; ++c) {
		if (*c < '0' || *c > '9' || value > 125) {
			return 0;
		}
		value = value * 10 + (*c - '0');
	}
	return value >= 2 && value <= 125 && value != 65 && value != 70 ? value : 0;
}

// KYTY_RESTART_EXIT_CODE parsed once (0: no restart offered).
int RestartExitCode();

// The in-game menu's Restart game, confirmed: the exit that follows (the same one as Exit game's) returns
// RestartExitCode() instead of 0. Nothing when no restart is offered.
void MarkUserRestart();

// The status of the normal exit (the window loop ended): 0, or RestartExitCode() after MarkUserRestart().
int GameExitStatus();

// Under gamescope: sets STEAM_GAME on the window to the app id the launch wrapper names in
// KYTY_GAMESCOPE_APPID (gamescope shows only the windows of the app in front), so the wrapper needs no
// tool to find the window. Nothing without the variable or off X11.
void MarkGamescopeWindow(SDL_Window* window);

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_EXITVIDEO_H_
