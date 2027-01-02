#pragma once

#include "common/liveFlags.h"
#include "graphics/presentation/antiLagHook.h"
#include "graphics/presentation/lagPacer.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>

namespace Libs::VideoOut::AntiLag {

inline const Common::Live::Int g_mode("KYTY_ANTILAG", 0);
inline const Common::Live::Int g_margin_us("KYTY_ANTILAG_MARGIN_US", 8000);

inline int SavedChoice() {
	const char* path = std::getenv("KYTY_MENU_SETTINGS");
	if (path == nullptr || path[0] == '\0') return -1;
	int choice = -1;
	if (FILE* f = std::fopen(path, "r")) {
		char line[256];
		while (std::fgets(line, sizeof(line), f) != nullptr) {
			if (std::strncmp(line, "KYTY_ANTILAG=", 13) == 0) choice = std::atoi(line + 13) != 0 ? 1 : 0;
		}
		std::fclose(f);
	}
	return choice;
}

inline std::atomic<int> g_choice {SavedChoice()};

inline int Choice() { return g_choice.load(std::memory_order_relaxed); }

inline bool On() {
	const int choice = Choice();
	return choice >= 0 ? choice != 0 : g_mode.Get() != 0;
}


class Driver {
public:
	static Driver& Get() {
		static Driver driver;
		return driver;
	}

	void Choose(bool on) {
		std::scoped_lock lock(mutex_);
		pacer_ = LagPacer {};
		gate_  = Gate::Input;
		until_ = 0;
		g_choice.store(on ? 1 : 0, std::memory_order_relaxed);
		Common::Live::Stat(on ? "[antilag] on (menu)" : "[antilag] off (menu)");
	}

	void BeforeFlip() {
		if (!On()) return;
		g_before_input.store(&BeforeInputHook, std::memory_order_release);
		Hold(Gate::Flip);
	}

	void Reserved() {
		if (!On()) return;
		std::scoped_lock lock(mutex_);
		serial_++;
		pacer_.Reserved();
	}

	void Shown(double ready, double at, double interval) {
		if (!On()) return;
		std::scoped_lock lock(mutex_);
		pacer_.SetMargin(g_margin_us.Get() * 1e-6);
		pacer_.Shown(ready, at, interval);
		shown_++;
		if (pacer_.NoEffect()) {
			Tell();
			gate_  = gate_ == Gate::Input ? Gate::Flip : gate_ == Gate::Flip ? Gate::None : Gate::Input;
			pacer_ = LagPacer {};
			rest_  = at + 5;
		} else if (gate_ == Gate::None && at > rest_) {
			gate_  = Gate::Input;
			pacer_ = LagPacer {};
		} else if (shown_ % 250 == 0) {
			Tell();
		}
	}

private:
	enum class Gate { Input, Flip, None };

	static double Now() {
		timespec ts {};
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
	}

	static void SleepUntil(double when) {
		timespec ts {};
		ts.tv_sec  = static_cast<time_t>(when);
		ts.tv_nsec = static_cast<long>((when - static_cast<double>(ts.tv_sec)) * 1e9);
		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
		}
	}

	static void BeforeInputHook() { Get().Hold(Gate::Input); }

	void Hold(Gate at) {
		double until = 0;
		{
			std::scoped_lock lock(mutex_);
			if (!On()) return;
			if (at == Gate::Input) {
				reads_++;
				if (read_serial_ != serial_) {
					read_serial_ = serial_;
					read_frames_++;
				}
			}
			if (at != gate_) return;
			const double now  = Now();
			const double wait = pacer_.Start(now);
			if (wait > 0) until_ = now + wait;
			if (until_ > now) until = until_;
		}
		if (until > 0) SleepUntil(until);
	}

	void Tell() {
		const auto  r      = pacer_.Take();
		const auto  frames = r.frames != 0 ? static_cast<double>(r.frames) : 1.0;
		const char* where  = gate_ == Gate::Input ? "input" : gate_ == Gate::Flip ? "flip" : "off";
		char        line[256];
		std::snprintf(line, sizeof(line),
		              "[antilag] gate %s: %llu frames, held %llu, %.1f ms a frame, spare %.1f ms, late %llu, needs %.1f ms%s%s; %llu input reads in %llu frames", where,
		              static_cast<unsigned long long>(r.frames), static_cast<unsigned long long>(r.slept), r.sleep / frames * 1e3, r.slack / frames * 1e3,
		              static_cast<unsigned long long>(r.late), r.need * 1e3, r.settled ? "" : ", settling", r.no_effect ? ", no effect" : "", static_cast<unsigned long long>(reads_),
		              static_cast<unsigned long long>(read_frames_));
		Common::Live::Stat(line);
		reads_ = read_frames_ = 0;
	}

	std::mutex mutex_;
	LagPacer   pacer_;
	Gate       gate_ = Gate::Input;
	double     until_ = 0, rest_ = 0;
	uint64_t   serial_ = 1, shown_ = 0, reads_ = 0, read_frames_ = 0, read_serial_ = 0;
};

} // namespace Libs::VideoOut::AntiLag
