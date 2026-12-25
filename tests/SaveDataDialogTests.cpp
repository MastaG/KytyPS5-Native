#include "libs/dialog.h"
#include "libs/saveDataInfo.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

namespace Loader::Timer {
double GetTimeMs() {
	return 0.0;
}
} // namespace Loader::Timer

// Three saves: "A", "B" (the newest) and "C" (the oldest); any other name is one whose parameters cannot be read.
namespace Libs::SaveData {
bool DescribeSave(int32_t user_id, std::string_view title_id, std::string_view dir_name, SaveInfo* info) {
	*info = {};
	if (user_id != 1000 || title_id != "PPSA00000" || (dir_name != "A" && dir_name != "B" && dir_name != "C")) {
		return false;
	}
	info->title     = "Save " + std::string(dir_name);
	info->sub_title = "Chapter";
	info->detail    = "Details";
	info->mtime     = dir_name == "A" ? 2000000 : dir_name == "B" ? 3000000 : 1000000;
	info->param.fill(static_cast<std::byte>(dir_name[0]));
	return true;
}
} // namespace Libs::SaveData

namespace {
namespace Save = Libs::Dialog::SaveDataDialog;
namespace Host = Libs::Dialog::SystemDialog;

struct BaseParam {
	uint64_t size;
	uint8_t  reserved[36];
	uint32_t magic;
};

struct Items {
	int32_t     user_id;
	uint32_t    pad0;
	const void* title_id;
	const void* dir_names;
	uint32_t    dir_names_num;
	uint32_t    pad1;
	const void* new_item;
	int32_t     focus_pos;
	uint32_t    pad2;
	const void* focus_dir_name;
	int32_t     item_style;
	uint8_t     reserved[36];
};

struct UserMessage {
	int32_t     button_type;
	int32_t     message_type;
	const char* message;
	uint8_t     reserved[32];
};

struct Param {
	BaseParam    base;
	int32_t      size;
	int32_t      mode;
	int32_t      display_type;
	uint32_t     pad0;
	void*        animation;
	Items*       items;
	UserMessage* user_message;
	void*        system_message;
	void*        error_code;
	void*        progress_bar;
	void*        user_data;
	void*        option;
	void*        wizard;
	uint8_t      reserved[16];
};

static_assert(sizeof(BaseParam) == 48);
static_assert(sizeof(Items) == 96);
static_assert(sizeof(Param) == 152);
static_assert(offsetof(Param, items) == 72);
static_assert(offsetof(Param, user_data) == 112);

bool CheckLatestStatus(const char* stage) {
	const int updated = Save::SaveDataDialogUpdateStatus();
	const int current = Save::SaveDataDialogGetStatus();
	if (updated != current) {
		std::fprintf(stderr,
		             "SaveDataDialogTests: %s: UpdateStatus returned %d but the current "
		             "status is %d\n",
		             stage, updated, current);
		return false;
	}
	return true;
}

bool CheckStatus(int actual, int expected, const char* stage) {
	if (actual != expected) {
		std::fprintf(stderr, "SaveDataDialogTests: %s: expected %d, got %d\n", stage, expected,
		             actual);
		return false;
	}
	return true;
}

bool TestRunningThenFinished(Param& param) {
	bool passed = CheckStatus(Save::SaveDataDialogOpen(&param), 0, "Open");
	for (int poll = 0; poll < 3; ++poll) {
		passed =
		    CheckStatus(Save::SaveDataDialogGetStatus(), 2, "peek before first update") && passed;
	}
	passed = CheckStatus(Save::SaveDataDialogUpdateStatus(), 2, "first update") && passed;
	for (int poll = 0; poll < 3; ++poll) {
		passed =
		    CheckStatus(Save::SaveDataDialogGetStatus(), 2, "peek after first update") && passed;
	}
	passed = CheckStatus(Save::SaveDataDialogUpdateStatus(), 3, "second update") && passed;
	passed = CheckStatus(Save::SaveDataDialogGetStatus(), 3, "finished peek") && passed;
	passed = CheckStatus(Save::SaveDataDialogUpdateStatus(), 3, "finished update") && passed;
	return passed;
}

bool TestCloseAndReset(Param& param) {
	bool passed = CheckStatus(Save::SaveDataDialogOpen(&param), 0, "Open before Close");
	passed =
	    CheckStatus(Save::SaveDataDialogClose(nullptr), 0, "Close before first poll") && passed;
	passed = CheckStatus(Save::SaveDataDialogUpdateStatus(), 3, "poll after Close") && passed;
	passed = CheckStatus(Save::SaveDataDialogGetStatus(), 3, "peek after Close") && passed;
	passed = TestRunningThenFinished(param) && passed;

	passed = CheckStatus(Save::SaveDataDialogOpen(&param), 0, "Open before Terminate") && passed;
	passed = CheckStatus(Save::SaveDataDialogUpdateStatus(), 2, "poll before Terminate") && passed;
	passed = CheckStatus(Save::SaveDataDialogTerminate(), 0, "Terminate while running") && passed;
	passed = CheckStatus(Save::SaveDataDialogGetStatus(), 0, "peek after Terminate") && passed;
	passed = CheckStatus(Save::SaveDataDialogUpdateStatus(), 0, "poll after Terminate") && passed;
	passed = CheckStatus(Save::SaveDataDialogInitialize(), 0, "reinitialize") && passed;
	passed = CheckStatus(Save::SaveDataDialogUpdateStatus(), 1, "initialized update") && passed;
	passed = TestRunningThenFinished(param) && passed;
	return passed;
}

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "SaveDataDialogTests: failed: %s\n", text);
		std::abort();
	}
}

