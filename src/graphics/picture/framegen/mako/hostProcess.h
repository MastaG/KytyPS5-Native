// mako-fg-host as a process: its start, the first words with it, and the watch for its end.
#pragma once
#include "graphics/picture/framegen/mako/channel.h"
#include "graphics/picture/framegen/mako/settings.h"

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace Picture::FrameGen::Mako {

constexpr int kSetupSeconds = 120; // for an answer that takes starting the program or opening a context (shader compilation)
constexpr int kReplySeconds = 3;   // for any other

class HostProcess {
public:
	~HostProcess() { Stop(); }

	// Starts the program and asks what it speaks. False: `why` says; Stop clears up.
	bool Start(const ProgramSettings& settings, std::string* why);
	// Settles on the GPU Kyty renders on, by its UUIDs. False: `why` says.
	bool ChooseGpu(const uint8_t (&device_uuid)[16], const uint8_t (&driver_uuid)[16], std::string* why);
	// From now on `ended` is called once if the program ends by itself, on a thread of the watch's own.
	void Watch(std::function<void()> ended);
	// Ends the watch and closes the control socket, at which the program ends.
	void Stop();

	Channel&           Control() { return m_control; }
	int32_t            Gpu() const { return m_gpu; }
	const std::string& Label() const { return m_label; } // what the program calls itself

private:
	Channel           m_control;
	std::atomic<bool> m_ending {false}; // by Stop, not by itself
	std::thread       m_watch;
	int32_t           m_gpu = -1;
	std::string       m_label;
};

} // namespace Picture::FrameGen::Mako
