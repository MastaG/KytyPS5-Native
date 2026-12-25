#include "common/liveFlags.h"
#include "common/logging/log.h"
#include "libs/dialog.h"
#include "libs/dialogState.h"
#include "libs/errno.h"
#include "libs/libs.h"
#include "libs/saveDataInfo.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// The save-data dialog (sceSaveDataDialog): a list of saves, a question or message, an error, a progress bar. Whatever it answers can make
// a title overwrite or delete a save, so Yes and OK come from the player's button only. How nine titles read the answers, and which answers
// are safe in all of them: journal 2026-12-25 (their code); the layouts and the types' meaning are from Project Ariel's notes, which have
// them from titles' code, PS4 headers and other emulators. What a console answers for Circle, and its words, are not known.
namespace Libs::Dialog::SaveDataDialog {

LIB_NAME("SaveDataDialog", "SaveDataDialog");

namespace {

enum class Mode : int32_t { List = 1, UserMessage = 2, SystemMessage = 3, ErrorCode = 4, ProgressBar = 5 };
enum class Purpose : int32_t { Save = 1, Load = 2, Delete = 3 };

constexpr int RESULT_OK        = 0;
constexpr int RESULT_CANCELLED = 1;
constexpr int BUTTON_NONE      = 0;
constexpr int BUTTON_YES       = 1; // and OK
constexpr int BUTTON_NO        = 2;

// GetResult before the player has answered (another emulator's value; the titles read end on any error).
constexpr int ERROR_NOT_FINISHED = static_cast<int>(0x80b80005u);

struct DirName {
	char data[32];
};

struct Param {
	uint8_t     base_param[48];
	int32_t     size;
	int32_t     mode;
	int32_t     purpose;
	uint32_t    pad0;
	const void* animation;
	const void* items;
	const void* user_message;
	const void* system_message;
	const void* error_code;
	const void* progress_bar;
	void*       user_data;
	const void* option;
	const void* wizard;
	uint8_t     reserved[16];
};

struct Items {
	int32_t        user_id;
	uint32_t       pad0;
	const void*    title_id; // 10 characters
	const DirName* dir_names;
	uint32_t       count;
	uint32_t       pad1;
	const void*    new_item; // first word: its title
	int32_t        focus;
	uint32_t       pad2;
	const void*    focus_dir_name;
	int32_t        style;
	uint8_t        reserved[36];
};

struct UserMessage {
	int32_t     button_type;
	int32_t     message_type;
	const char* text;
	uint8_t     reserved[32];
};

struct ProgressBar {
	uint32_t    type;
	uint32_t    pad0;
	const char* text;
	int32_t     built_in_text;
	uint8_t     reserved[28];
};

struct Result {
	int32_t  mode;
	int32_t  result;
	int32_t  button_id;
	uint32_t pad0;
	void*    dir_name;
	void*    param;
	void*    user_data;
	uint8_t  reserved[32];
};

static_assert(sizeof(Param) == 0x98 && offsetof(Param, mode) == 0x34 && offsetof(Param, items) == 0x48 && offsetof(Param, user_data) == 0x70);
static_assert(sizeof(Items) == 0x60 && offsetof(Items, new_item) == 0x20 && offsetof(Items, focus_dir_name) == 0x30);
static_assert(sizeof(UserMessage) == 0x30 && sizeof(ProgressBar) == 0x30 && sizeof(Result) == 0x48);

struct Answer {
	int result = RESULT_CANCELLED;
	int button = BUTTON_NONE;
};

struct Row {
	std::string        name; // empty: a new save
	SaveData::SaveInfo info;
	std::string        when;
};

struct Box {
	State::DialogState state;
	bool               polled    = true;  // UpdateStatus has said "running" at least once
	bool               held      = false; // it has only just, although the answer was in: finished at the next one
	Mode               mode      = Mode::SystemMessage;
	Purpose            purpose   = Purpose::Save;
	void*              user_data = nullptr;
	std::string        text;
	// Buttons and rows are what the player picks from, never both; answers[i] is button i's.
	std::vector<std::string> buttons;
	std::vector<Answer>      answers;
	std::vector<Row>         rows;
	int                      focus = 0;
	int                      bar   = -1; // percent
	// Circle: its answer, and the word for it in the hint ("" and false: it does nothing).
	bool        circle = false;
	Answer      circle_answer;
	std::string circle_label;
	// What GetResult gives.
	Answer             answer;
	std::string        name;
	bool               has_info = false;
	SaveData::SaveInfo info;
};
Box g_box; // under State::Mutex()

// KYTY_SAVE_DIALOG=0: nothing is shown and everything is declined: no save chosen, No to a question, OK to a message. (Before 2026-12-25 it
// was the first save and Yes, which overwrites and deletes.) Read once.
bool ShowDialogs() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_SAVE_DIALOG");
		return v == nullptr || std::atoi(v) != 0;
	}();
	return on;
}

