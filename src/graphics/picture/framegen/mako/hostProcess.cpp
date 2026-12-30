#include "graphics/picture/framegen/mako/hostProcess.h"

#include "graphics/picture/base/base.h"

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <utility>

namespace Picture::FrameGen::Mako {
namespace {
constexpr double kBackgroundSeconds = 10;
} // namespace

Progress HostProcess::Start(const GpuIds& ours, std::string* why) {
	Progress p = Progress::Done;
	while (p == Progress::Done && m_at != At::Started) {
		switch (m_at) {
			case At::New: p = Spawn(why); break;
			case At::Background: p = GoToBackground(why); break;
			case At::Hello: p = TakeHello(why); break;
			case At::Devices: p = TakeDevices(ours, why); break;
			case At::Started: break;
		}
		if (p == Progress::Done) m_at = static_cast<At>(static_cast<uint8_t>(m_at) + 1);
	}
	return p;
}

Progress HostProcess::Spawn(std::string* why) {
	int theirs = -1;
	if (!m_control.Open(&theirs)) {
		*why = "socketpair failed";
		return Progress::Failed;
	}
	Common::ChildLauncher::Request start;
	start.program = m_settings.host;
	start.args    = {m_settings.host};
	if (!m_settings.package.empty()) start.args.push_back(m_settings.package);
	start.env        = Protocol::ProgramEnvironment(Common::ChildLauncher::Environment());
	start.fd         = theirs;
	start.fd_as      = Protocol::kHostFd;
	const int result = Common::ChildLauncher::Spawn(start, &m_first); // (not by this process: childLauncher.h)
	close(theirs);
	if (result != 0) {
		m_late = result == ETIMEDOUT;
		*why = "cannot start " + m_settings.host + ": " + std::strerror(result);
		return Progress::Failed;
	}
	m_until = MonoSec() + kBackgroundSeconds;
	return Progress::Done;
}

Progress HostProcess::GoToBackground(std::string* why) {
	if (Common::ChildLauncher::Exited(m_first, 0)) {
		Ask(Protocol::Op::Hello);
		return Progress::Done;
	}
	if (MonoSec() < m_until) return Progress::Later;
	m_late = true;
	*why   = m_settings.host + " did not go to the background within 10 s";
	return Progress::Failed;
}

// (One that cannot be sent is not answered either: the program has gone.)
void HostProcess::Ask(Protocol::Op op) {
	(void)m_control.Send(Protocol::Ask(op));
	m_until = MonoSec() + kSetupSeconds;
}

Progress HostProcess::TakeAnswer(const char* what, Protocol::Reply* reply, std::string* why) {
	const auto answer = m_control.Receive(reply, 0);
	if (answer == Channel::Answer::NotYet && MonoSec() < m_until) return Progress::Later;
	if (answer == Channel::Answer::There && reply->failed == 0) return Progress::Done;
	*why = std::string(what) + (answer == Channel::Answer::There ? Protocol::TextOf(*reply) : "mako-fg-host stopped responding");
	return Progress::Failed;
}

Progress HostProcess::TakeHello(std::string* why) {
	Protocol::Reply reply;
	if (const auto p = TakeAnswer("hello: ", &reply, why); p != Progress::Done) return p;
	if (*why = Protocol::HelloMismatch(reply); !why->empty()) return Progress::Failed;
	m_label = Protocol::TextOf(reply);
	Ask(Protocol::Op::Devices);
	return Progress::Done;
}

Progress HostProcess::TakeDevices(const GpuIds& ours, std::string* why) {
	Protocol::Reply reply;
	if (const auto p = TakeAnswer("devices: ", &reply, why); p != Progress::Done) return p;
	const auto choice = Protocol::ChooseGpu(reply, ours.device, ours.driver);
	m_gpu             = choice.index;
	*why              = choice.why;
	return m_gpu >= 0 ? Progress::Done : Progress::Failed;
}

void HostProcess::Watch(std::function<void()> ended, std::function<void()> look) {
	m_watch = std::thread([this, control = m_control.Fd(), ended = std::move(ended), look = std::move(look)] {
		sigset_t all_signals;
		sigfillset(&all_signals);
		pthread_sigmask(SIG_BLOCK, &all_signals, nullptr);
		pollfd p {control, POLLRDHUP, 0};
		for (int n = 0; n == 0 || (n < 0 && errno == EINTR);) {
			n = poll(&p, 1, kWatchMs);
			if (n == 0) look();
		}
		if (!m_ending.load()) ended();
	});
}

void HostProcess::Stop() {
	if (m_watch.joinable()) {
		m_ending.store(true);
		m_control.Disconnect(); // (which wakes it)
		m_watch.join();
	}
	m_control.Close();
	if (m_first.pid != 0 && !Common::ChildLauncher::Exited(m_first, 0)) (void)Common::ChildLauncher::Kill(m_first, 2000);
}

} // namespace Picture::FrameGen::Mako
