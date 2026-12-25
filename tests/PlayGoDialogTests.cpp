// The dialog for parts of a game that are not installed (scePlayGoDialog): over and accepted as soon as it opens.
#include "libs/dialog.h"
#include "libs/saveDataInfo.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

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
using namespace Libs::Dialog::PlayGoDialog;
constexpr int NOT_INITIALIZED = static_cast<int>(0x80b80003u), ALREADY = static_cast<int>(0x80b80004u), NOT_FINISHED = static_cast<int>(0x80b80005u),
              ARG_NULL = static_cast<int>(0x80b8000du);

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "PlayGoDialogTests: %s\n", text);
		std::abort();
	}
}
} // namespace

int main() {
	std::array<int32_t, 0x68 / 4> param {};
	std::array<int32_t, 12>       result;
	Check(PlayGoDialogUpdateStatus() == 0 && PlayGoDialogGetStatus() == 0, "polled before it is initialized: none");
	Check(PlayGoDialogOpen(param.data()) == NOT_INITIALIZED && PlayGoDialogGetResult(result.data()) == NOT_INITIALIZED &&
	          PlayGoDialogTerminate() == NOT_INITIALIZED && PlayGoDialogClose() == NOT_INITIALIZED && PlayGoDialogUpdateStatus() == 0,
	      "not initialized");
	for (const int mode: {1, 3}) {
		Check(PlayGoDialogInitialize() == 0 && PlayGoDialogInitialize() == ALREADY && PlayGoDialogUpdateStatus() == 1, "initialized");
		Check(PlayGoDialogGetResult(result.data()) == NOT_FINISHED && PlayGoDialogOpen(nullptr) == ARG_NULL && PlayGoDialogUpdateStatus() == 1, "not opened");
		param[0x3c / 4] = mode;
		Check(PlayGoDialogOpen(param.data()) == 0 && PlayGoDialogUpdateStatus() == 3 && PlayGoDialogGetStatus() == 3, "finished at once");
		result.fill(-1);
		Check(PlayGoDialogGetResult(nullptr) == ARG_NULL && PlayGoDialogGetResult(result.data()) == 0 && result[0] == mode && result[1] == 0 &&
		          result[9] == 0 && result[10] == -1, "accepted, with the mode, 0x28 bytes");
		Check(PlayGoDialogClose() == 0 && PlayGoDialogTerminate() == 0 && PlayGoDialogUpdateStatus() == 0, "ended");
	}
	std::puts("PlayGoDialogTests: passed");
}