struct Result {
	int32_t  mode;
	int32_t  result;
	int32_t  button;
	uint32_t pad0;
	char*    name;
	uint8_t* param;
	void*    user_data;
	uint8_t  reserved[32];
};
static_assert(sizeof(Result) == 0x48);

// A dialog as a title fills it, and what came back.
struct Dialog {
	char                    title_id[16] = "PPSA00000";
	std::vector<char>       names;
	int32_t                 system[12] {};
	int32_t                 error[9] {};
	uint32_t                option[9] {};
	const char*             new_item[7] {};
	Items                   items {};
	UserMessage             user {};
	Param                   param {};
	char                    name[33] {};
	std::vector<uint8_t>    info = std::vector<uint8_t>(0x530, 0xee);

	Dialog(int mode, int purpose, const std::vector<std::string>& saves) {
		names.resize(saves.size() * 32);
		for (size_t i = 0; i < saves.size(); i++) {
			std::strcpy(&names[i * 32], saves[i].c_str());
		}
		items.user_id       = 1000;
		items.title_id      = title_id;
		items.dir_names     = names.empty() ? nullptr : names.data();
		items.dir_names_num = static_cast<uint32_t>(saves.size());
		param.size          = sizeof(Param);
		param.mode          = mode;
		param.display_type  = purpose;
		param.items         = &items;
		param.user_message  = &user;
		param.system_message = system;
		param.error_code    = error;
		param.option        = option;
		param.user_data     = this;
	}
	Host::HostSnapshot Open() {
		Check(Save::SaveDataDialogOpen(&param) == 0, "open");
		Host::HostSnapshot shown {};
		Check(Host::GetHostSnapshot(&shown) && Host::GetVisualState().active, "it is shown");
		::Result early {9, 9, 9, 0, name, info.data(), nullptr, {}};
		Check(Save::SaveDataDialogGetResult(&early) != 0 && early.result == 9 && early.button == 9, "no result before the answer");
		return shown;
	}
	// The result once finished: "result,button,name".
	std::string Result() {
		Check(Save::SaveDataDialogUpdateStatus() == 2, "a title sees it running once, however quick the answer was");
		Check(Save::SaveDataDialogUpdateStatus() == 3 && Save::SaveDataDialogUpdateStatus() == 3 && Save::SaveDataDialogGetStatus() == 3, "then finished");
		std::strcpy(name, "untouched");
		::Result r {9, 9, 9, 0, name, info.data(), nullptr, {}};
		Check(Save::SaveDataDialogGetResult(&r) == 0 && r.mode == param.mode && r.user_data == this, "mode and user data come back");
		::Result bare {};
		Check(Save::SaveDataDialogGetResult(&bare) == 0, "a result without buffers");
		return std::to_string(r.result) + "," + std::to_string(r.button) + "," + name;
	}
	std::string Answer(int button) {
		const auto shown = Open();
		Check(!Host::HostAnswer(shown.generation + 1, 1) && !Host::HostAnswer(shown.generation, 99), "an answer that is not this one's");
		Check(Host::HostAnswer(shown.generation, button), "the answer is taken");
		Check(!Host::GetVisualState().active && !Host::HostAnswer(shown.generation, button), "and only once");
		return Result();
	}
};

