// What run/start.h says of the QSSR library: the store in the player's folder, with the switches. In a folder of its own because the tests that link the run
// have neither archives nor a loader.
#include "graphics/picture/run/start.h"

#include <cstdio>
#include <functional>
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

Qssr::Store StoreOf(const Control::QssrSwitches& qssr, Qssr::KnownBuilds known) {
	return {qssr.folder, std::move(known.builds), qssr.untested ? Qssr::Untested::Take : Qssr::Untested::Refuse, KYTY_GIT_HASH};
}

using Tell = std::function<void(const Qssr::CopyFacts&)>;

void TellAndLog(const Tell& tell, const Qssr::CopyFacts& facts) {
	tell(facts);
	LogJson("{\"event\":\"qssr_copy\",\"copy\":\"%s\",\"untested\":\"%s\",\"in_game\":%d,\"bad_end\":\"%s\"}", Qssr::Name(facts.copy), facts.untested.c_str(), facts.in_game ? 1 : 0,
	        facts.bad_end.c_str());
}

void LogRenamed(const Qssr::Store& store) {
	for (const auto& r: store.NameChanged()) {
		LogJson("{\"event\":\"qssr_store\",\"step\":\"%s\",\"from\":\"%s\",\"to\":\"%s\",\"reason\":\"%s\"}", r.error.empty() ? "renamed" : "not renamed", r.from.c_str(), r.to.c_str(),
		        (r.error.empty() ? r.reason : r.error).c_str());
	}
}

void TakeAndLog(const fs::path& game, const Control::QssrSwitches& qssr, const Tell& tell) {
	using Step = Qssr::Taken::Step;
	auto known = Known();
	if (!known.error.empty()) {
		LogJson("{\"event\":\"qssr_store\",\"step\":\"failed\",\"reason\":\"%s\"}", known.error.c_str());
		TellAndLog(tell, {.copy = Qssr::Copy::Unusable, .detail = known.error});
		return;
	}
	const Qssr::Store store = StoreOf(qssr, std::move(known));
	LogRenamed(store);
	const auto        last  = store.LastMark(); // (first: this run may leave its own soon)
	const auto        taken = store.TakeFrom(game, Qssr::How::GameStart);
	const auto        found = [&] {
        auto facts    = store.Facts(KYTY_GIT_HASH);
        facts.bad_end = last ? last->since : "";
        facts.in_game = taken.step != Step::NotThere && (taken.step != Step::Failed || taken.found.verdict == Qssr::Verdict::Known || taken.found.verdict == Qssr::Verdict::UnknownBuild);
        return facts;
	};
	auto facts = found();
	if (facts.copy == Qssr::Copy::Unchecked) facts.copy = Qssr::Copy::BeingChecked; // (which is what follows)
	TellAndLog(tell, facts);
	if (taken.step != Qssr::Taken::Step::NotThere) { // (as nearly every game)
		LogJson("{\"event\":\"qssr_store\",\"step\":\"%s\",\"build\":\"%s\",\"reason\":\"%s\"}", Qssr::Name(taken.step), taken.found.build.build_text.c_str(),
		        (taken.reason.empty() ? taken.found.reason : taken.reason).c_str()); // (of one that is stored: that it is not known, or was changed)
	}
	// The best copy, whichever game it came with. After a no to an untested one the next has its turn.
	const auto look = [] {
		std::error_code ec;
		const auto      self = fs::read_symlink("/proc/self/exe", ec);
		return ec ? Qssr::LookEnd {"Kyty does not find its own program"} : Qssr::LookInAnotherProcess(self.string());
	};
	const std::string why = Qssr::LookAtEach(store, KYTY_GIT_HASH, [] { return Memory::ReadSystemMemory(false).available; }, look);
	if (facts.copy != Qssr::Copy::BeingChecked) return;
	facts = found();
	if (facts.copy == Qssr::Copy::Unchecked) facts.detail = why;
	TellAndLog(tell, facts);
}
} // namespace

void TakeCopy(const fs::path& game, Tell tell) {
	const auto qssr = Control::QssrOfThisProcess();
	if (!qssr.on || !qssr.store) return;
	// It reads two files of a megabyte and waits for the disk: not at the cost of the game's start. A process that ends meanwhile leaves at most an unfinished
	// file, which the next one deletes.
	std::thread([game, qssr, tell = std::move(tell)] { TakeAndLog(game, qssr, tell); }).detach();
}
Upscale::InFrame* MakeQssr(std::string title) {
	auto known = Known();
	if (!known.error.empty()) LogJson("{\"event\":\"qssr_builds\",\"error\":\"%s\"}", known.error.c_str()); // (then no copy is of a known one, and the start says so)
	return new Qssr::Host(StoreOf(Control::QssrOfThisProcess(), std::move(known)), *Common::Singleton<Loader::RuntimeLinker>::Instance()->Symbols(),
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
	const Qssr::Store store = StoreOf(qssr, std::move(known));
	if (!missing) { // (Kyty's own look comes after the start of a game has done it)
		for (const auto& r: store.NameChanged()) std::printf("copy %s: %s\n", r.from.c_str(), (r.error.empty() ? r.reason + "; it is now " + r.to : r.error).c_str());
	}
	return Qssr::Check(store, functions, walk, KYTY_GIT_HASH, stdout, missing);
}

} // namespace Picture::Run
