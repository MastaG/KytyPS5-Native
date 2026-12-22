#include "common/childLauncher.h"

#include <gtest/gtest.h>

#if defined(__linux__)

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

// The launcher that starts Kyty's child processes without the emulator's open files (common/childLauncher.h). Real processes,
// no GPU: that a child does not have a file opened after Start is what keeps it from waiting in the GPU driver.

namespace {

namespace CL = Common::ChildLauncher;
namespace fs = std::filesystem;
using Clock  = std::chrono::steady_clock;

fs::path TempFile(const char* name) {
	return fs::temp_directory_path() / ("kyty-child-launcher-" + std::to_string(getpid()) + "-" + name);
}
std::string ReadAll(const fs::path& p) {
	std::ifstream     f(p);
	std::stringstream s;
	s << f.rdbuf();
	return s.str();
}
CL::Request Shell(const std::string& script, const fs::path& log = {}) {
	CL::Request r;
	r.program = "/bin/sh";
	r.args    = {"sh", "-c", script};
	r.env     = CL::Environment();
	r.log     = log.string();
	return r;
}
double Since(Clock::time_point t) {
	return std::chrono::duration<double>(Clock::now() - t).count();
}
// Whether the process runs (an ended one that nobody has collected does not).
bool Runs(int pid) {
	const std::string s = ReadAll("/proc/" + std::to_string(pid) + "/stat");
	const size_t      p = s.rfind(')');
	return p != std::string::npos && p + 2 < s.size() && s[p + 2] != 'Z' && s[p + 2] != 'X';
}
// The launcher: the parent of what it starts.
int LauncherPid() {
	const fs::path log = TempFile("ppid");
	CL::Child      c;
	if (CL::Spawn(Shell("echo $PPID", log), &c) != 0 || !CL::Exited(c, 5000)) return 0;
	const int pid = std::atoi(ReadAll(log).c_str());
	fs::remove(log);
	return pid;
}
// Runs one ChildLauncherInner test in a process with a launcher of its own. `before`: shell commands ahead of it.
void RunInner(const char* name, const fs::path& file, int* wait_status, const char* before = "") {
	CL::Request r = Shell(std::string(before) + "exec \"$1\" \"--gtest_filter=ChildLauncherInner." + name + "\"", TempFile("inner-log"));
	r.args.insert(r.args.end(), {"sh", fs::read_symlink("/proc/self/exe").string()});
	r.env.push_back("KYTY_TEST_CHILD_LAUNCHER_INNER=" + file.string());
	CL::Child c;
	ASSERT_EQ(CL::Spawn(r, &c), 0);
	ASSERT_TRUE(CL::Exited(c, 20000, wait_status));
	if (!WIFSIGNALED(*wait_status)) {
		EXPECT_EQ(WEXITSTATUS(*wait_status), 0) << ReadAll(r.log);
	}
	fs::remove(r.log);
}
bool GoneWithin(int pid, double seconds) {
	const auto t = Clock::now();
	while (Runs(pid)) {
		if (Since(t) > seconds) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	return true;
}

} // namespace

TEST(ChildLauncher, ExitStatus) {
	CL::Child c;
	ASSERT_EQ(CL::Spawn(Shell("exit 3"), &c), 0);
	EXPECT_GT(c.pid, 0);
	int st = 0;
	ASSERT_TRUE(CL::Exited(c, 5000, &st));
	EXPECT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 3);
	EXPECT_EQ(c.pid, 0);
	EXPECT_TRUE(CL::Exited(c, 0)) << "an empty child has ended";
}

TEST(ChildLauncher, ArgumentsEnvironmentAndLog) {
	const fs::path log = TempFile("log");
	CL::Request    r   = Shell("echo \"$KYTY_TEST_VALUE|$1|$#\"; echo err >&2", log);
	r.args.insert(r.args.end(), {"name", "a b", ""});
	r.env.push_back("KYTY_TEST_VALUE=x=y z");
	CL::Child c;
	ASSERT_EQ(CL::Spawn(r, &c), 0);
	ASSERT_TRUE(CL::Exited(c, 5000));
	EXPECT_EQ(ReadAll(log), "x=y z|a b|2\nerr\n");
	fs::remove(log);
}

