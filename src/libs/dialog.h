#ifndef EMULATOR_INCLUDE_EMULATOR_DIALOG_H_
#define EMULATOR_INCLUDE_EMULATOR_DIALOG_H_

#include "common/abi.h"
#include "common/common.h"

#include <string>
#include <vector>

namespace Libs::Dialog {

namespace CommonDialog {

int KYTY_SYSV_ABI  CommonDialogInitialize();
bool KYTY_SYSV_ABI CommonDialogIsUsed();

} // namespace CommonDialog

namespace LoginDialog {

int KYTY_SYSV_ABI  LoginDialogInitialize();
int KYTY_SYSV_ABI  LoginDialogTerminate();
int KYTY_SYSV_ABI  LoginDialogOpen(const void* param);
int KYTY_SYSV_ABI  LoginDialogClose();
int KYTY_SYSV_ABI  LoginDialogUpdateStatus();
int KYTY_SYSV_ABI  LoginDialogGetStatus();
int KYTY_SYSV_ABI  LoginDialogGetResult(void* result);
void KYTY_SYSV_ABI LoginDialogParamInitialize(void* param);

} // namespace LoginDialog

namespace SigninDialog {

int KYTY_SYSV_ABI SigninDialogInitialize();
int KYTY_SYSV_ABI SigninDialogTerminate();
int KYTY_SYSV_ABI SigninDialogOpen(const void* param);
int KYTY_SYSV_ABI SigninDialogClose();
int KYTY_SYSV_ABI SigninDialogUpdateStatus();
int KYTY_SYSV_ABI SigninDialogGetStatus();
int KYTY_SYSV_ABI SigninDialogGetResult(void* result);

} // namespace SigninDialog

namespace SaveDataDialog {

int KYTY_SYSV_ABI SaveDataDialogInitialize();
int KYTY_SYSV_ABI SaveDataDialogGetStatus();
int KYTY_SYSV_ABI SaveDataDialogUpdateStatus();
int KYTY_SYSV_ABI SaveDataDialogGetResult(void* result);
int KYTY_SYSV_ABI SaveDataDialogOpen(const void* param);
int KYTY_SYSV_ABI SaveDataDialogClose(const void* close_param);
int KYTY_SYSV_ABI SaveDataDialogIsReadyToDisplay();
int KYTY_SYSV_ABI SaveDataDialogTerminate();
int KYTY_SYSV_ABI SaveDataDialogProgressBarInc(int target, uint32_t delta);
int KYTY_SYSV_ABI SaveDataDialogProgressBarSetValue(int target, uint32_t rate);

} // namespace SaveDataDialog

namespace PlayGoDialog {

int KYTY_SYSV_ABI PlayGoDialogInitialize();
int KYTY_SYSV_ABI PlayGoDialogTerminate();
int KYTY_SYSV_ABI PlayGoDialogOpen(const void* param);
int KYTY_SYSV_ABI PlayGoDialogClose();
int KYTY_SYSV_ABI PlayGoDialogUpdateStatus();
int KYTY_SYSV_ABI PlayGoDialogGetStatus();
int KYTY_SYSV_ABI PlayGoDialogGetResult(void* result);

} // namespace PlayGoDialog

namespace VrSetupDialog {

int KYTY_SYSV_ABI VrSetupDialogInitialize();
int KYTY_SYSV_ABI VrSetupDialogTerminate();
int KYTY_SYSV_ABI VrSetupDialogOpen(const void* param);
int KYTY_SYSV_ABI VrSetupDialogClose();
int KYTY_SYSV_ABI VrSetupDialogUpdateStatus();
int KYTY_SYSV_ABI VrSetupDialogGetStatus();
int KYTY_SYSV_ABI VrSetupDialogGetResult(void* result);

} // namespace VrSetupDialog

namespace MsgDialog {

int KYTY_SYSV_ABI MsgDialogInitialize();
int KYTY_SYSV_ABI MsgDialogOpen(const void* param);
int KYTY_SYSV_ABI MsgDialogUpdateStatus();
int KYTY_SYSV_ABI MsgDialogGetStatus();
int KYTY_SYSV_ABI MsgDialogGetResult(void* result);
int KYTY_SYSV_ABI MsgDialogTerminate();
int KYTY_SYSV_ABI MsgDialogClose();
int KYTY_SYSV_ABI MsgDialogProgressBarInc(int target, uint32_t delta);
int KYTY_SYSV_ABI MsgDialogProgressBarSetValue(int target, uint32_t rate);
int KYTY_SYSV_ABI MsgDialogProgressBarSetMsg(int target, const char* msg);

} // namespace MsgDialog

namespace SystemDialog {

enum class Kind { Error, Signin, Notice, Message, SaveList };

// One saved game of a SaveList.
struct SaveRow {
	std::string title;
	std::string sub_title;
	std::string detail;
	std::string when; // local time; empty: a new save
};

struct HostSnapshot {
	Kind        kind;
	uint64_t    generation;
	int32_t     error_code;
	std::string title; // Notice
	std::string text;  // Notice, Message, SaveList
	// Message: the title's own message box. No buttons: it stays until the title closes it.
	std::vector<std::string> buttons;
	int                      focus = 0;     // the button focused first
	float                    bar   = -1.0f; // 0..1: a progress bar under the text
	std::string              circle;        // what Circle does, for the hint; empty: nothing worth saying
	std::vector<SaveRow>     rows;          // SaveList: what there is to choose from
};

struct VisualState {
	bool     active;
	bool     background;
	uint64_t revision;
};

bool        GetHostSnapshot(HostSnapshot* snapshot);
VisualState GetVisualState() noexcept;
void        SetVisibilityCallback(void (*callback)());
bool        HostClose(uint64_t generation);
// The player's answer to a Message or a SaveList: the button's or the row's position counted from 1, or 0 for Circle.
bool        HostAnswer(uint64_t generation, int button);
// Kyty's own message in the same dialog (an OK box), not the title's: queued, shown when no dialog of the title is.
void        HostNotice(std::string title, std::string text);

} // namespace SystemDialog

namespace ErrorDialog {

int KYTY_SYSV_ABI ErrorDialogInitialize();
int KYTY_SYSV_ABI ErrorDialogOpen(const void* param);
int KYTY_SYSV_ABI ErrorDialogClose();
int KYTY_SYSV_ABI ErrorDialogTerminate();
int KYTY_SYSV_ABI ErrorDialogUpdateStatus();
int KYTY_SYSV_ABI ErrorDialogGetStatus();

} // namespace ErrorDialog

} // namespace Libs::Dialog

#endif /* EMULATOR_INCLUDE_EMULATOR_DIALOG_H_ */
