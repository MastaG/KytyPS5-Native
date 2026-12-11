#include "graphics/presentation/exitVideo.h"

#include <cstdio>
#include <cstdlib>

// Restart game: the exit status the launch wrapper names in KYTY_RESTART_EXIT_CODE. A status Kyty uses for something
// else, or one the shell reserves, must not be taken, or a crash or a watch exit would start the game again.

namespace {

void Check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "GameRestartTests: failed: %s\n", message);
		std::abort();
	}
}

void TestWrapperValue() {
	Check(Libs::Graphics::ParseRestartExitCode("75") == 75, "the wrapper's 75 is taken");
	Check(Libs::Graphics::ParseRestartExitCode("2") == 2, "2 is the lowest usable");
	Check(Libs::Graphics::ParseRestartExitCode("125") == 125, "125 is the highest usable");
}

void TestMissingOrMalformed() {
	Check(Libs::Graphics::ParseRestartExitCode(nullptr) == 0, "no variable: no restart");
	Check(Libs::Graphics::ParseRestartExitCode("") == 0, "empty: no restart");
	Check(Libs::Graphics::ParseRestartExitCode(" 75") == 0, "leading space");
	Check(Libs::Graphics::ParseRestartExitCode("75 ") == 0, "trailing space");
	Check(Libs::Graphics::ParseRestartExitCode("-75") == 0, "sign");
	Check(Libs::Graphics::ParseRestartExitCode("0x4b") == 0, "hex");
	Check(Libs::Graphics::ParseRestartExitCode("7.5") == 0, "not an integer");
	Check(Libs::Graphics::ParseRestartExitCode("99999999999999999999") == 0, "overflow");
}

void TestReservedStatuses() {
	Check(Libs::Graphics::ParseRestartExitCode("0") == 0, "0 is a normal exit");
	Check(Libs::Graphics::ParseRestartExitCode("1") == 0, "1 is LoadExec's and the wrapper's lock refusal");
	Check(Libs::Graphics::ParseRestartExitCode("65") == 0, "65 is a fatal error's _Exit(321)");
	Check(Libs::Graphics::ParseRestartExitCode("70") == 0, "70 is the native GPU watch's exit");
	Check(Libs::Graphics::ParseRestartExitCode("126") == 0, "126 and up are the shell's and signals'");
	Check(Libs::Graphics::ParseRestartExitCode("143") == 0, "143 is SIGTERM");
	Check(Libs::Graphics::ParseRestartExitCode("256") == 0, "out of range");
}

} // namespace

int main() {
	TestWrapperValue();
	TestMissingOrMalformed();
	TestReservedStatuses();
	std::puts("GameRestartTests: ok");
	return 0;
}
