// mako-fg-host as a process: its start, the first words with it, and the watch for its end. On the stage's thread.
#pragma once
#include "common/childLauncher.h"
#include "graphics/picture/framegen/mako/channel.h"
#include "graphics/picture/framegen/mako/settings.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace Picture::FrameGen::Mako {

constexpr double kSetupSeconds = 120; // for an answer that takes starting the program or opening a context (shader compilation)
constexpr double kReplySeconds = 3;   // for any other
constexpr int    kWatchMs      = 500;

// A step of something that waits for the program.
enum class Progress : uint8_t { Later, Done, Failed };

class HostProcess {
public:
	explicit HostProcess(const ProgramSettings& settings): m_settings(settings) {}
	~HostProcess() { Stop(); }

	struct GpuIds {
		uint8_t device[16], driver[16];
	};
	// Starts the program, asks what it speaks and settles on the GPU Kyty renders on (`ours`), in steps: called again until it is not Later. A
	// step does not wait for the program; what it may wait for is the child launcher, 5 s at most. Failed: `why` says, and Stop clears up.
	Progress Start(const GpuIds& ours, std::string* why);
	// It Failed because the launcher or the program's first process was too slow: seconds, as on a machine that stands still. (120 s without an answer are not that.)
	[[nodiscard]] bool WasLate() const { return m_late; }
	// From now on, on a thread of the watch's own: `ended` is called once if the program ends by itself, and until then `look` every 0.5 s.
	void Watch(std::function<void()> ended, std::function<void()> look);
	// Ends the watch and closes the control socket, at which the program ends. At any time.
	void Stop();

	Channel&           Control() { return m_control; }
	int32_t            Gpu() const { return m_gpu; }
	const std::string& Label() const { return m_label; } // what the program calls itself

private:
	enum class At : uint8_t { New, Background, Hello, Devices, Started }; // what comes next

	Progress Spawn(std::string* why);
	Progress GoToBackground(std::string* why);
	Progress TakeHello(std::string* why);
	Progress TakeDevices(const GpuIds& ours, std::string* why);
	void     Ask(Protocol::Op op);
	Progress TakeAnswer(const char* what, Protocol::Reply* reply, std::string* why);

	const ProgramSettings&       m_settings;
	At                           m_at    = At::New;
	double                       m_until = 0; // for what it waits for now
	Common::ChildLauncher::Child m_first;     // it exits at once; the program goes on in the background
	Channel                      m_control;
	std::atomic<bool>            m_ending {false}; // by Stop, not by itself
	std::thread                  m_watch;
	int32_t                      m_gpu  = -1;
	bool                         m_late = false;
	std::string                  m_label;
};

} // namespace Picture::FrameGen::Mako
