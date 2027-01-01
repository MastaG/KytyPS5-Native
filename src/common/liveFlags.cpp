#include "common/liveFlags.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <thread>

namespace Common::Live {

namespace {

std::atomic<uint32_t>      g_generation {0};
std::mutex                 g_mutex;   // g_values, g_log
std::map<std::string, int> g_values;  // the live file's NAME=VALUE pairs
std::FILE*                 g_log = nullptr;

std::string Dir(const char* xdg, const char* fallback) {
	if (const char* v = std::getenv(xdg); v != nullptr && *v != '\0') {
		return std::string(v) + "/KytyPS5-Native";
	}
	const char* home = std::getenv("HOME");
	return std::string(home != nullptr ? home : "/tmp") + fallback + "/KytyPS5-Native";
}

// Under g_mutex.
void WriteLocked(const char* line) {
	if (g_log == nullptr) {
		const std::string dir = Dir("XDG_DATA_HOME", "/.local/share") + "/logs";
		g_log                 = std::fopen((dir + "/live.log").c_str(), "a");
		if (g_log == nullptr) {
			return;
		}
	}
	char             stamp[32];
	const std::time_t now = std::time(nullptr);
	std::tm          tm {};
	localtime_r(&now, &tm);
	std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
	std::fprintf(g_log, "%s %s\n", stamp, line);
	std::fflush(g_log);
}

std::map<std::string, int> Parse(const std::string& path) {
	std::map<std::string, int> values;
	std::ifstream               in(path);
	for (std::string line; std::getline(in, line);) {
		if (const auto hash = line.find('#'); hash != std::string::npos) {
			line.resize(hash);
		}
		const auto eq = line.find('=');
		if (eq == std::string::npos) {
			continue;
		}
		auto trim = [](std::string s) {
			s.erase(0, s.find_first_not_of(" \t\r"));
			s.erase(s.find_last_not_of(" \t\r") + 1);
			return s;
		};
		const std::string name = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
		if (!name.empty() && !value.empty()) {
			values[name] = std::atoi(value.c_str());
		}
	}
	return values;
}

void Poll() {
	const std::string path = Dir("XDG_CONFIG_HOME", "/.config") + "/live";
	struct ::timespec last {};
	off_t             last_size = -1;
	bool              existed   = false;
	for (;;) {
		struct ::stat st {};
		const bool    exists = ::stat(path.c_str(), &st) == 0;
		if (exists != existed || (exists && (st.st_mtim.tv_sec != last.tv_sec || st.st_mtim.tv_nsec != last.tv_nsec ||
		                                     st.st_size != last_size))) {
			existed   = exists;
			last      = exists ? st.st_mtim : timespec {};
			last_size = exists ? st.st_size : -1;
			auto values = exists ? Parse(path) : std::map<std::string, int> {};
			std::lock_guard lock(g_mutex);
			if (values != g_values) {
				std::string line = "[live] now:";
				for (const auto& [k, v]: values) {
					line += " " + k + "=" + std::to_string(v);
				}
				if (values.empty()) {
					line += " (none: the environment's values)";
				}
				g_values = std::move(values);
				g_generation.fetch_add(1, std::memory_order_acq_rel);
				WriteLocked(line.c_str());
				std::fprintf(stderr, "%s\n", line.c_str());
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
	}
}

void StartOnce() {
	static std::once_flag once;
	std::call_once(once, [] { std::thread(Poll).detach(); });
}

} // namespace

uint32_t Generation() {
	StartOnce();
	return g_generation.load(std::memory_order_acquire);
}

int Lookup(const char* name, int fallback) {
	{
		std::lock_guard lock(g_mutex);
		if (const auto it = g_values.find(name); it != g_values.end()) {
			return it->second;
		}
	}
	if (const char* v = std::getenv(name); v != nullptr) {
		char*      end   = nullptr;
		const long value = std::strtol(v, &end, 10);
		if (end != v) return static_cast<int>(value); // (not a number, "on": as if it was not set)
	}
	return fallback;
}

void Stat(const char* line) {
	StartOnce();
	std::lock_guard lock(g_mutex);
	WriteLocked(line);
}

void StatOnce(const char* key, const char* line) {
	StartOnce();
	static std::set<std::string> seen;
	std::lock_guard              lock(g_mutex);
	if (seen.size() >= 1024 || !seen.insert(key).second) {
		return;
	}
	WriteLocked(line);
}

} // namespace Common::Live