// The reason for the launcher: what the emulator opens later (the GPU) is not in the child, not even until its exec.
TEST(ChildLauncher, ChildHasNoFileOpenedLater) {
	const fs::path file = TempFile("later"), log = TempFile("fds");
	const int      fd = open(file.c_str(), O_RDWR | O_CREAT, 0600); // (without close-on-exec: posix_spawn here would pass it on)
	ASSERT_GE(fd, 0);
	CL::Child c;
	ASSERT_EQ(CL::Spawn(Shell("ls -l /proc/$PPID/fd /proc/self/fd", log), &c), 0);
	ASSERT_TRUE(CL::Exited(c, 5000));
	const std::string out = ReadAll(log);
	EXPECT_NE(out.find("/proc/self/fd"), std::string::npos) << out;
	EXPECT_EQ(out.find(file.string()), std::string::npos) << out;
	close(fd);
	fs::remove(file);
	fs::remove(log);
}

// Tools find the game by the emulator's name and arguments: the launcher has neither.
TEST(ChildLauncher, NameOfItsOwn) {
	const fs::path log = TempFile("name");
	CL::Child      c;
	ASSERT_EQ(CL::Spawn(Shell("cat /proc/$PPID/comm; tr '\\0' ' ' < /proc/$PPID/cmdline", log), &c), 0);
	ASSERT_TRUE(CL::Exited(c, 5000));
	std::string out = ReadAll(log);
	while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
	EXPECT_EQ(out, "kyty-launch\nkyty-launch");
	fs::remove(log);
}

TEST(ChildLauncher, OneFileUnderItsNumber) {
	int sv[2];
	ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
	CL::Request r = Shell("echo hello >&7");
	r.fd          = sv[1];
	r.fd_as       = 7;
	CL::Child c;
	ASSERT_EQ(CL::Spawn(r, &c), 0);
	close(sv[1]);
	char    text[16] {};
	ssize_t n = read(sv[0], text, sizeof(text) - 1);
	EXPECT_EQ(std::string(text), "hello\n");
	n = read(sv[0], text, 1);
	EXPECT_EQ(n, 0) << "the launcher does not keep the file";
	ASSERT_TRUE(CL::Exited(c, 5000));
	close(sv[0]);
}

TEST(ChildLauncher, MissingProgram) {
	CL::Request r;
	r.program = "/nonexistent/program";
	r.args    = {"program"};
	CL::Child c;
	EXPECT_EQ(CL::Spawn(r, &c), ENOENT);
	EXPECT_EQ(c.pid, 0);
	ASSERT_EQ(CL::Spawn(Shell("exit 0"), &c), 0) << "the launcher goes on";
	EXPECT_TRUE(CL::Exited(c, 5000));
}

TEST(ChildLauncher, TooLongIsRefused) {
	CL::Request r = Shell("exit 0");
	r.env.push_back("X=" + std::string(300 * 1024, 'x'));
	CL::Child c;
	EXPECT_EQ(CL::Spawn(r, &c), E2BIG);
	ASSERT_EQ(CL::Spawn(Shell("exit 0"), &c), 0);
	EXPECT_TRUE(CL::Exited(c, 5000));
}

TEST(ChildLauncher, EndIsSeenAtOnceAndWaitHasALimit) {
	CL::Child c;
	ASSERT_EQ(CL::Spawn(Shell("sleep 0.5"), &c), 0);
	const auto t = Clock::now();
	EXPECT_FALSE(CL::Exited(c, 0));
	EXPECT_FALSE(CL::Exited(c, 100));
	EXPECT_LT(Since(t), 0.4);
	EXPECT_TRUE(CL::Exited(c, 5000));
	EXPECT_LT(Since(t), 2.0);
}

TEST(ChildLauncher, KillTakesTheWholeGroup) {
	const fs::path file = TempFile("grandchild");
	CL::Child      c;
	ASSERT_EQ(CL::Spawn(Shell("sleep 300 & echo $! > " + file.string() + "; trap '' TERM; wait; sleep 300"), &c), 0);
	const auto t = Clock::now();
	while (ReadAll(file).empty() && Since(t) < 5) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	const int child = c.pid, grandchild = std::atoi(ReadAll(file).c_str());
	ASSERT_GT(grandchild, 0);
	EXPECT_TRUE(Runs(child) && Runs(grandchild));
	EXPECT_TRUE(CL::Kill(c, 2000));
	EXPECT_EQ(c.pid, 0);
	EXPECT_TRUE(GoneWithin(child, 2) && GoneWithin(grandchild, 2));
	fs::remove(file);
}