void Ask(std::string first, std::string second, bool first_is_ok) {
	g_box.buttons = {std::move(first), std::move(second)};
	// OK / Cancel cancels; the No of a question is an answer.
	const Answer other = first_is_ok ? Answer {RESULT_CANCELLED, BUTTON_NONE} : Answer {RESULT_OK, BUTTON_NO};
	g_box.answers      = {{RESULT_OK, BUTTON_YES}, other};
	// No question of this dialog is harmless: the button that changes nothing has the focus.
	g_box.focus         = 1;
	g_box.circle        = true;
	g_box.circle_answer = other;
	g_box.circle_label  = g_box.buttons.back();
}

void Tell() {
	g_box.buttons       = {"OK"};
	g_box.answers       = {{RESULT_OK, BUTTON_YES}};
	g_box.circle        = true;
	g_box.circle_answer = g_box.answers.front();
}

// "No space": a title may go on and delete saves to make room when it is told OK; Circle is its way out.
void TellNoSpace() {
	Tell();
	g_box.circle_answer = {RESULT_CANCELLED, BUTTON_NONE};
	g_box.circle_label  = "Cancel";
}

const char* ByPurpose(const char* save, const char* load, const char* remove) {
	return g_box.purpose == Purpose::Load ? load : g_box.purpose == Purpose::Delete ? remove : save;
}

void SetSystemMessage(int type, const std::string& save_title) {
	const std::string named = save_title.empty() ? std::string() : "\n\n" + save_title;
	switch (type) {
		case 1:
			g_box.text = "There is no saved data.";
			Tell();
			break;
		case 2:
			g_box.text = ByPurpose("Save now?", "Load this saved data?", "Delete the saved data?") + named;
			Ask("Yes", "No", false);
			break;
		case 3:
			g_box.text = "There is saved data here already. Overwrite it?" + named;
			Ask("Yes", "No", false);
			break;
		case 4:
			g_box.text = "There is not enough free space to save.";
			TellNoSpace();
			break;
		case 5: g_box.text = ByPurpose("Saving...", "Loading...", "Deleting..."); break; // up until the title closes it
		case 6:
			g_box.text = "The saved data is corrupted.";
			Tell();
			break;
		case 7:
			g_box.text = ByPurpose("Saved.", "Loaded.", "Deleted.");
			Tell();
			break;
		case 8:
			g_box.text = "There is not enough free space to save. The game can go on without saving.";
			TellNoSpace();
			break;
		case 10:
			g_box.text = "The saved data is corrupted and will be deleted.";
			Ask("OK", "Cancel", true);
			break;
		case 11:
			g_box.text = "The saved data is corrupted. New saved data will be made.";
			Ask("OK", "Cancel", true);
			break;
		case 13:
			g_box.text = "The saved data is corrupted and will be restored.";
			Ask("OK", "Cancel", true);
			break;
		case 14:
			g_box.text = "The saved data takes more space than the game may use.";
			Tell();
			break;
		default:
			g_box.text = "The game shows a message about saved data that Kyty does not know (type " + std::to_string(type) + ").";
			Tell();
			break;
	}
}

void SetUserMessage(const UserMessage& user) {
	g_box.text = State::ReadTitleText(user.text);
	switch (user.button_type) {
		case 1: Ask("Yes", "No", false); break;
		case 2: break;
		case 3: Ask("OK", "Cancel", true); break;
		default: Tell(); break;
	}
}

std::string LocalTime(int64_t seconds) {
	const auto time = static_cast<std::time_t>(seconds);
	std::tm    local {};
	char       text[32] {};
#ifdef _WIN32
	const bool ok = _localtime64_s(&local, &time) == 0;
#else
	const bool ok = localtime_r(&time, &local) != nullptr;
#endif
	return seconds > 0 && ok && std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local) != 0 ? text : "";
}

std::string TitleId(const Items& items) {
	return State::ReadTitleText(items.title_id, 10);
}

// The names of an items block that are not empty, in the title's order. A title may give a count without an array.
std::vector<std::string> Names(const Items& items) {
	std::vector<std::string> names;
	for (uint32_t i = 0; items.dir_names != nullptr && i < std::min(items.count, 1024u); i++) {
		if (auto name = State::ReadTitleText(&items.dir_names[i], sizeof(DirName)); !name.empty()) {
			names.push_back(std::move(name));
		}
	}
	return names;
}

