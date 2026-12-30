#include "link_steam/steamProgram.h"

#include "graphics/presentation/link/pairing.h"
#include "graphics/presentation/link/secret.h"
#include "graphics/presentation/link/settings.h"
#include "link_service/program.h"
#include "link_steam/busySign.h"
#include "link_steam/entrySwitch.h"
#include "link_steam/steamEntry.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <pthread.h>
#include <string>
#include <sys/signalfd.h>
#include <unistd.h>

namespace Libs::LinkSteam {

bool IsInThisBuild() {
	return true;
}

int Main() {
	(void)pthread_setname_np(pthread_self(), "KytyLinkSteam"); // no game, for whoever looks for one by the program's name; and whoever wants to know whether this machine is seen from afar finds it
	sigset_t ends; // before there is a thread
	sigemptyset(&ends);
	sigaddset(&ends, SIGTERM);
	sigaddset(&ends, SIGINT);
	(void)pthread_sigmask(SIG_BLOCK, &ends, nullptr);
	(void)signal(SIGPIPE, SIG_IGN);
	const auto& asked = Link::Asked();
	const auto  word  = [](const char* name) { return std::string(std::getenv(name) != nullptr ? std::getenv(name) : ""); };
	const auto  runtime = word("XDG_RUNTIME_DIR").empty() ? "/run/user/" + std::to_string(getuid()) : word("XDG_RUNTIME_DIR");
	char        name[64] {};
	(void)gethostname(name, sizeof(name) - 1);
	SteamEntry::Settings settings {.socket = std::filesystem::path(asked.folder) / "title",
	                               .busy   = word("KYTY_KYTYLINK_BUSY").empty() ? BusyFile(runtime) : std::filesystem::path(word("KYTY_KYTYLINK_BUSY")),
	                               .choice = SwitchIn(std::filesystem::path(asked.folder).parent_path()),
	                               .may_start = [folder = asked.folder](const KytyLink::PublicKey& device) { return Link::MayStart(folder, device); },
	                               .name   = name,
	                               .seen   = SeenSign::FileIn(runtime),
	                               .pads   = asked.pads ? AppPads::Maker(SteamPad::Make) : AppPads::Maker([] { return nullptr; }),
	                               .sound  = asked.sound,
	                               .hdr    = asked.hdr,
	                               .colour = asked.colour};
	if (std::string lack; !Link::ReadSecret(asked, settings.secret, lack)) {
		std::fprintf(stderr, "KytyLink: %s\n", lack.c_str());
		return 1;
	}
	(void)LinkService::RunProgram({"sh", "-c", "exec gamescope --version 2>&1"}, 3000, &settings.gamescope); // (it says so where errors go)
	const int end = signalfd(-1, &ends, SFD_CLOEXEC | SFD_NONBLOCK);
	return std::make_unique<SteamEntry>(std::move(settings))->Run(end) ? 0 : 1;
}

} // namespace Libs::LinkSteam