// Whatever overwrites or deletes comes from the first button only; Circle, the focus and the title's own Close never do.
void Questions() {
	for (int type: {2, 3}) {
		for (int purpose: {1, 2, 3}) {
			Dialog d(3, purpose, {"A"});
			d.system[0] = type;
			const auto shown = d.Open();
			Check(shown.kind == Host::Kind::Message && shown.buttons == std::vector<std::string> {"Yes", "No"} && shown.focus == 1 && shown.circle == "No" &&
			          shown.text.find("Save A") != std::string::npos, "a question: No has the focus, the save is named");
			Check(d.Answer(1) == "0,1,", "Yes");
			Check(d.Answer(2) == "0,2,", "No");
			Check(d.Answer(0) == "0,2,", "Circle is No");
			d.Open();
			Save::SaveDataDialogClose(nullptr);
			Check(Save::SaveDataDialogUpdateStatus() == 3, "closed by the title");
			::Result r {};
			Check(Save::SaveDataDialogGetResult(&r) == 0 && r.button != 1, "closing is not a Yes");
		}
	}
	Dialog all(3, 3, {"A", "B", "C"});
	all.system[0] = 2;
	Check(all.Open().text.find("Save ") == std::string::npos, "with several saves none is named");
	Save::SaveDataDialogClose(nullptr);

	Dialog user(2, 1, {});
	user.user.button_type = 1;
	user.user.message     = "Corrupted. Delete?";
	Check(user.Open().text == "Corrupted. Delete?" && user.Open().focus == 1, "the title's own question");
	Check(user.Answer(1) == "0,1," && user.Answer(2) == "0,2," && user.Answer(0) == "0,2,", "its answers");
	user.user.button_type = 3;
	Check(user.Answer(1) == "0,1," && user.Answer(2) == "1,0," && user.Answer(0) == "1,0,", "OK / Cancel");
	user.user.button_type = 0;
	Check(user.Answer(1) == "0,1," && user.Answer(0) == "0,1,", "OK alone");
}

void Messages() {
	for (int type: {4, 8}) {
		Dialog d(3, 1, {});
		d.system[0] = type;
		Check(d.Open().circle == "Cancel" && d.Answer(1) == "0,1," && d.Answer(0) == "1,0,", "no space: Circle is the way out");
	}
	for (int type: {6, 7, 14, 0, 77}) {
		Dialog d(3, 1, {});
		d.system[0] = type;
		Check(d.Open().buttons.size() == 1 && d.Answer(1) == "0,1," && d.Answer(0) == "0,1,", "a message with OK");
	}
	for (int type: {10, 11, 13}) {
		Dialog d(3, 1, {});
		d.system[0] = type;
		Check(d.Open().focus == 1 && d.Answer(1) == "0,1," && d.Answer(0) == "1,0,", "a corrupted save: nothing without OK");
	}
	Dialog error(4, 1, {});
	error.error[0] = static_cast<int32_t>(0x809f0008u);
	Check(error.Open().text.find("0x809F0008") != std::string::npos && error.Answer(1) == "0,1,", "an error's code");
	Dialog busy(3, 1, {});
	busy.system[0] = 5;
	const auto shown = busy.Open();
	Check(shown.buttons.empty() && !Host::HostAnswer(shown.generation, 0) && !Host::HostAnswer(shown.generation, 1), "in progress: nothing to press");
	Save::SaveDataDialogClose(nullptr);
}

void Lists() {
	Dialog load(1, 2, {"A", "broken", "", "B", "C"});
	load.new_item[0]     = "ignored";
	load.param.items     = &load.items;
	load.items.new_item  = load.new_item;
	auto shown = load.Open();
	Check(shown.kind == Host::Kind::SaveList && shown.rows.size() == 3 && shown.rows[1].title == "Save B" && shown.rows[1].sub_title == "Chapter" &&
	          !shown.rows[1].when.empty() && shown.circle == "Back" && shown.focus == 0, "loading: the saves that can be read, no new one");
	Check(load.Answer(2) == "0,1,B" && load.info[0] == 'B' && load.info[0x52f] == 'B', "the chosen save: its name and parameters");
	load.info.assign(0x530, 0xee);
	Check(load.Answer(0) == "1,0," && load.info[0] == 0xee, "Circle chooses none");
	struct Focus {
		int position;
		int row;
	};
	for (const Focus f: {Focus {0, 0}, Focus {1, 2}, Focus {2, 0}, Focus {3, 2}, Focus {4, 1}, Focus {5, 2}, Focus {6, 1}, Focus {99, 0}}) {
		load.items.focus_pos      = f.position;
		load.items.focus_dir_name = "B";
		Check(load.Open().focus == f.row, "the row with the focus");
	}
	load.option[0] = 1;
	shown          = load.Open();
	Check(shown.circle.empty() && !Host::HostAnswer(shown.generation, 0), "a list one cannot leave with Circle");
	Save::SaveDataDialogClose(nullptr);
	::Result r {};
	Check(Save::SaveDataDialogGetResult(&r) == 0 && r.result == 1, "closing chooses none");

	Dialog save(1, 1, {"A", "B"});
	save.new_item[0]         = "New game";
	save.items.new_item      = save.new_item;
	save.items.focus_pos     = 2;
	shown                    = save.Open();
	Check(shown.rows.size() == 3 && shown.rows[0].title == "New game" && shown.rows[0].when.empty() && shown.focus == 1, "saving: a new one first");
	save.info.assign(0x530, 0xee);
	Check(save.Answer(1) == "0,1," && save.info[0] == 0xee, "a new save has no name");
	Check(save.Answer(3) == "0,1,B", "an old one has");

	Dialog none(1, 2, {});
	none.items.dir_names_num = 3; // a count without an array
	shown                    = none.Open();
	Check(shown.kind == Host::Kind::Message && none.Answer(1) == "1,0," && none.Answer(0) == "1,0,", "no saves: nothing chosen");
}