int FocusRow(const Items& items) {
	const auto& rows = g_box.rows;
	const int   last = static_cast<int>(rows.size()) - 1;
	const int   head = !rows.empty() && rows.front().name.empty() && last > 0 ? 1 : 0; // the first save
	const auto  best = [&](bool newest) {
		int found = head;
		for (int i = head; i <= last; i++) {
			const auto a = rows[static_cast<size_t>(i)].info.mtime, b = rows[static_cast<size_t>(found)].info.mtime;
			found        = (newest ? a > b : a < b) ? i : found;
		}
		return found;
	};
	switch (items.focus) {
		case 1:
		case 3: return last;
		case 2: return head;
		case 4: return best(true);
		case 5: return best(false);
		case 6: {
			const auto name = State::ReadTitleText(items.focus_dir_name, sizeof(DirName));
			const auto at   = std::find_if(rows.begin(), rows.end(), [&](const Row& r) { return !name.empty() && r.name == name; });
			return at != rows.end() ? static_cast<int>(at - rows.begin()) : 0;
		}
		default: return 0;
	}
}

void SetList(const Items& items, bool back) {
	// Unreal hands over a new-item block for loading and deleting as well: only saving can make one.
	if (items.new_item != nullptr && g_box.purpose == Purpose::Save) {
		Row row;
		row.info.title = State::ReadTitleText(State::ReadTitleBlock<const void*>(items.new_item), 128);
		if (row.info.title.empty()) {
			row.info.title = "New saved data";
		}
		g_box.rows.push_back(std::move(row));
	}
	const auto title_id = TitleId(items);
	for (auto& name: Names(items)) {
		Row row;
		if (!SaveData::DescribeSave(items.user_id, title_id, name, &row.info)) {
			continue;
		}
		row.when = LocalTime(row.info.mtime);
		if (row.info.title.empty()) {
			row.info.title = name;
		}
		row.name = std::move(name);
		g_box.rows.push_back(std::move(row));
	}
	if (g_box.rows.empty()) {
		g_box.text = "There is no saved data.";
		Tell();
		g_box.answers.front() = g_box.circle_answer = {RESULT_CANCELLED, BUTTON_NONE}; // nothing was chosen
		return;
	}
	g_box.text         = ByPurpose("Where to save?", "Which save to load?", "Which save to delete?");
	g_box.focus        = std::clamp(FocusRow(items), 0, static_cast<int>(g_box.rows.size()) - 1);
	g_box.circle       = back;
	g_box.circle_label = back ? "Back" : "";
}

std::string Describe(int type) {
	const char* kind = g_box.purpose == Purpose::Save ? "save" : g_box.purpose == Purpose::Load ? "load" : g_box.purpose == Purpose::Delete ? "delete" : "?";
	std::string what = "save data (" + std::string(kind) + "), ";
	switch (g_box.mode) {
		case Mode::List: return what + "list of " + std::to_string(g_box.rows.size());
		case Mode::UserMessage: return what + "message, buttons " + std::to_string(type);
		case Mode::SystemMessage: return what + "message of the console, type " + std::to_string(type);
		case Mode::ErrorCode: return what + "error";
		case Mode::ProgressBar: return what + "progress bar";
	}
	return what + "mode " + std::to_string(static_cast<int>(g_box.mode));
}

// What a title gets when nobody can answer: nothing chosen, No, OK to a message that only tells.
Answer Declined() {
	return g_box.mode == Mode::List ? Answer {} : g_box.circle ? g_box.circle_answer : Answer {RESULT_OK, BUTTON_NONE};
}

void SetStatus(int status, std::unique_lock<std::mutex>& lock) {
	if (ShowDialogs()) {
		State::SetStatus(g_box.state, status, lock);
	} else {
		g_box.state.status = status;
	}
}

void Reset() {
	const auto state = g_box.state;
	g_box            = {};
	g_box.state      = state;
}

// One line of live.log when the title takes a dialog away that the player has not answered.
void LogTakenAway(const char* call) {
	if (Shown()) {
		Common::Live::Stat((std::string("[dialog] save data, taken away by the title (") + call + ") before an answer").c_str());
	}
}

void SetBar(int percent) {
	percent = std::clamp(percent, 0, 100);
	if (g_box.bar >= 0 && g_box.bar != percent) {
		g_box.bar = percent;
		if (Shown()) {
			State::Redraw();
		}
	}
}

} // namespace

