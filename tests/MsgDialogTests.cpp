#include "libs/dialog.h"
#include "libs/saveDataInfo.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

// The title's message boxes (sceMsgDialog): first as they are by default (shown, the player answers), then, as a fresh image, with
// KYTY_MSG_DIALOG=0 (never seen, the first button at once).

namespace Loader::Timer {
double GetTimeMs() {
	return 0.0;
}
} // namespace Loader::Timer

namespace Libs::SaveData {
bool DescribeSave(int32_t, std::string_view, std::string_view, SaveInfo*) {
	return false;
}
} // namespace Libs::SaveData

namespace {

namespace Msg  = Libs::Dialog::MsgDialog;
namespace Host = Libs::Dialog::SystemDialog;

struct Labels {
	const char* first;
	const char* second;
	uint8_t     reserved[32];
};
struct UserMessage {
	int32_t       button_type;
	uint32_t      pad0;
	const char*   text;
	const Labels* labels;
	uint8_t       reserved[24];
};
struct Bar {
	int32_t     type;
	uint32_t    pad0;
	const char* text;
	uint8_t     reserved[64];
};
struct System {
	int32_t type;
	uint8_t reserved[32];
};
struct Param {
	uint8_t            base[48];
	uint64_t           size;
	int32_t            mode;
	uint32_t           pad0;
	const UserMessage* user;
	const Bar*         bar;
	const System*      system;
	int32_t            user_id;
	uint8_t            reserved[44];
};
struct Result {
	int32_t mode;
	int32_t result;
	int32_t button;
	uint8_t reserved[32];
};
static_assert(sizeof(Param) == 0x88 && offsetof(Param, mode) == 0x38 && offsetof(Param, user) == 0x40);
static_assert(sizeof(Result) == 44);

constexpr int NONE = 0, INITIALIZED = 1, RUNNING = 2, FINISHED = 3;

int g_changes = 0;

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "MsgDialogTests: failed: %s\n", text);
		std::abort();
	}
}

int Status() {
	Check(Msg::MsgDialogUpdateStatus() == Msg::MsgDialogGetStatus(), "both status calls agree");
	return Msg::MsgDialogGetStatus();
}

void OpenUser(int button_type, const char* text, const Labels* labels = nullptr) {
	const UserMessage user {button_type, 0, text, labels, {}};
	const Param       param {{}, sizeof(Param), 1, 0, &user, nullptr, nullptr, 0, {}};
	Check(Msg::MsgDialogOpen(&param) == 0, "open a message");
}

void OpenBar(const char* text) {
	const Bar   bar {0, 0, text, {}};
	const Param param {{}, sizeof(Param), 2, 0, nullptr, &bar, nullptr, 0, {}};
	Check(Msg::MsgDialogOpen(&param) == 0, "open a progress bar");
}

int Button(int mode = 1) {
	Result result {-1, -1, -1, {}};
	Check(Msg::MsgDialogGetResult(&result) == 0 && result.result == 0 && result.mode == mode, "the result of a finished box");
	return result.button;
}

Host::HostSnapshot Shown() {
	Host::HostSnapshot snapshot {};
	Check(Host::GetHostSnapshot(&snapshot) && snapshot.kind == Host::Kind::Message && Host::GetVisualState().active, "the box is shown");
	return snapshot;
}

bool Hidden() {
	Host::HostSnapshot snapshot {};
	return !Host::GetHostSnapshot(&snapshot) && !Host::GetVisualState().active;
}

void Unseen() {
	Check(Msg::MsgDialogInitialize() == 0 && Status() == INITIALIZED, "initialize");
	OpenUser(1, "Delete the saved game?");
	Check(Status() == FINISHED && Button() == 1 && Hidden(), "unseen: over at once, first button");
	OpenBar("Copying");
	Check(Status() == RUNNING && Hidden(), "unseen: a bar runs until the title closes it");
	Check(Msg::MsgDialogProgressBarSetValue(0, 50) == 0 && Msg::MsgDialogClose() == 0 && Status() == FINISHED, "unseen: the title closes it");
	Check(Msg::MsgDialogOpen(nullptr) == 0 && Status() == FINISHED, "unseen: no parameter");
	Check(Msg::MsgDialogTerminate() == 0 && Status() == NONE, "terminate");
	Check(g_changes == 0, "unseen: nothing was announced to the overlay");
}

