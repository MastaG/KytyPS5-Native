// What run/start.h says of the QSSR library: the store in the player's folder, with the switches. In a folder of its own because the tests that link the run
// have neither archives nor a loader.
#include "graphics/picture/run/start.h"

#include <cstdio>
#include <string>
#include <thread>
#include <utility>

#include "common/shippedFile.h"
#include "common/singleton.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/upscale/qssr/check.h"
#include "graphics/picture/upscale/qssr/host.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "graphics/picture/upscale/qssr/lookByItself.h"
#include "kytyGitVersion.h"
#include "loader/runtimeLinker.h"

namespace Picture::Run {
namespace {
namespace Qssr = Upscale::Qssr;
namespace fs   = std::filesystem;

Qssr::KnownBuilds Known() {
	return Qssr::ReadKnownBuilds(Common::ShippedFile("qssr", "KYTY_QSSR_BUILDS_DIR", "known-builds.json"));
}

void TakeAndLog(const fs::path& game, const std::string& folder) {
	auto known = Known();
	if (!known.error.empty()) {
		LogJson("{\"event\":\"qssr_store\",\"step\":\"failed\",\"reason\":\"%s\"}", known.error.c_str());
		return;
	}
	const Qssr::Store store(folder, std::move(known.builds));
	const auto        taken = store.TakeFrom(game, Qssr::How::GameStart);
	if (taken.step != Qssr::Taken::Step::NotThere) { // (as nearly every game)
		LogJson("{\"event\":\"qssr_store\",\"step\":\"%s\",\"build\":\"%s\",\"reason\":\"%s\"}", Qssr::Name(taken.step), taken.found.build.build_text.c_str(),
		        taken.reason.c_str());
	}
	// The best copy, whichever game it came with.
	Qssr::LookByItself(store, KYTY_GIT_HASH, Memory::ReadSystemMemory(false).available, [] {
		std::error_code ec;
		const auto      self = fs::read_symlink("/proc/self/exe", ec);
		return ec ? std::string("Kyty does not find its own program") : Qssr::LookInAnotherProcess(self.string());
	});
}
} // namespace

void TakeQssr(const fs::path& game) {
	const auto qssr = Control::QssrOfThisProcess();
	if (!qssr.on || !qssr.store) return;
	// It reads two files of a megabyte and waits for the disk: not at the cost of the game's start. A process that ends meanwhile leaves at most an unfinished
	// file, which the next one deletes.
	std::thread([game, folder = qssr.folder] { TakeAndLog(game, folder); }).detach();
}
Upscale::InFrame* MakeQssr(std::string title) {
	auto known = Known();
	if (!known.error.empty()) LogJson("{\"event\":\"qssr_builds\",\"error\":\"%s\"}", known.error.c_str()); // (then no copy is of a known one, and the start says so)
	return new Qssr::Host(Qssr::Store(Control::QssrOfThisProcess().folder, std::move(known.builds)), *Common::Singleton<Loader::RuntimeLinker>::Instance()->Symbols(),
	                      std::move(title));
}
// It is asked for in so many words, so KYTY_QSSR does not matter; the store's own switch does.
int CheckQssr(const Loader::SymbolDatabase& functions, Gpu::CallWalk walk, bool missing) {
	if (missing) Qssr::BecomeTheLook();
	const auto qssr = Control::QssrOfThisProcess();
	if (!qssr.store) {
		std::puts("skipped: the store is off (KYTY_QSSR_STORE=0)");
		return 0;
	}
	auto known = Known();
	if (!known.error.empty()) {
		std::printf("failed: %s\n", known.error.c_str());
		return 1;
	}
	return Qssr::Check(Qssr::Store(qssr.folder, std::move(known.builds)), functions, walk, KYTY_GIT_HASH, stdout, missing);
}

} // namespace Picture::Run