bool Shown() {
	return ShowDialogs() && g_box.state.status == State::RUNNING;
}

bool GetHostSnapshot(SystemDialog::HostSnapshot* snapshot) {
	if (!Shown()) {
		return false;
	}
	*snapshot            = {};
	snapshot->kind       = g_box.rows.empty() ? SystemDialog::Kind::Message : SystemDialog::Kind::SaveList;
	snapshot->generation = g_box.state.generation;
	snapshot->text       = g_box.text;
	snapshot->buttons    = g_box.buttons;
	snapshot->focus      = g_box.focus;
	snapshot->bar        = static_cast<float>(g_box.bar) / 100.0f;
	snapshot->circle     = g_box.circle_label;
	for (const auto& row: g_box.rows) {
		snapshot->rows.push_back({row.info.title, row.info.sub_title, row.info.detail, row.when});
	}
	return true;
}

bool HostAnswer(uint64_t generation, int button, std::unique_lock<std::mutex>& lock) {
	const int count = static_cast<int>(g_box.rows.empty() ? g_box.buttons.size() : g_box.rows.size());
	if (!Shown() || generation != g_box.state.generation || button < 0 || button > count || (button == 0 && !g_box.circle)) {
		return false;
	}
	const auto at = static_cast<size_t>(std::max(button - 1, 0));
	std::string said;
	if (button == 0) {
		g_box.answer = g_box.circle_answer;
		said         = "Circle";
	} else if (!g_box.rows.empty()) {
		const auto& row = g_box.rows[at];
		g_box.answer    = {RESULT_OK, BUTTON_YES};
		g_box.name      = row.name;
		g_box.info      = row.info;
		g_box.has_info  = !row.name.empty();
		said            = row.name.empty() ? "a new save" : "save '" + row.name + "'";
	} else {
		g_box.answer = g_box.answers[at];
		said         = g_box.buttons[at];
	}
	Common::Live::Stat(("[dialog] save data, answered: " + said + " (result " + std::to_string(g_box.answer.result) + ", button " +
	                    std::to_string(g_box.answer.button) + ")").c_str());
	SetStatus(State::FINISHED, lock);
	return true;
}