TEST(ChildLauncher, AnyNumberForTheFile) {
	for (int as = 3; as < 10; as++) { // (one of them is the number it has in the launcher; a shell takes one digit)
		int sv[2];
		ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
		CL::Request r = Shell("echo x >&" + std::to_string(as));
		r.fd          = sv[1];
		r.fd_as       = as;
		CL::Child c;
		ASSERT_EQ(CL::Spawn(r, &c), 0);
		close(sv[1]);
		char text[4] {};
		EXPECT_EQ(read(sv[0], text, sizeof(text) - 1), 2) << as;
		EXPECT_TRUE(CL::Exited(c, 5000));
		close(sv[0]);
	}
}

// A signal that the waiting thread handles does not end the wait: a caller would kill a healthy child.
TEST(ChildLauncher, SignalsDoNotShortenAWait) {
	struct sigaction act {}, old {};
	act.sa_handler = [](int) {};
	ASSERT_EQ(sigaction(SIGALRM, &act, &old), 0); // (no SA_RESTART)
	const itimerval every {{0, 20000}, {0, 20000}}, off {};
	CL::Child       c;
	ASSERT_EQ(CL::Spawn(Shell("sleep 1"), &c), 0);
	setitimer(ITIMER_REAL, &every, nullptr);
	const auto t       = Clock::now();
	const bool early   = CL::Exited(c, 400);
	const double waited = Since(t);
	const bool ended   = CL::Exited(c, 5000);
	setitimer(ITIMER_REAL, &off, nullptr);
	sigaction(SIGALRM, &old, nullptr);
	EXPECT_FALSE(early);
	EXPECT_GE(waited, 0.39);
	EXPECT_TRUE(ended);
}

// A launcher that is held up: the request fails in time and harms neither what runs nor what comes later.
TEST(ChildLauncher, LateLauncherHarmsNobody) {
	const fs::path file = TempFile("late");
	CL::Request    keep = Shell("sleep 300");
	keep.ends_with_us   = true;
	CL::Child running, c;
	ASSERT_EQ(CL::Spawn(keep, &running), 0);
	const int launcher = LauncherPid();
	ASSERT_GT(launcher, 1);
	kill(launcher, SIGSTOP);
	const auto t = Clock::now();
	EXPECT_EQ(CL::Spawn(Shell("echo ran > " + file.string()), &c), ETIMEDOUT);
	EXPECT_GE(Since(t), 4.5);
	EXPECT_LT(Since(t), 7.0);
	EXPECT_EQ(c.pid, 0);
	kill(launcher, SIGCONT);
	const fs::path log = TempFile("next");
	ASSERT_EQ(CL::Spawn(Shell("echo next", log), &c), 0) << "a later request gets its own answer";
	int st = 0;
	EXPECT_TRUE(CL::Exited(c, 5000, &st));
	EXPECT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
	EXPECT_EQ(ReadAll(log), "next\n");
	std::this_thread::sleep_for(std::chrono::milliseconds(2500)); // (longer than the grace time at the emulator's end)
	EXPECT_FALSE(fs::exists(file)) << "what nobody waited for was not started";
	EXPECT_TRUE(Runs(running.pid)) << "a running child is not touched";
	EXPECT_TRUE(CL::Kill(running, 2000));
	fs::remove(log);
}

TEST(ChildLauncher, SeveralThreads) {
	std::vector<std::thread> threads;
	std::atomic<int>         right {0};
	for (int i = 0; i < 8; i++) {
		threads.emplace_back([i, &right] {
			for (int k = 0; k < 5; k++) {
				CL::Child c;
				int       st = 0;
				if (CL::Spawn(Shell("exit " + std::to_string(i * 5 + k)), &c) == 0 && CL::Exited(c, 5000, &st) && WEXITSTATUS(st) == i * 5 + k) right++;
			}
		});
	}
	for (auto& t: threads) t.join();
	EXPECT_EQ(right.load(), 40);
}

TEST(ChildLauncher, SeveralAtOnce) {
	CL::Child c[8];
	for (int i = 0; i < 8; i++) ASSERT_EQ(CL::Spawn(Shell("sleep 0." + std::to_string(8 - i) + "; exit " + std::to_string(i)), &c[i]), 0);
	for (int i = 0; i < 8; i++) {
		int st = 0;
		ASSERT_TRUE(CL::Exited(c[i], 5000, &st));
		EXPECT_EQ(WEXITSTATUS(st), i);
	}
}

