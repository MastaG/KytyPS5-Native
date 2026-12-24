#include "profileCounts.h"

#if defined(KYTY_PGO_COUNT)
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

#include <fcntl.h>
#include <link.h>
#include <unistd.h>

// The compiler's runtime (compiler-rt, InstrProfiling.h). Defining the first one keeps its writer at the end of the program out of it, and with that
// a default.profraw in whatever folder the emulator was started in.
extern "C" {
extern int __llvm_profile_runtime;
int        __llvm_profile_runtime = 0;
void       __llvm_profile_set_filename(const char* pattern);
int        __llvm_profile_write_file(void);
void       __llvm_profile_reset_counters(void);
}

namespace ProfileCounts {
namespace {

// The first 12 digits of the program's build id: counts belong to one build.
std::string BuildId() {
	std::string id = "nobuildid";
	dl_iterate_phdr(
	    [](dl_phdr_info* info, size_t, void* out) {
		    for (int i = 0; i < info->dlpi_phnum; i++) {
			    if (info->dlpi_phdr[i].p_type != PT_NOTE) continue;
			    const auto* p   = reinterpret_cast<const uint8_t*>(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
			    const auto* end = p + info->dlpi_phdr[i].p_memsz;
			    while (p + sizeof(ElfW(Nhdr)) <= end) {
				    const auto*    n     = reinterpret_cast<const ElfW(Nhdr)*>(p);
				    const uint8_t* bytes = p + sizeof(*n) + ((n->n_namesz + 3u) & ~3u);
				    if (n->n_type == NT_GNU_BUILD_ID && n->n_descsz >= 6 && bytes + n->n_descsz <= end) {
					    char text[13];
					    for (int k = 0; k < 6; k++) std::snprintf(text + 2 * k, 3, "%02x", bytes[k]);
					    *static_cast<std::string*>(out) = text;
					    return 1;
				    }
				    p = bytes + ((n->n_descsz + 3u) & ~3u);
			    }
		    }
		    return 1; // (the program is the first)
	    },
	    &id);
	return id;
}

class Counts {
public:
	void Start(const std::string& title) {
		const char* const dir = std::getenv("KYTY_PGO_DIR");
		if (dir == nullptr || *dir == 0) {
			std::fprintf(stderr, "profile counts: this emulator counts, KYTY_PGO_DIR is not set: nothing is written\n");
			return;
		}
		if (std::strchr(dir, '%') != nullptr || access(dir, W_OK | X_OK) != 0) { // (the runtime reads % as the start of a pattern)
			std::fprintf(stderr, "profile counts: KYTY_PGO_DIR=%s is no folder that can be written: nothing is written\n", dir);
			return;
		}
		std::string name;
		std::copy_if(title.begin(), title.end(), std::back_inserter(name), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; });
		char              when[32];
		const std::time_t now = std::time(nullptr);
		std::tm           utc {};
		std::strftime(when, sizeof(when), "%Y%m%dT%H%M%S", gmtime_r(&now, &utc));
		dir_  = dir;
		name_ = (name.empty() ? "untitled" : name) + "-" + BuildId() + "-" + when + "-" + std::to_string(getpid()) + ".profraw";
		const char* const every = std::getenv("KYTY_PGO_EVERY");
		every_                  = every != nullptr ? std::max(0, std::atoi(every)) : 30;
		std::fprintf(stderr, "profile counts: %s/%s, every %d s\n", dir_.c_str(), name_.c_str(), every_);
		std::atexit([] { ProfileCounts::Write(); });
		std::at_quick_exit([] { ProfileCounts::Write(); });
		std::thread([this] { Run(); }).detach();
	}
	void Write() {
		const std::lock_guard lock(mutex_);
		if (name_.empty()) return;
		const std::string part = dir_ + "/." + name_ + ".part", whole = dir_ + "/" + name_;
		__llvm_profile_set_filename(part.c_str());
		bool written = __llvm_profile_write_file() == 0;
		if (const int fd = written ? open(part.c_str(), O_RDONLY | O_CLOEXEC) : -1; fd >= 0) { // (a board that hangs may lose what is not on the disk)
			written = fsync(fd) == 0;
			close(fd);
		}
		if (!written || std::rename(part.c_str(), whole.c_str()) != 0) {
			std::fprintf(stderr, "profile counts: %s could not be written: %s\n", whole.c_str(), std::strerror(errno));
			unlink(part.c_str());
		}
	}

private:
	[[noreturn]] void Run() {
		using Clock = std::chrono::steady_clock;
		for (auto last = Clock::now();;) {
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			if (Asked("reset")) {
				const std::lock_guard lock(mutex_);
				__llvm_profile_reset_counters();
				std::fprintf(stderr, "profile counts: begun anew\n");
			}
			const bool asked = Asked("write");
			if (!asked && (every_ == 0 || Clock::now() - last < std::chrono::seconds(every_))) continue;
			Write();
			last = Clock::now();
			if (asked) std::fprintf(stderr, "profile counts: written\n");
		}
	}
	[[nodiscard]] bool Asked(const char* what) const { return unlink((dir_ + "/" + what).c_str()) == 0; }

	std::string dir_, name_; // set before the thread begins
	int         every_ = 0;
	std::mutex  mutex_; // the runtime's writer is for one at a time
};
Counts& TheCounts() {
	static auto* const counts = new Counts; // (never freed: its thread runs until the process has gone)
	return *counts;
}
} // namespace

void Start(const std::string& title) {
	TheCounts().Start(title);
}
void Write() {
	TheCounts().Write();
}

} // namespace ProfileCounts
#endif
