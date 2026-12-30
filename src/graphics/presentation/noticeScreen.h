#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_NOTICESCREEN_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_NOTICESCREEN_H_

#include <memory>
#include <string>
#include <vector>

struct SDL_Renderer;

namespace Libs::Graphics {

// What the full-screen notice shows (progressScreen.h): KEY=VALUE lines of the file the launch wrapper or Kyty writes.
struct NoticeStatus {
	bool                     present = false;
	int                      percent = -1; // a setup's progress; -1: none yet
	std::string              state   = "running"; // running, done, failed, cancelled: a setup. ended: why a game ended
	std::string              title;        // the headline
	std::string              note;         // the grey text under it
	std::string              again;        // of a game that ended: what Cross does, in two words; "": no button prompts
	std::string              left;         // a setup: the time left, in words; "": not known
	std::string              text;         // a setup's step; of a game that ended, the reason in technical words
	std::string              face = "calm"; // the cat: calm, crash, memory, gpu, missing
	std::string              game, game_id, game_version;
	std::string              log;    // the log's path, or that there is none
	std::vector<std::string> report; // the QR code's lines (report=), and after them as many flags (flag=) as fit
	std::vector<std::string> flags;
};
NoticeStatus ReadNotice(const char* path);

// A setup's button prompts, which the player's presses change, not the file (setupPrompt.h): that it can be cancelled, the question whether to,
// and that it is being stopped.
enum class NoticePrompt { None, Cancel, Question, Stopping };

// What the button prompts name: Cross and Circle, drawn (both empty), or a letter for another pad's buttons in these places, or a key's name.
struct NoticeKeys {
	std::string yes, no;
};

// The QR code's text: Kyty's build, the report's lines, the flags. At most kNoticeReportBytes, so that a phone still reads the
// code from a photo of the screen; the flags that do not fit are counted.
constexpr size_t kNoticeReportBytes = 425; // a version 13 code: 69 modules a side
std::string      NoticeReport(const NoticeStatus& status, const std::string& build, const std::string& driver);

// Draws the notice: laid out for 16:9, in shares of the width, so the same picture at every size.
class NoticeScreen {
public:
	// `assets`: the folder with the cat's pictures (end-screen) and Kyty's own fonts (fonts), for a system without the menu's.
	// A picture that is not there leaves its place empty; without any font the text comes in SDL's own.
	NoticeScreen(SDL_Renderer* renderer, std::string assets, std::string build, std::string driver);
	~NoticeScreen();
	NoticeScreen(const NoticeScreen&)            = delete;
	NoticeScreen& operator=(const NoticeScreen&) = delete;
	void Draw(const NoticeStatus& status, double seconds, NoticePrompt prompt = NoticePrompt::None, const NoticeKeys& keys = {});

private:
	struct Impl;
	std::unique_ptr<Impl> m;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_NOTICESCREEN_H_
