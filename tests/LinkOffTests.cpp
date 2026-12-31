// A build without KytyLink's library (graphics/presentation/link/linkOff.cpp): when KytyLink is asked for, the log and the menu say that it is not there.
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/linkedDevices.h"

#include "common/logging/log.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

static std::string g_log;
namespace Log {
void WriteToConsoleAndLog(std::string_view text) { g_log += text; }
} // namespace Log

namespace {

// In a process of its own, for the switch is read once.
bool With(const char* value) {
	const pid_t child = fork();
	if (child != 0) {
		int status = 1;
		return waitpid(child, &status, 0) == child && status == 0;
	}
	value != nullptr ? setenv("KYTY_KYTYLINK", value, 1) : unsetenv("KYTY_KYTYLINK");
	using namespace Libs;
	const bool asked  = value != nullptr && std::string_view(value) == "1";
	const auto status = Link::Status();
	Link::Start(*reinterpret_cast<Graphics::GraphicContext*>(uintptr_t {16})); // (not looked at)
	bool ok = !Link::On() && !Link::TakesScreen() && !Link::TakesByPass() && Link::Overlay() == nullptr && Link::LinkedDevices().empty() && Link::GetNewDevices().code.empty() && Link::GetNewDevices().may == Link::NewDevices::May::Blocked;
	ok      = ok && status.kind == (asked ? Vr::LinkStatus::Kind::NotRunning : Vr::LinkStatus::Kind::NotAsked) && status.text == (asked ? "Not in this build" : "");
	ok      = ok && (g_log.find("made without it") != std::string::npos) == asked && (asked || g_log.empty());
	std::_Exit(ok ? 0 : 1);
}

} // namespace

int main() {
	for (const char* value: {static_cast<const char*>(nullptr), "0", "1"}) {
		if (!With(value)) {
			std::printf("LinkOffTests: failed with KYTY_KYTYLINK=%s\n", value != nullptr ? value : "(unset)");
			return 1;
		}
	}
	std::puts("LinkOffTests: ok");
	return 0;
}
