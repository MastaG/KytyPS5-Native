#include "graphics/picture/framegen/mako/hostProcess.h"

#include "common/childLauncher.h"

#include <array>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace Picture::FrameGen::Mako {

bool HostProcess::Start(const ProgramSettings& settings, std::string* why) {
	int theirs = -1;
	if (!m_control.Open(&theirs)) {
		*why = "socketpair failed";
		return false;
	}
	Common::ChildLauncher::Request start;
	start.program = settings.host;
	start.args    = {settings.host};
	if (!settings.package.empty()) start.args.push_back(settings.package);
	start.env   = Protocol::ProgramEnvironment(Common::ChildLauncher::Environment());
	start.fd    = theirs;
	start.fd_as = Protocol::kHostFd;
	Common::ChildLauncher::Child first;
	const int                    result = Common::ChildLauncher::Spawn(start, &first); // (not by this process: childLauncher.h)
	close(theirs);
	if (result != 0) {
		m_control.Close();
		*why = "cannot start " + settings.host + ": " + std::strerror(result);
		return false;
	}
	if (!Common::ChildLauncher::Exited(first, 10000)) { // (the first process exits at once; the program goes on in the background)
		(void)Common::ChildLauncher::Kill(first, 2000);
		m_control.Close();
		*why = settings.host + " did not go to the background within 10 s";
		return false;
	}
	m_control.SetReplyTimeout(kSetupSeconds);
	Protocol::Reply reply;
	if (!m_control.Call(Protocol::Ask(Protocol::Op::Hello), &reply, why)) {
		*why = "hello: " + *why;
		return false;
	}
	if (*why = Protocol::HelloMismatch(reply); !why->empty()) return false;
	m_label = Protocol::TextOf(reply);
	return true;
}

bool HostProcess::ChooseGpu(const uint8_t (&device_uuid)[16], const uint8_t (&driver_uuid)[16], std::string* why) {
	Protocol::Reply reply;
	if (!m_control.Call(Protocol::Ask(Protocol::Op::Devices), &reply, why)) {
		*why = "devices: " + *why;
		return false;
	}
	const auto choice = Protocol::ChooseGpu(reply, device_uuid, driver_uuid);
	m_gpu             = choice.index;
	*why              = choice.why;
	m_control.SetReplyTimeout(kReplySeconds);
	return m_gpu >= 0;
}

void HostProcess::Watch(std::function<void()> ended) {
	m_stop_fd = eventfd(0, EFD_CLOEXEC);
	m_watch   = std::thread([control = m_control.Fd(), stop = m_stop_fd, ended = std::move(ended)] {
        sigset_t all_signals;
        sigfillset(&all_signals);
        pthread_sigmask(SIG_BLOCK, &all_signals, nullptr);
        std::array<pollfd, 2> p {pollfd {control, POLLRDHUP, 0}, pollfd {stop, POLLIN, 0}};
        while (poll(p.data(), p.size(), -1) < 0 && errno == EINTR) {
        }
        if ((p[1].revents & POLLIN) == 0) ended();
    });
}

void HostProcess::Stop() {
	if (m_watch.joinable()) {
		const uint64_t one = 1;
		(void)write(m_stop_fd, &one, sizeof(one));
		m_watch.join();
	}
	if (m_stop_fd >= 0) close(m_stop_fd);
	m_stop_fd = -1;
	m_control.Close();
}

} // namespace Picture::FrameGen::Mako