void Buttons() {
	struct Case {
		int         type;
		size_t      count;
		const char* first;
		const char* last;
		int         focus;
	};
	for (const Case& c: {Case {0, 1, "OK", "OK", 0}, Case {1, 2, "Yes", "No", 0}, Case {3, 2, "OK", "Cancel", 0}, Case {4, 2, "Yes", "No", 1},
	                     Case {77, 1, "OK", "OK", 0}}) {
		for (int answer = 0; answer <= static_cast<int>(c.count); answer++) {
			OpenUser(c.type, "Line one\nLine two");
			const auto box = Shown();
			Check(box.text == "Line one\nLine two" && box.buttons.size() == c.count && box.buttons.front() == c.first &&
			          box.buttons.back() == c.last && box.focus == c.focus && box.bar < 0.0f,
			      "text, buttons and focus of the type");
			Result early {7, 7, 7, {}};
			Check(Status() == RUNNING && Msg::MsgDialogGetResult(&early) != 0 && early.button == 7, "no result before the answer");
			Check(!Host::HostAnswer(box.generation + 1, 1) && !Host::HostAnswer(box.generation, 3) && !Host::HostAnswer(box.generation, -1) &&
			          !Host::HostClose(box.generation) && Status() == RUNNING,
			      "an answer that is not one of this box's changes nothing");
			Check(Host::HostAnswer(box.generation, answer) && Status() == FINISHED && Hidden(), "the answer ends it");
			Check(Button() == (answer == 0 ? static_cast<int>(c.count) : answer), "the button's position; Circle is the last one");
			Check(!Host::HostAnswer(box.generation, 1), "answered once");
		}
	}
	const Labels labels {"Neu starten", "Zur\xc3\xbc" "ck", {}};
	OpenUser(9, "?", &labels);
	Check(Shown().buttons == std::vector<std::string> {"Neu starten", "Zur\xc3\xbc" "ck"}, "the title's own labels");
	Check(Host::HostAnswer(Shown().generation, 2) && Button() == 2, "the second label");
}

void WithoutButtons() {
	OpenUser(2, "Please wait");
	Check(Shown().buttons.empty() && !Host::HostAnswer(Shown().generation, 0) && !Host::HostAnswer(Shown().generation, 1), "nothing to press");
	Check(Msg::MsgDialogClose() == 0 && Status() == FINISHED && Hidden(), "the title closes it");

	OpenBar("Copying");
	const auto start = Host::GetVisualState().revision;
	Check(Shown().bar == 0.0f && Shown().text == "Copying", "a bar starts at 0");
	Msg::MsgDialogProgressBarSetValue(0, 40);
	Msg::MsgDialogProgressBarInc(0, 5);
	Check(Shown().bar > 0.449f && Shown().bar < 0.451f && Host::GetVisualState().revision == start + 2, "each step is drawn");
	Msg::MsgDialogProgressBarSetValue(0, 45);
	Check(Host::GetVisualState().revision == start + 2, "the same value is not");
	Msg::MsgDialogProgressBarInc(0, 0xffffffffu);
	Check(Shown().bar == 1.0f, "a bar ends at 100");
	Msg::MsgDialogProgressBarSetMsg(0, "Done");
	Check(Shown().text == "Done" && Msg::MsgDialogClose() == 0 && Hidden() && Button(2) == 1, "a new text, then closed");
}

void ReplaceAndTerminate() {
	OpenUser(1, "first");
	const auto first = Shown();
	OpenUser(0, "second");
	Check(Shown().text == "second" && Shown().generation != first.generation && !Host::HostAnswer(first.generation, 1), "a new box takes its place");
	Check(Msg::MsgDialogTerminate() == 0 && Status() == NONE && Hidden(), "terminate takes it down");
	const System system {6, {}};
	const Param  param {{}, sizeof(Param), 3, 0, nullptr, nullptr, &system, 1000, {}};
	Check(Msg::MsgDialogOpen(&param) == 0 && !Shown().text.empty() && Shown().buttons.size() == 1, "a message of the console");
	Check(Host::HostAnswer(Shown().generation, 1) && Button(3) == 1, "its one button");
}

// Texts at the end of readable memory: what is there is taken, nothing faults.
void TextEdges() {
	const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
	auto*      area = static_cast<char*>(mmap(nullptr, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
	Check(area != MAP_FAILED && mprotect(area + 2 * page, page, PROT_NONE) == 0, "two pages and a hole");
	std::memset(area, 'a', 2 * page);
	const char* text = area + 2 * page - 1000;
	OpenUser(0, text);
	Check(Shown().text.size() <= 1000 && Shown().text.size() >= 744, "a text without an end stops at the hole");
	area[2 * page - 1] = '\0';
	OpenUser(0, text);
	Check(Shown().text == std::string(999, 'a'), "a text that ends at the last byte is whole");
	OpenUser(0, area + 2 * page + 8);
	Check(Shown().text.empty(), "a pointer into the hole is an empty text");
	OpenUser(0, nullptr);
	Check(Shown().text.empty() && Host::HostAnswer(Shown().generation, 0), "no text");
	munmap(area, 3 * page);
}

} // namespace

int main(int argc, char** argv) {
	Host::SetVisibilityCallback([] { g_changes++; });
	(void)argc;
	if (const char* v = std::getenv("KYTY_MSG_DIALOG"); v != nullptr && v[0] == '0') {
		Unseen();
		std::printf("MsgDialogTests: all passed\n");
		return 0;
	}
	Check(Msg::MsgDialogInitialize() == 0 && Hidden(), "initialize");
	Buttons();
	WithoutButtons();
	ReplaceAndTerminate();
	TextEdges();
	std::printf("MsgDialogTests: passed, again with KYTY_MSG_DIALOG=0\n");
	std::fflush(stdout);
	setenv("KYTY_MSG_DIALOG", "0", 1);
	execv("/proc/self/exe", argv);
	std::perror("execv");
	return 1;
}
