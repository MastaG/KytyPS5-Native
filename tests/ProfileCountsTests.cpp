// How a counting emulator's counts get to a file (src/profileCounts.h), with the compiler's real runtime: this program counts itself. Each case is a
// process of its own that ends as an emulator does. Whether a file is whole says llvm-profdata, for its length differs with what was called.
#include "profileCounts.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

int  g_failed = 0;
void Check(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "ok    " : "FAILED", what.c_str());
	g_failed += ok ? 0 : 1;
}

struct Written {
	std::vector<std::string> names; // complete files
	size_t                   parts = 0, others = 0;
	bool                     whole = false; // the last of them can be read to its end
};
bool Reads(const fs::path& file) {
	return std::system(("llvm-profdata show '" + file.string() + "' > /dev/null 2>&1").c_str()) == 0;
}
Written In(const fs::path& dir) {
	Written w;
	for (const auto& e: fs::directory_iterator(dir)) {
		const std::string name = e.path().filename().string();
		if (name.ends_with(".part")) {
			w.parts++;
		} else if (name.ends_with(".profraw")) {
			w.names.push_back(name);
			w.whole = Reads(e.path());
		} else {
			w.others++;
		}
	}
	return w;
}
Written Case(const char* name, const char* every, const std::function<void(const fs::path& dir)>& child, const std::function<void(pid_t)>& parent = {},
             const std::function<void(const fs::path& file)>& look = {}) {
	std::fflush(stdout);
	// (In memory where there is such a folder: on a disk nearly all the time of a write is the wait for it, with the file whole, and a kill hardly ever cuts one.)
	const bool     memory = std::string(name) == "cut" && access("/dev/shm", W_OK) == 0;
	const fs::path dir    = (memory ? fs::path("/dev/shm") : fs::temp_directory_path()) / ("kyty-counts-" + std::to_string(getpid()) + "-" + name);
	fs::create_directory(dir);
	const pid_t pid = fork();
	if (pid == 0) {
		setenv("KYTY_PGO_DIR", dir.c_str(), 1);
		setenv("KYTY_PGO_EVERY", every, 1);
		child(dir);
		_exit(9);
	}
	if (parent) parent(pid);
	waitpid(pid, nullptr, 0);
	if (look) {
		for (const auto& e: fs::directory_iterator(dir)) look(e.path());
	}
	const Written w = In(dir);
	for (const auto& e: fs::directory_iterator(dir)) fs::remove(e.path());
	fs::remove(dir);
	return w;
}
void Touch(const fs::path& file) { std::ofstream(file).put('1'); }
} // namespace

int main() {
	if (std::system("llvm-profdata --version > /dev/null 2>&1") != 0) {
		std::printf("ProfileCountsTests: no llvm-profdata here, nothing was tested\n");
		return 0;
	}
	bool       cut_is_seen = false;
	const auto quick_cut   = Case("quickcut", "0", [](const fs::path&) {
		ProfileCounts::Start("X");
		std::quick_exit(0);
	}, {}, [&](const fs::path& file) {
		const bool before = Reads(file);
		fs::resize_file(file, fs::file_size(file) - 64);
		cut_is_seen = before && !Reads(file);
	});
	Check(cut_is_seen && quick_cut.names.size() == 1, "a file that lacks its end is told from a whole one");

	const auto quick = Case("quick", "0", [](const fs::path&) {
		ProfileCounts::Start("PPSA-00000");
		std::quick_exit(0);
	});
	Check(quick.names.size() == 1 && quick.parts == 0 && quick.whole, "quick_exit writes one file");
	Check(!quick.names.empty() && quick.names[0].starts_with("PPSA00000-") && quick.names[0].find("nobuildid") == std::string::npos, "named by title and build: " + (quick.names.empty() ? "" : quick.names[0]));

	const auto normal = Case("exit", "0", [](const fs::path&) {
		ProfileCounts::Start("");
		std::exit(0);
	});
	Check(normal.names.size() == 1 && normal.names[0].starts_with("untitled-") && normal.whole, "so does exit");

	const auto stopped = Case("stopped", "0", [](const fs::path&) {
		ProfileCounts::Start("X");
		ProfileCounts::Write(); // (what the emulator's signal thread does before _exit)
		_exit(143);
	});
	Check(stopped.names.size() == 1 && stopped.whole, "a stop by a signal, written before _exit");

	const auto silent = Case("silent", "0", [](const fs::path&) {
		ProfileCounts::Start("X");
		std::this_thread::sleep_for(1200ms);
		_exit(0);
	});
	Check(silent.names.empty() && silent.parts == 0, "every 0 s: nothing unless asked, and nothing at _exit");

	const auto asked = Case("asked", "0", [](const fs::path& dir) {
		ProfileCounts::Start("X");
		Touch(dir / "write");
		std::this_thread::sleep_for(1500ms);
		_exit(0);
	});
	Check(asked.names.size() == 1 && asked.others == 0 && asked.whole, "asked by a file, which is taken away");

	const auto killed = Case("killed", "1", [](const fs::path&) {
		ProfileCounts::Start("X");
		std::this_thread::sleep_for(60s);
	}, [](pid_t pid) {
		std::this_thread::sleep_for(2500ms);
		kill(pid, SIGKILL);
	});
	Check(killed.names.size() == 1 && killed.whole, "killed: the last regular one is there");

	size_t whole = 0, cut = 0, later = 0;
	for (int i = 0; i < 60; i++) { // at any moment of a write: of the first one, and in every other round of one that comes after a whole one
		const bool after_one = i % 2 != 0;
		int        ready[2] {-1, -1};
		if (pipe(ready) != 0) std::abort();
		const auto w = Case("cut", "0", [&](const fs::path&) {
			ProfileCounts::Start("X");
			if (after_one) ProfileCounts::Write();
			(void)!write(ready[1], "1", 1);
			for (;;) ProfileCounts::Write();
		}, [&](pid_t pid) {
			close(ready[1]);
			char one = 0;
			(void)!read(ready[0], &one, 1); // (however long a busy machine takes to start it)
			close(ready[0]);
			std::this_thread::sleep_for(std::chrono::microseconds(after_one ? 137 * i : 20 * i));
			kill(pid, SIGKILL);
		});
		if (!w.names.empty()) (w.whole ? whole : cut)++;
		later += after_one && w.whole ? 1 : 0;
	}
	Check(cut == 0 && later == 30, "killed while writing: " + std::to_string(whole) + " whole files, " + std::to_string(cut) + " cut ones");

	const auto nowhere = Case("nowhere", "1", [](const fs::path& dir) {
		setenv("KYTY_PGO_DIR", (dir / "missing").c_str(), 1);
		ProfileCounts::Start("X");
		ProfileCounts::Write();
		std::quick_exit(0);
	});
	Check(nowhere.names.empty() && nowhere.parts == 0, "no such folder: nothing, and no harm");
	std::printf("ProfileCountsTests: %s\n", g_failed == 0 ? "all passed" : "FAILED");
	return g_failed == 0 ? 0 : 1;
}