// The part of EndsWithTheEmulator that plays the emulator: starts two children and goes without a word.
TEST(ChildLauncherInner, StartAndVanish) {
	const char* out = std::getenv("KYTY_TEST_CHILD_LAUNCHER_INNER");
	if (out == nullptr) GTEST_SKIP() << "run by EndsWithTheEmulator";
	const fs::path left = std::string(out) + "-left";
	CL::Child      a, b, d;
	CL::Request    ends = Shell("trap '' TERM HUP; while :; do sleep 1; done"), stays = Shell("sleep 8");
	CL::Request    leaves = Shell("sleep 300 & echo $! > " + left.string()); // (ends at once and leaves one in its group)
	ends.ends_with_us = leaves.ends_with_us = true;
	ASSERT_EQ(CL::Spawn(ends, &a), 0);
	ASSERT_EQ(CL::Spawn(stays, &b), 0);
	ASSERT_EQ(CL::Spawn(leaves, &d), 0);
	while (std::atoi(ReadAll(left).c_str()) == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	std::ofstream(out) << a.pid << " " << b.pid << " " << std::atoi(ReadAll(left).c_str()) << std::endl;
	kill(getpid(), SIGKILL);
}
TEST(ChildLauncherInner, KilledLauncher) {
	if (std::getenv("KYTY_TEST_CHILD_LAUNCHER_INNER") == nullptr) GTEST_SKIP() << "run by LostLauncherIsSaid";
	CL::Child c, d;
	ASSERT_EQ(CL::Spawn(Shell("sleep 300"), &c), 0);
	const int pid = c.pid;
	kill(LauncherPid(), SIGKILL);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	EXPECT_NE(CL::Spawn(Shell("exit 0"), &d), 0);
	EXPECT_FALSE(CL::Exited(c, 200)) << "a lost launcher is not an ended child";
	kill(pid, SIGKILL);
	int st = 0;
	EXPECT_TRUE(CL::Exited(c, 5000, &st));
	EXPECT_EQ(st, -1) << "nobody can say its status";
}
TEST(ChildLauncherInner, IgnoredAndSentSignals) {
	if (std::getenv("KYTY_TEST_CHILD_LAUNCHER_INNER") == nullptr) GTEST_SKIP() << "run by SignalsOfTheEmulatorsGroup";
	const int launcher = LauncherPid();
	ASSERT_GT(launcher, 1) << "SIGCHLD came ignored: an end must be seen all the same";
	for (const int s: {SIGINT, SIGTERM, SIGHUP, SIGQUIT}) kill(launcher, s);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	CL::Child c;
	int       st = 0;
	ASSERT_EQ(CL::Spawn(Shell("kill -TERM $$; sleep 5"), &c), 0);
	ASSERT_TRUE(CL::Exited(c, 3000, &st));
	EXPECT_TRUE(WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM) << "its children take signals as usual";
}

TEST(ChildLauncher, EndsWithTheEmulator) {
	const fs::path file = TempFile("inner");
	int            st   = 0;
	RunInner("StartAndVanish", file, &st);
	EXPECT_TRUE(WIFSIGNALED(st));
	int                ends = 0, stays = 0, left = 0;
	std::istringstream pids(ReadAll(file));
	pids >> ends >> stays >> left;
	ASSERT_GT(ends, 0);
	ASSERT_GT(left, 0);
	EXPECT_TRUE(GoneWithin(ends, 5)) << "its group is killed after the grace time";
	EXPECT_TRUE(GoneWithin(left, 1)) << "and what an ended child has left behind";
	EXPECT_TRUE(Runs(stays)) << "a child that is not marked goes on";
	kill(stays, SIGKILL);
	fs::remove(file);
	fs::remove(file.string() + "-left");
}
TEST(ChildLauncher, LostLauncherIsSaid) {
	int st = 0;
	RunInner("KilledLauncher", TempFile("lost"), &st);
	EXPECT_TRUE(WIFEXITED(st));
}
TEST(ChildLauncher, SignalsOfTheEmulatorsGroup) {
	int st = 0;
	RunInner("IgnoredAndSentSignals", TempFile("signals"), &st, "trap '' CHLD; ");
	EXPECT_TRUE(WIFEXITED(st));
}

int main(int argc, char** argv) {
	CL::Start(argc, argv); // (first, before any thread, as the emulator's main does)
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}

#else

int main() {
	return 0;
}

#endif