int KYTY_SYSV_ABI SaveDataDialogInitialize() {
	PRINT_NAME();

	std::unique_lock lock(State::Mutex());
	LogTakenAway("Initialize");
	Reset();
	SetStatus(State::INITIALIZED, lock);

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogGetStatus() {
	PRINT_NAME();

	std::scoped_lock lock(State::Mutex());
	return g_box.state.status == State::FINISHED && (!g_box.polled || g_box.held) ? State::RUNNING : g_box.state.status;
}

int KYTY_SYSV_ABI SaveDataDialogUpdateStatus() {
	PRINT_NAME();

	// Titles want to see it running once before it is finished, however quick the answer was.
	std::scoped_lock lock(State::Mutex());
	const bool seen = std::exchange(g_box.polled, true);
	g_box.held      = g_box.state.status == State::FINISHED && !seen;
	return g_box.held ? State::RUNNING : g_box.state.status;
}

int KYTY_SYSV_ABI SaveDataDialogGetResult(void* result) {
	PRINT_NAME();

	std::scoped_lock lock(State::Mutex());
	if (Shown()) {
		return ERROR_NOT_FINISHED;
	}
	if (result != nullptr) {
		auto* r      = static_cast<Result*>(result);
		r->mode      = static_cast<int32_t>(g_box.mode);
		r->result    = g_box.answer.result;
		r->button_id = g_box.answer.button;
		r->user_data = g_box.user_data;
		// A new save, or none, has an empty name. The buffers are the title's and may be missing.
		if (r->dir_name != nullptr) {
			std::snprintf(static_cast<DirName*>(r->dir_name)->data, sizeof(DirName), "%s", g_box.name.c_str());
		}
		if (r->param != nullptr && g_box.has_info) {
			std::memcpy(r->param, g_box.info.param.data(), g_box.info.param.size());
		}
	}

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogOpen(const void* param) {
	PRINT_NAME();

	std::unique_lock lock(State::Mutex());
	if (g_box.state.status == State::RUNNING) { // the new one takes the place of the one that is up
		LogTakenAway("Open");
		SetStatus(State::FINISHED, lock);
		if (!lock.owns_lock()) {
			lock.lock();
		}
	}
	Reset();
	g_box.polled = false;
	if (param == nullptr) {
		SetStatus(State::FINISHED, lock);
		return OK;
	}
	const auto p = State::ReadTitleBlock<Param>(param);
	LOGF("\t size    = %d\n"
	     "\t mode    = %d\n"
	     "\t purpose = %d\n",
	     p.size, p.mode, p.purpose);
	g_box.mode       = static_cast<Mode>(p.mode);
	g_box.purpose    = static_cast<Purpose>(p.purpose);
	g_box.user_data  = p.user_data;
	const bool back  = State::ReadTitleBlock<uint32_t>(p.option) != 1; // the option block's first word: 1 takes Back away
	const auto items = State::ReadTitleBlock<Items>(p.items);
	int        type  = 0;
	switch (g_box.mode) {
		case Mode::List: SetList(items, back); break;
		case Mode::UserMessage: {
			const auto user = State::ReadTitleBlock<UserMessage>(p.user_message);
			type            = user.button_type;
			SetUserMessage(user);
			break;
		}
		case Mode::SystemMessage: {
			type = State::ReadTitleBlock<int32_t>(p.system_message);
			// Named only when it can be no other: for "delete?" Unreal hands over all saves, not the one it means.
			SaveData::SaveInfo info;
			const auto         names = Names(items);
			const bool         one   = names.size() == 1 && SaveData::DescribeSave(items.user_id, TitleId(items), names.front(), &info);
			SetSystemMessage(type, one ? info.title + (info.sub_title.empty() ? "" : "\n" + info.sub_title) : std::string());
			break;
		}
		case Mode::ErrorCode: {
			char text[96];
			std::snprintf(text, sizeof(text), "An error has occurred with the saved data.\n\nError code: 0x%08X", State::ReadTitleBlock<uint32_t>(p.error_code));
			g_box.text = text;
			Tell();
			break;
		}
		case Mode::ProgressBar: {
			const auto bar = State::ReadTitleBlock<ProgressBar>(p.progress_bar);
			g_box.text     = State::ReadTitleText(bar.text);
			if (g_box.text.empty()) {
				g_box.text = bar.built_in_text == 2 ? "Restoring the saved data..." : ByPurpose("Saving...", "Loading...", "Deleting...");
			}
			g_box.bar = 0;
			break;
		}
		default:
			g_box.text = "The game asks something about saved data that Kyty does not know (mode " + std::to_string(p.mode) + ").";
			Tell();
			break;
	}
	const bool waits = ShowDialogs() || g_box.mode == Mode::ProgressBar;
	if (!waits) {
		g_box.answer = Declined();
	}
	State::LogBox(Describe(type), g_box.text, g_box.buttons,
	              ShowDialogs() ? "shown" : waits ? "not shown (KYTY_SAVE_DIALOG=0)" : "not shown, declined (KYTY_SAVE_DIALOG=0)");
	SetStatus(waits ? State::RUNNING : State::FINISHED, lock);

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogClose(const void* close_param) {
	PRINT_NAME();

	LOGF("\t close_param = 0x%016" PRIx64 "\n", reinterpret_cast<uint64_t>(close_param));

	std::unique_lock lock(State::Mutex());
	if (g_box.state.status == State::RUNNING) {
		// Not the player's answer: never a Yes.
		if (!g_box.buttons.empty() || !g_box.rows.empty()) {
			LogTakenAway("Close");
		}
		g_box.answer = g_box.mode == Mode::ProgressBar ? Answer {RESULT_OK, BUTTON_NONE} : Declined();
	}
	g_box.polled = true;
	SetStatus(State::FINISHED, lock);

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogIsReadyToDisplay() {
	PRINT_NAME();

	return 1;
}

int KYTY_SYSV_ABI SaveDataDialogTerminate() {
	PRINT_NAME();

	std::unique_lock lock(State::Mutex());
	LogTakenAway("Terminate");
	Reset();
	SetStatus(State::NONE, lock);

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogProgressBarInc(int target, uint32_t delta) {
	PRINT_NAME();

	LOGF("\t target = %d\n"
	     "\t delta  = %u\n",
	     target, delta);

	std::scoped_lock lock(State::Mutex());
	SetBar(g_box.bar + static_cast<int>(std::min(delta, 100u)));

	return OK;
}

int KYTY_SYSV_ABI SaveDataDialogProgressBarSetValue(int target, uint32_t rate) {
	PRINT_NAME();

	LOGF("\t target = %d\n"
	     "\t rate   = %u\n",
	     target, rate);

	std::scoped_lock lock(State::Mutex());
	SetBar(static_cast<int>(std::min(rate, 100u)));

	return OK;
}

} // namespace Libs::Dialog::SaveDataDialog