void Bar() {
	Dialog d(5, 1, {});
	struct {
		uint32_t    type = 0, pad = 0;
		const char* text = "Writing";
		uint8_t     rest[32] {};
	} bar;
	d.param.progress_bar = &bar;
	Check(d.Open().text == "Writing" && d.Open().bar == 0.0f, "a bar");
	Save::SaveDataDialogProgressBarSetValue(0, 30);
	Save::SaveDataDialogProgressBarInc(0, 500);
	Host::HostSnapshot shown {};
	Check(Host::GetHostSnapshot(&shown) && shown.bar == 1.0f && shown.buttons.empty(), "it ends at 100");
	for (int i = 0; i < 5; i++) {
		Check(Save::SaveDataDialogUpdateStatus() == 2, "it runs until the title closes it");
	}
	Save::SaveDataDialogClose(nullptr);
	::Result r {9, 9, 9, 0, nullptr, nullptr, nullptr, {}};
	Check(Save::SaveDataDialogUpdateStatus() == 3 && Save::SaveDataDialogGetResult(&r) == 0 && r.result == 0 && r.button == 0, "closed");
}

// KYTY_SAVE_DIALOG=0: nothing is shown, nothing is overwritten, deleted or chosen.
void Declined() {
	const auto result = [](Dialog& d) {
		Check(Save::SaveDataDialogOpen(&d.param) == 0 && !Host::GetVisualState().active, "not shown");
		return d.Result();
	};
	for (int type: {2, 3}) {
		Dialog d(3, 3, {"A"});
		d.system[0] = type;
		Check(result(d) == "0,2,", "unseen: No");
	}
	Dialog list(1, 1, {"A", "B"});
	Check(result(list) == "1,0,", "unseen: no save chosen");
	Dialog space(3, 1, {});
	space.system[0] = 4;
	Check(result(space) == "1,0,", "unseen: no space");
	Dialog told(3, 1, {});
	told.system[0] = 6;
	Check(result(told) == "0,1,", "unseen: OK to a message");
}

} // namespace

int main(int argc, char** argv) {
	if (const char* off = std::getenv("KYTY_SAVE_DIALOG"); off == nullptr) {
		Check(Save::SaveDataDialogInitialize() == 0 && Save::SaveDataDialogGetStatus() == 1, "initialize");
		Questions();
		Messages();
		Lists();
		Bar();
		Check(Save::SaveDataDialogTerminate() == 0 && Save::SaveDataDialogGetStatus() == 0 && !Host::GetVisualState().active, "terminate");
		std::printf("SaveDataDialogTests: passed, again with KYTY_SAVE_DIALOG=0\n");
		std::fflush(stdout);
		setenv("KYTY_SAVE_DIALOG", "0", 1);
		execv("/proc/self/exe", argv);
		std::perror("execv");
		return 1;
	}
	Declined();
	const bool consistency_only = argc == 2 && std::strcmp(argv[1], "--consistency-only") == 0;
	if (argc != 1 && !consistency_only) {
		std::fprintf(stderr, "usage: SaveDataDialogTests [--consistency-only]\n");
		return 2;
	}
	Items items {};
	items.user_id       = 1000;
	items.dir_names_num = 1; // No save-data information is displayed with a null dir_names.
	UserMessage message {};
	message.message = "Status polling";
	Param param {};
	param.base.size = sizeof(BaseParam);
	param.base.magic =
	    static_cast<uint32_t>(0xc0d1a109u + reinterpret_cast<uintptr_t>(&param.base));
	param.size         = sizeof(Param);
	param.mode         = 2; // USER_MSG
	param.display_type = 1; // SAVE
	param.items        = &items;
	param.user_message = &message;

	if (Libs::Dialog::CommonDialog::CommonDialogInitialize() != 0 ||
	    Save::SaveDataDialogInitialize() != 0) {
		return 2;
	}
	bool passed = CheckLatestStatus("initialized");
	if (Save::SaveDataDialogOpen(&param) != 0) {
		return 2;
	}
	passed = CheckLatestStatus("first poll after Open") && passed;
	passed = CheckLatestStatus("second poll after Open") && passed;
	if (!consistency_only) {
		passed = TestRunningThenFinished(param) && passed;
		passed = TestCloseAndReset(param) && passed;
	}
	Save::SaveDataDialogTerminate();
	passed = CheckLatestStatus("terminated") && passed;
	return passed ? 0 : 1;
}
