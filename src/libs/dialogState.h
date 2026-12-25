#ifndef EMULATOR_SRC_LIBS_DIALOGSTATE_H_
#define EMULATOR_SRC_LIBS_DIALOGSTATE_H_

#include "libs/dialog.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// What the dialogs of a title share: dialog.cpp owns it, saveDataDialog.cpp uses it too.
namespace Libs::Dialog::State {

constexpr int NONE        = 0;
constexpr int INITIALIZED = 1;
constexpr int RUNNING     = 2;
constexpr int FINISHED    = 3;

struct DialogState {
	int      status     = NONE;
	uint64_t generation = 0; // of the box that is up; a new one for each
};

std::mutex& Mutex();
// Under Mutex(), which it gives up: the overlay hears of a box that appears or goes.
void SetStatus(DialogState& dialog, int status, std::unique_lock<std::mutex>& lock);
// Under Mutex(): what a box shows has changed.
void Redraw();

// A text of the title's, at most `limit` bytes, and a block of its memory (what could not be read is zero). A pointer that leads
// nowhere never faults: parts of these layouts are known from other titles only.
std::string ReadTitleText(const void* address, size_t limit = 0x2000);
bool        ReadTitleBlock(const void* address, void* out, size_t size);
template <typename T>
T ReadTitleBlock(const void* address) {
	T value {};
	if (address != nullptr) {
		(void)ReadTitleBlock(address, &value, sizeof(value));
	}
	return value;
}

// One line of live.log per different box of a run: what the title asked, whether or not it was shown.
void LogBox(const std::string& what, const std::string& text, const std::vector<std::string>& buttons, const char* fate);

} // namespace Libs::Dialog::State

namespace Libs::Dialog::SaveDataDialog {

// Under State::Mutex(): the box that is up, for the overlay; false when none is.
bool GetHostSnapshot(SystemDialog::HostSnapshot* snapshot);
bool Shown();
// The player's answer (SystemDialog::HostAnswer); takes the lock over. False: not this box's, or nothing to press.
bool HostAnswer(uint64_t generation, int button, std::unique_lock<std::mutex>& lock);

} // namespace Libs::Dialog::SaveDataDialog

#endif // EMULATOR_SRC_LIBS_DIALOGSTATE_H_
