#include "FileTimeTestUtil.h"
#include "common/assert.h"
#include "common/config.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/hostException.h"
#include "common/logging/log.h"
#include "common/platform/sysDbg.h"
#include "common/standstill.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "common/virtualMemory.h"

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace {

namespace VirtualMemory = Common::VirtualMemory;

constexpr uint64_t PAGE = 0x10000;
constexpr uint64_t BASE = 0x0000'0600'0000'0000ull;

TEST(VirtualMemory, AllocFixedRefusesMappedPagesAndFreeReleasesOnlyItsRange) {
	ASSERT_TRUE(VirtualMemory::AllocFixed(BASE, PAGE, VirtualMemory::Mode::ReadWrite));
	ASSERT_TRUE(VirtualMemory::AllocFixed(BASE + PAGE, PAGE, VirtualMemory::Mode::ReadWrite));

	EXPECT_FALSE(VirtualMemory::AllocFixed(BASE, PAGE, VirtualMemory::Mode::ReadWrite));
	EXPECT_FALSE(VirtualMemory::AllocFixed(BASE - PAGE, 2 * PAGE, VirtualMemory::Mode::ReadWrite));

	ASSERT_TRUE(VirtualMemory::Free(BASE, PAGE));
	EXPECT_FALSE(VirtualMemory::AllocFixed(BASE + PAGE, PAGE, VirtualMemory::Mode::ReadWrite));
	ASSERT_TRUE(VirtualMemory::AllocFixed(BASE, PAGE, VirtualMemory::Mode::ReadWrite));

	EXPECT_TRUE(VirtualMemory::Free(BASE, PAGE));
	EXPECT_TRUE(VirtualMemory::Free(BASE + PAGE, PAGE));
}

volatile uint64_t g_fault_rsp = 0;

// Resolves the write fault on BASE by making the page writable.
bool MakeBaseWritable(const Common::HostException::ExceptionInfo& info) {
	g_fault_rsp = info.rsp;
	return info.type == Common::HostException::ExceptionType::AccessViolation &&
	       info.access_violation_type == Common::HostException::AccessViolationType::Write &&
	       info.access_violation_vaddr == BASE &&
	       VirtualMemory::Protect(BASE, PAGE, VirtualMemory::Mode::ReadWrite);
}

bool RefuseFault(const Common::HostException::ExceptionInfo& /*info*/) {
	return false;
}

TEST(HostException, TheFirstHandlerStaysInstalledAndResolvesFaults) {
	EXPECT_EXIT(
	    {
		    namespace HostException = Common::HostException;
		    const bool installs     = HostException::InstallHandler(MakeBaseWritable) &&
			                          HostException::InstallHandler(MakeBaseWritable) &&
			                          !HostException::InstallHandler(RefuseFault);
		    const bool mapped = VirtualMemory::AllocFixed(BASE, PAGE, VirtualMemory::Mode::Read);
		    auto*      value  = reinterpret_cast<volatile uint32_t*>(BASE);
		    *value            = 7;
		    // The faulting frame's stack pointer lies just below this local.
		    const auto local  = reinterpret_cast<uint64_t>(&value);
		    const bool rsp_ok = g_fault_rsp <= local && local - g_fault_rsp < 0x10000;
		    std::_Exit(installs && mapped && *value == 7 && rsp_ok ? 0 : 1);
	    },
	    testing::ExitedWithCode(0), "");
}

#if KYTY_PLATFORM == KYTY_PLATFORM_LINUX
volatile sig_atomic_t g_dispatched = 0;

// Refuses the fault if the guest signal it raises was delivered before the handler returned.
bool RaiseDispatchDuringFault(const Common::HostException::ExceptionInfo& info) {
	std::raise(Common::HostException::GuestSignalDispatchSignal());
	return g_dispatched == 0 && info.access_violation_vaddr == BASE &&
	       VirtualMemory::Protect(BASE, PAGE, VirtualMemory::Mode::ReadWrite);
}

TEST(HostException, GuestSignalWaitsUntilTheFaultHandlerReturns) {
	EXPECT_EXIT(
	    {
		    std::signal(Common::HostException::GuestSignalDispatchSignal(),
			            [](int) { g_dispatched = 1; });
		    const bool installs = Common::HostException::InstallHandler(RaiseDispatchDuringFault);
		    const bool mapped   = VirtualMemory::AllocFixed(BASE, PAGE, VirtualMemory::Mode::Read);
		    *reinterpret_cast<volatile uint32_t*>(BASE) = 1;
		    std::_Exit(installs && mapped && g_dispatched == 1 ? 0 : 1);
	    },
	    testing::ExitedWithCode(0), "");
}
#endif

TEST(SysDbg, StackUsageReportsTheCallingThreadStackBase) {
	std::thread([] {
		const auto s = SysStackUsage();
		EXPECT_NE(s.reserved_addr, 0u);
		EXPECT_LT(s.reserved_addr, reinterpret_cast<uintptr_t>(&s));
	}).join();
}

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
constexpr int FATAL_EXIT_STATUS = 321;
#else
// POSIX keeps the low 8 bits of the exit status.
constexpr int FATAL_EXIT_STATUS = 321 & 0xff;
#endif

TEST(Assert, ExitMacrosEvaluateOnceAndExitWithTheFatalStatus) {
	int evaluations = 0;
	EXIT_IF(++evaluations == 0);
	EXIT_NOT_IMPLEMENTED(++evaluations == 0);
	EXPECT_EQ(evaluations, 2);

	EXPECT_EXIT(EXIT_IF(evaluations == 2), testing::ExitedWithCode(FATAL_EXIT_STATUS), "");
	EXPECT_EXIT(EXIT_NOT_IMPLEMENTED(true), testing::ExitedWithCode(FATAL_EXIT_STATUS), "");
	EXPECT_EXIT(EXIT("%d\n", evaluations), testing::ExitedWithCode(FATAL_EXIT_STATUS), "");
}

TEST(File, MissingFileStaysInvalidAndCreatedFileRoundTrips) {
	const auto path = std::filesystem::temp_directory_path() / "kyty_common_file_test.bin";
	std::filesystem::remove(path);

	Common::File missing;
	EXPECT_FALSE(missing.Open(path, Common::File::Mode::Read));
	EXPECT_TRUE(missing.IsInvalid());

	const uint32_t value = 0x12345678u;
	{
		Common::File out;
		ASSERT_TRUE(out.Create(path));
		out.Write(&value, sizeof(value));
		EXPECT_EQ(out.Size(), sizeof(value));
	}

	Common::File in;
	ASSERT_TRUE(in.Open(path, Common::File::Mode::Read));
	uint32_t read_value = 0;
	in.Read(&read_value, sizeof(read_value));
	EXPECT_EQ(read_value, value);
	EXPECT_TRUE(in.Seek(2));
	EXPECT_EQ(in.Tell(), 2u);
	in.Close();
	std::filesystem::remove(path);
}

TEST(File, NativeExistenceQueriesFollowTheEntryType) {
	const auto dir  = std::filesystem::temp_directory_path();
	const auto file = dir / "kyty_common_exists_test.bin";
	{
		Common::File out;
		ASSERT_TRUE(out.Create(file));
		const uint8_t byte = 1;
		out.Write(&byte, sizeof(byte));
	}

	EXPECT_TRUE(Common::File::IsDirectoryExisting(dir));
	EXPECT_TRUE(Common::File::IsDirectoryExisting(dir / ""));
	EXPECT_FALSE(Common::File::IsFileExisting(dir));
	EXPECT_EQ(Common::File::Size(dir), 0u);

	EXPECT_TRUE(Common::File::IsFileExisting(file));
	EXPECT_FALSE(Common::File::IsFileExisting(file / ""));
	EXPECT_FALSE(Common::File::IsDirectoryExisting(file));
	EXPECT_EQ(Common::File::Size(file), 1u);

	std::filesystem::remove(file);
	EXPECT_FALSE(Common::File::IsFileExisting(file));
}

TEST(File, GetTimesReportsExactNanoseconds) {
	const auto path = std::filesystem::temp_directory_path() / "kyty_common_time_test.bin";
	ASSERT_TRUE(Common::File().Create(path));
	// A multiple of 100 ns, the Windows file time unit.
	constexpr int64_t WRITE_NS = 1700000000123456700;
	SetUnixWriteTime(path, WRITE_NS);

	const auto times = Common::File::GetTimes(path);
	ASSERT_TRUE(times.has_value());
	EXPECT_EQ(times->write_ns, WRITE_NS);
	EXPECT_GT(times->access_ns, WRITE_NS);

	Common::File in(path, Common::File::Mode::Read);
	const auto   open_times = in.GetTimes();
	ASSERT_TRUE(open_times.has_value());
	EXPECT_EQ(open_times->write_ns, WRITE_NS);
	in.Close();
	std::filesystem::remove(path);
}

std::string ReadAll(const std::filesystem::path& path) {
	std::ifstream file(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(file), {}};
}

TEST(Log, FileGetsPlainTextAndTheConsoleGetsEachLineOnce) {
	EXPECT_EXIT(
	    {
		    const auto dir =
		        std::filesystem::temp_directory_path() /
		        ("kyty_log_test_" +
				 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		    std::filesystem::create_directories(dir);
		    const auto console_file = dir / "console.txt";
		    std::freopen(console_file.string().c_str(), "wb", stdout);
		    Log::Write({}, "p");
		    const auto log_file = dir / "log.txt";
		    std::ofstream(log_file) << "previous run";
		    Config::Initialize();
		    Config::ConfigOptions options;
		    options.printf_direction   = Config::LogDirection::File;
		    options.printf_output_file = log_file;
		    Config::Load(options);
		    Log::Initialize();
		    Log::Write(Log::Color::Red, "a");
		    Log::WriteToConsoleAndLog("b");
		    Log::Flush();
		    const bool file_ok = ReadAll(log_file) == "ab";

		    options.printf_direction = Config::LogDirection::Console;
		    Config::Load(options);
		    Log::Initialize();
		    Log::Write(Log::Color::Red, "c");
		    Log::WriteToConsoleAndLog("d");
		    const bool console_ok = ReadAll(console_file) == "pb\x1b[31mc\x1b[0md";

		    options.printf_direction = Config::LogDirection::Silent;
		    Config::Load(options);
		    Log::Initialize();
		    const bool      silent_ok = Log::IsSilent();
		    std::error_code ec;
		    std::filesystem::remove_all(dir, ec);
		    std::_Exit(file_ok && console_ok && silent_ok ? 0 : 1);
	    },
	    testing::ExitedWithCode(0), "");
}

TEST(StringUtils, PathRoundTripsUtf8) {
	constexpr std::string_view Utf8 = "dir/\xc3\xa9-\xe6\x97\xa5.bin";
	EXPECT_EQ(Common::PathToString(Common::PathFromUtf8(Utf8)), Utf8);
	EXPECT_EQ(Common::PathToGenericString(Common::PathFromUtf8(Utf8)), Utf8);
}

TEST(Thread, MutexIsRecursiveAndCondVarTimesOutOrWakes) {
	Common::Mutex   mutex;
	Common::CondVar cond_var;
	mutex.Lock();
	mutex.Lock();
	mutex.Unlock();
	EXPECT_FALSE(cond_var.WaitFor(&mutex, 1000));

	// With wait slices (Windows, or KYTY_GUEST_WAIT_SLICE_US) a wait returns after one slice to poll for guest
	// signals; on Linux it sleeps until signalled (guest signals arrive as host signals).
	if (Common::GuestWaitSliceMicros() < 1000000u) {
		static int polls = 0;
		polls            = 0;
		Common::CondVar::SetWaitPollCallback([] { polls++; });
		cond_var.Wait(&mutex);
		Common::CondVar::SetWaitPollCallback(nullptr);
		EXPECT_EQ(polls, 1);
	}

	bool        ready = false;
	std::thread signaller([&] {
		Common::LockGuard lock(mutex);
		ready = true;
		cond_var.Signal();
	});
	while (!ready) {
		cond_var.Wait(&mutex);
	}
	mutex.Unlock();
	signaller.join();
}

TEST(Thread, SleepsAtLeastTheRequestedTimeAndIdsAreUniquePerThread) {
	Common::InitializeThreads();
	EXPECT_TRUE(Common::Thread::IsMainThread());

	const auto start = std::chrono::steady_clock::now();
	Common::Thread::SleepMicro(2000);
	EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::microseconds(2000));

	const int id = Common::Thread::GetThreadIdUnique();
	EXPECT_EQ(Common::Thread::GetThreadIdUnique(), id);
	int  other_id   = id;
	bool other_main = true;
	std::thread([&] {
		other_id   = Common::Thread::GetThreadIdUnique();
		other_main = Common::Thread::IsMainThread();
	}).join();
	EXPECT_NE(other_id, id);
	EXPECT_FALSE(other_main);
}

// A machine whose tasks all waited for memory for `full_us` so far, and how often it was asked.
struct Machine {
	std::optional<uint64_t>  full_us = 5000000;
	int                      reads   = 0;
	Common::StandstillWatch  watch {[this] { return ++reads, full_us; }};
};

TEST(Standstill, SaysNothingOfAMachineThatRan) {
	Machine  m;
	uint64_t now = 1000000;
	m.watch.Begin(now);
	for (int i = 0; i < 100; i++) { // 500 ms in polls of 5 ms, each 60 us late, with the 3 % of a game that runs well
		now += 5060;
		*m.full_us += 150;
		m.watch.Look(now, now - 60);
	}
	const auto since = m.watch.Since(now);
	EXPECT_NEAR(since.late_ms, 6.0, 0.001);
	EXPECT_LE(since.full_stall_ms, 15.0);
	EXPECT_FALSE(since.Explains(506));
	EXPECT_FALSE(Common::Standstill {}.Explains(0));
}

TEST(Standstill, ExplainsAWaitThatItFillsForTheMostPart) {
	Machine m;
	m.watch.Begin(1000000);
	*m.full_us += 300000; // memory, while the asking thread itself was in time
	m.watch.Look(1500000, 1500000);
	EXPECT_EQ(m.watch.Since(1500000).full_stall_ms, 300.0);
	EXPECT_EQ(m.watch.Since(1500000).late_ms, 0.0);
	EXPECT_TRUE(m.watch.Since(1500000).Explains(500));
	EXPECT_FALSE(m.watch.Since(1600000).Explains(600)); // half of it is not most of it

	m.watch.Begin(2000000); // the thread itself: one poll that was to take 5 ms
	m.watch.Look(9000000, 2005000);
	EXPECT_EQ(m.watch.Since(9000000).late_ms, 6995.0);
	EXPECT_TRUE(m.watch.Since(9000000).Explains(7000));

	m.watch.Begin(10000000); // both at once are the same time, not twice as much
	*m.full_us += 200000;
	m.watch.Look(10500000, 10300000);
	EXPECT_FALSE(m.watch.Since(10500000).Explains(500));
	m.watch.Begin(11000000); // and the next wait begins at nothing
	m.watch.Look(11500000, 11500000);
	EXPECT_EQ(m.watch.Since(11500000).full_stall_ms, 0.0);
	EXPECT_EQ(m.watch.Since(11500000).late_ms, 0.0);
}

// A wait of half a second, looked at every 100 ms, as an upscaler's frame is.
TEST(Standstill, CountsWhatLiesWithinTheWait) {
	Machine    m;
	const auto wait = [&m](uint64_t from, uint64_t stall_us, uint64_t stalls_at_ms) {
		m.watch.Begin(from);
		for (uint64_t ms = 100; ms <= 500; ms += 100) {
			*m.full_us += ms == stalls_at_ms ? stall_us : 0;
			m.watch.Look(from + ms * 1000, from + ms * 1000);
		}
		return m.watch.Since(from + 500000);
	};
	for (const uint64_t at: {100, 300, 500}) { // wherever in it
		EXPECT_EQ(wait(1000000 + at * 10000, 300000, at).full_stall_ms, 300.0);
	}
	m.watch.Begin(20000000);
	*m.full_us += 240000; // just before it, and 20 ms within
	const auto since = wait(20240000, 20000, 200);
	EXPECT_EQ(since.full_stall_ms, 20.0);
	EXPECT_FALSE(since.Explains(500));
	*m.full_us += 9000000; // more than the wait it cannot be
	m.watch.Begin(30000000);
	*m.full_us += 9000000;
	EXPECT_EQ(m.watch.Since(30300000).full_stall_ms, 300.0);
}

TEST(Standstill, ReadsSeldomHoweverOftenItIsAsked) {
	Machine  m;
	uint64_t now = 1000000;
	for (int i = 0; i < 1000; i++, now += 2000) { // for 2 s, with a new wait at every other poll
		if (i % 2 == 0) {
			m.watch.Begin(now);
		} else {
			m.watch.Look(now, now);
		}
	}
	EXPECT_GE(m.reads, 80);
	EXPECT_LE(m.reads, 101);
}

TEST(Standstill, WorksWithoutTheFile) {
	Machine m;
	m.full_us.reset();
	m.watch.Begin(1000000);
	m.watch.Look(3000000, 1100000);
	EXPECT_EQ(m.watch.Since(3000000).full_stall_ms, 0.0);
	EXPECT_TRUE(m.watch.Since(3000000).Explains(2000));
	m.watch.Begin(4000000);
	m.full_us = 7000000; // it can be read all at once: that is no stall of 7 s
	EXPECT_EQ(m.watch.Since(5000000).full_stall_ms, 0.0);

	EXPECT_EQ(Common::FullStallUs("some avg10=4.89 avg60=16.44 avg300=7.04 total=40082488\nfull avg10=4.76 avg60=15.94 avg300=6.81 total=38681339\n"), 38681339u);
	for (const char* none: {"", "some avg10=0.00 avg60=0.00 avg300=0.00 total=5\n", "full avg10=0.00", "full avg10=0.00 total=\n"}) {
		EXPECT_FALSE(Common::FullStallUs(none).has_value());
	}
	Common::StandstillWatch real; // this machine's own, where it has one
	real.Begin(1000000);
	EXPECT_LE(real.Since(1300000).full_stall_ms, 300.0);
}

} // namespace

int main(int argc, char** argv) {
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
