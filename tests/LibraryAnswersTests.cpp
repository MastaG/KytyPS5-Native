#include "common/abi.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "kernel/fileSystem.h"
#include "libs/controller.h"
#include "libs/errno.h"
#include "libs/systemService.h"
#include "loader/symbolDatabase.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

// Answers of the system libraries that are known from a console or from titles' own code, asked for through the exports.

namespace Libs {
namespace LibKeyboard {
void InitKeyboard_1(Loader::SymbolDatabase* symbols);
} // namespace LibKeyboard
void InitSysmodule_1(Loader::SymbolDatabase* symbols);
void InitLibKernel_1(Loader::SymbolDatabase* symbols);
void InitPad_1(Loader::SymbolDatabase* symbols);
void InitSystemService_1(Loader::SymbolDatabase* symbols);
void InitWebBrowserDialog_1(Loader::SymbolDatabase* symbols);
namespace LibVoiceQoS {
void InitAudio_1_VoiceQoS(Loader::SymbolDatabase* symbols);
} // namespace LibVoiceQoS
namespace LibNetCtl {
void InitNet_1_NetCtl(Loader::SymbolDatabase* symbols);
} // namespace LibNetCtl
namespace LibNpWebApi2 {
void InitNet_1_NpWebApi2(Loader::SymbolDatabase* symbols);
} // namespace LibNpWebApi2
} // namespace Libs

namespace {

class LibraryAnswers: public testing::Test {
protected:
	template <typename F>
	F Find(const char* nid) {
		const auto* symbol = m_symbols.FindByNid(nid, Loader::SymbolType::Func);
		EXPECT_NE(symbol, nullptr) << nid;
		return symbol != nullptr ? reinterpret_cast<F>(symbol->vaddr) : nullptr;
	}

	Loader::SymbolDatabase m_symbols;
};

// A PS5 (13.59) refuses this for a DualSense opened the normal way.
TEST_F(LibraryAnswers, ExtControllerInformationIsNotForANormalController) {
	Libs::InitPad_1(&m_symbols);
	const auto init = Find<int(KYTY_SYSV_ABI*)()>("hv1luiJrqQM");
	const auto open = Find<int(KYTY_SYSV_ABI*)(int, int, int, const void*)>("xk0AcarP3V4");
	const auto ext  = Find<int(KYTY_SYSV_ABI*)(int, void*)>("hGbf2QTBmqc");

	std::array<uint8_t, 64> info;
	info.fill(0xcc);
	const auto untouched = info;
	ASSERT_EQ(init(), OK);
	const int handle = open(Config::GetUserId(), 0, 0, nullptr);
	ASSERT_GT(handle, 0);
	EXPECT_EQ(ext(handle, info.data()), static_cast<int>(0x80920101u));
	EXPECT_EQ(info, untouched);
	EXPECT_EQ(ext(0x7fffffff, info.data()), Libs::Controller::PAD_ERROR_INVALID_HANDLE);
}

// A PS5 (11.60, 12.40): a record of another size is refused and left alone. It ended the emulator.
TEST_F(LibraryAnswers, NatInfoOfAnotherSize) {
	Libs::LibNetCtl::InitNet_1_NetCtl(&m_symbols);
	const auto get_nat_info = Find<int(KYTY_SYSV_ABI*)(uint32_t*)>("JO4yuTuMoKI");

	EXPECT_EQ(get_nat_info(nullptr), static_cast<int>(0x80412107u));
	for (const uint32_t size: {0u, 4u, 12u, 20u}) {
		std::array<uint32_t, 8> info;
		info.fill(0xcccccccc);
		info[0]              = size;
		const auto untouched = info;
		EXPECT_EQ(get_nat_info(info.data()), static_cast<int>(0x80412111u));
		EXPECT_EQ(info, untouched);
	}
	std::array<uint32_t, 4> info {16};
	EXPECT_EQ(get_nat_info(info.data()), OK);
}

// A PS5 (11.60, a payload process: xXPBSXx, AnyPS5 PR 16546).
TEST_F(LibraryAnswers, PlayerDialogParameter) {
	Libs::InitSystemService_1(&m_symbols);
	const auto initialize = Find<void(KYTY_SYSV_ABI*)(void*)>("m5CYKX20wfg");

	std::array<uint32_t, 20> param;
	param.fill(0xaaaaaaaa);
	initialize(param.data());
	EXPECT_EQ(param[0], 0x40u);
	EXPECT_EQ(param[3], 0xffffffffu);
	for (size_t i = 1; i < 16; i++) {
		if (i != 3) {
			EXPECT_EQ(param[i], 0u) << i;
		}
	}
	EXPECT_EQ(param[16], 0xaaaaaaaau);
	initialize(nullptr);
}

// A PS5 (13.40 inside a retail title: frankea, AnyPS5 PR 10077; 12.40 agrees on 1000 and 1001: obSCEne's log): an unknown id is an error and writes nothing.
TEST_F(LibraryAnswers, SystemParameters) {
	Libs::InitSystemService_1(&m_symbols);
	const auto get_int = Find<int(KYTY_SYSV_ABI*)(int, int*)>("fZo48un7LK4");

	for (const int id: {1, 2, 3, 4, 5, 100, 208, 300, 400}) {
		int value = 0x5a5a5a5a;
		EXPECT_EQ(get_int(id, &value), OK) << id;
		EXPECT_NE(value, 0x5a5a5a5a) << id;
	}
	int value = 0;
	EXPECT_EQ(get_int(210, &value), OK);
	EXPECT_EQ(value, 71);
	value = 0x5a5a5a5a;
	for (const int id: {0, 6, 7, 8, 112, 199, 214, 401, 999, 1000, 1001, 2048}) {
		EXPECT_EQ(get_int(id, &value), Libs::SystemService::SYSTEM_SERVICE_ERROR_PARAMETER) << id;
	}
	EXPECT_EQ(value, 0x5a5a5a5a);
	EXPECT_EQ(get_int(100, nullptr), Libs::SystemService::SYSTEM_SERVICE_ERROR_PARAMETER);
}

// KYTY_DEVLOG: emptied at start, writable, and bounded by what is written in all of its files together.
TEST_F(LibraryAnswers, DevLogFolder) {
	namespace FileSystem = Libs::LibKernel::FileSystem;
	using namespace Libs::LibKernel;
	constexpr int WRITE_CREATE = 0x0201, READ_WRITE_CREATE = 0x0202, READ = 0;

	const auto root   = std::filesystem::temp_directory_path() / ("kyty_devlog_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
	const auto folder = root / "PPSA00000";
	const auto beside = root / "keep.txt";
	std::filesystem::remove_all(root);
	std::filesystem::create_directories(folder / "old");
	std::ofstream(folder / "old" / "last.log") << "last run";
	std::ofstream(beside) << "keep";

	EXPECT_EQ(FileSystem::KernelOpen("/devlog/app/a.log", WRITE_CREATE, 0777), KERNEL_ERROR_ENOENT);
	ASSERT_TRUE(FileSystem::MountDevLog(folder, 100)); // (mounted again below with a new hundred)
	EXPECT_TRUE(std::filesystem::is_empty(folder));
	EXPECT_TRUE(std::filesystem::exists(beside));

	const std::string text(60, 'x');
	const int         first = FileSystem::KernelOpen("/devlog/app/a.log", WRITE_CREATE, 0777);
	ASSERT_GE(first, 3);
	EXPECT_EQ(FileSystem::KernelWrite(first, text.data(), 60), 60);
	EXPECT_EQ(FileSystem::KernelWrite(first, text.data(), 41), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelPwrite(first, text.data(), 20, 0), 20); // written over, and counted
	const int second = FileSystem::KernelOpen("/devlog/app/sub/b.log", READ_WRITE_CREATE, 0777);
	ASSERT_GE(second, 3);
	const FileSystem::KernelIovec parts[2] {{const_cast<char*>(text.data()), 10}, {const_cast<char*>(text.data()), 11}};
	EXPECT_EQ(FileSystem::KernelWritev(second, parts, 2), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelWritev(second, parts, 1), 10);
	EXPECT_EQ(FileSystem::KernelPwrite(second, text.data(), 11, 0), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelWrite(second, text.data(), 10), 10); // the last ones
	EXPECT_EQ(FileSystem::KernelWrite(second, text.data(), 1), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelClose(first), 0);
	EXPECT_EQ(FileSystem::KernelClose(second), 0);
	EXPECT_EQ(std::filesystem::file_size(folder / "a.log"), 60u);

	// Another mount has no bound of its own, and a full log can still be opened.
	FileSystem::Mount(root, "/temp0");
	const int other = FileSystem::KernelOpen("/temp0/other.dat", WRITE_CREATE, 0777);
	ASSERT_GE(other, 3);
	EXPECT_EQ(FileSystem::KernelWrite(other, text.data(), 60), 60);
	EXPECT_EQ(FileSystem::KernelWrite(other, text.data(), 60), 60);
	EXPECT_EQ(FileSystem::KernelClose(other), 0);
	const int again = FileSystem::KernelOpen("/devlog/app/a.log", READ, 0);
	ASSERT_GE(again, 3);
	EXPECT_EQ(FileSystem::KernelLseek(again, 0, 2), 60);
	EXPECT_EQ(FileSystem::KernelClose(again), 0);

	// A file that grows without being written counts too: truncated longer, by descriptor or by name, or written behind its end.
	ASSERT_TRUE(FileSystem::MountDevLog(folder, 100));
	const int grown = FileSystem::KernelOpen("/devlog/app/c.log", READ_WRITE_CREATE, 0777);
	ASSERT_GE(grown, 3);
	EXPECT_EQ(FileSystem::KernelFtruncate(grown, 101), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelFtruncate(grown, 40), 0); // 60 left
	EXPECT_EQ(FileSystem::KernelFtruncate(grown, 10), 0); // shorter: free, and nothing comes back
	EXPECT_EQ(FileSystem::KernelTruncate("/devlog/app/c.log", 71), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelTruncate("/devlog/app/c.log", 30), 0); // 40 left
	EXPECT_EQ(FileSystem::KernelPwrite(grown, text.data(), 10, 61), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelPwrite(grown, text.data(), 10, 50), 10); // 10 left
	EXPECT_EQ(FileSystem::KernelLseek(grown, 65, 0), 65);
	EXPECT_EQ(FileSystem::KernelWrite(grown, text.data(), 6), KERNEL_ERROR_ENOSPC);
	EXPECT_EQ(FileSystem::KernelWrite(grown, text.data(), 5), 5);
	EXPECT_EQ(FileSystem::KernelTruncate("/temp0/other.dat", 4096), 0); // no bound there
	EXPECT_EQ(FileSystem::KernelClose(grown), 0);
	EXPECT_EQ(std::filesystem::file_size(folder / "c.log"), 70u);

	std::ofstream(root / "file") << "";
	EXPECT_FALSE(FileSystem::MountDevLog(root / "file" / "below", 100));
	std::filesystem::remove_all(root);
}

// Without PSN there is no push context: an error, not a success with nothing written.
TEST_F(LibraryAnswers, NoPushContextWithoutPsn) {
	Libs::LibNpWebApi2::InitNet_1_NpWebApi2(&m_symbols);
	const auto create = Find<int(KYTY_SYSV_ABI*)(int, char*)>("NNVf18SlbT8");
	ASSERT_NE(create, nullptr);

	std::array<char, 64> id;
	id.fill('x');
	const auto untouched = id;
	EXPECT_LT(create(1001, id.data()), 0);
	EXPECT_EQ(id, untouched);
	EXPECT_LT(create(1001, nullptr), 0);
}

TEST_F(LibraryAnswers, NoWebBrowser) {
	Libs::InitWebBrowserDialog_1(&m_symbols);
	const auto open     = Find<int(KYTY_SYSV_ABI*)(const void*)>("FraP7debcdg");
	const auto open_for = Find<int(KYTY_SYSV_ABI*)(const void*, const void*)>("O7dIZQrwVFY");
	const auto status   = Find<int(KYTY_SYSV_ABI*)()>("h1dR-t5ISgg");
	ASSERT_NE(open, nullptr);
	ASSERT_NE(open_for, nullptr);

	const std::array<uint8_t, 256> param {};
	EXPECT_LT(open(param.data()), 0);
	EXPECT_LT(open_for(param.data(), param.data()), 0);
	EXPECT_NE(status(), 2); // not running
}

TEST_F(LibraryAnswers, NoVoicePacket) {
	Libs::LibVoiceQoS::InitAudio_1_VoiceQoS(&m_symbols);
	const auto read = Find<int(KYTY_SYSV_ABI*)(int32_t, void*, uint32_t*)>("PWokFqab5q4");
	ASSERT_NE(read, nullptr);

	std::array<uint8_t, 64> data {};
	uint32_t                size = 0x2000;
	EXPECT_EQ(read(1, data.data(), &size), OK);
	EXPECT_EQ(size, 0u);
}

// obSCEne's log of a PS5 (12.40): 1 is the default, and each type set is the type read.
TEST_F(LibraryAnswers, MutexAttributeType) {
	Libs::InitLibKernel_1(&m_symbols);
	using Attribute    = void*;
	const auto init    = Find<int(KYTY_SYSV_ABI*)(Attribute*)>("F8bUHwAG284");
	const auto destroy = Find<int(KYTY_SYSV_ABI*)(Attribute*)>("smWEktiyyG0");
	const auto set     = Find<int(KYTY_SYSV_ABI*)(Attribute*, int)>("iMp8QpE+XO4");
	const auto get     = Find<int(KYTY_SYSV_ABI*)(const Attribute*, int*)>("gquEhBrS2iw");
	ASSERT_NE(get, nullptr);

	Attribute attribute = nullptr;
	int       type      = -1;
	EXPECT_EQ(get(nullptr, &type), Libs::LibKernel::KERNEL_ERROR_EINVAL);
	EXPECT_EQ(get(&attribute, &type), Libs::LibKernel::KERNEL_ERROR_EINVAL);
	EXPECT_EQ(type, -1);
	ASSERT_EQ(init(&attribute), OK);
	EXPECT_EQ(get(&attribute, &type), OK);
	EXPECT_EQ(type, 1);
	for (const int wanted: {2, 3, 4, 1}) {
		EXPECT_EQ(set(&attribute, wanted), OK);
		EXPECT_EQ(get(&attribute, &type), OK);
		EXPECT_EQ(type, wanted);
	}
	EXPECT_EQ(set(&attribute, 5), Libs::LibKernel::KERNEL_ERROR_EINVAL);
	EXPECT_EQ(get(&attribute, &type), OK);
	EXPECT_EQ(type, 1);
	EXPECT_EQ(destroy(&attribute), OK);
}

// A barrier of one lets its thread through every time (obSCEne's log of a PS5, 12.40) and tells it that it was the last with -1
// (11.60, AnyPS5's notes). The errors are FreeBSD 11's (thr_barrier.c).
TEST_F(LibraryAnswers, BarrierAnswers) {
	Libs::InitLibKernel_1(&m_symbols);
	using Barrier           = void*;
	const auto init         = Find<int(KYTY_SYSV_ABI*)(Barrier*, const void*, uint32_t, const char*)>("5dgOEPsEGqw");
	const auto wait         = Find<int(KYTY_SYSV_ABI*)(Barrier*)>("t9vVyTglqHQ");
	const auto destroy      = Find<int(KYTY_SYSV_ABI*)(Barrier*)>("HudB2Jv2MPY");
	const auto posix_init   = Find<int(KYTY_SYSV_ABI*)(Barrier*, const void*, uint32_t)>("ZsXLFtd2jqQ");
	const auto posix_wait   = Find<int(KYTY_SYSV_ABI*)(Barrier*)>("CawZgCYqXWk");
	const auto posix_destroy = Find<int(KYTY_SYSV_ABI*)(Barrier*)>("+Pqub9HZCPo");
	ASSERT_FALSE(HasFailure());
	using Libs::LibKernel::KERNEL_ERROR_EINVAL;

	Barrier barrier = nullptr;
	EXPECT_EQ(init(nullptr, nullptr, 1, "test"), KERNEL_ERROR_EINVAL);
	EXPECT_EQ(init(&barrier, nullptr, 0, "test"), KERNEL_ERROR_EINVAL);
	EXPECT_EQ(barrier, nullptr);
	EXPECT_EQ(wait(&barrier), KERNEL_ERROR_EINVAL);
	EXPECT_EQ(destroy(&barrier), KERNEL_ERROR_EINVAL);
	ASSERT_EQ(init(&barrier, nullptr, 1, nullptr), OK);
	EXPECT_NE(barrier, nullptr);
	EXPECT_EQ(wait(&barrier), -1);
	EXPECT_EQ(wait(&barrier), -1);
	EXPECT_EQ(destroy(&barrier), OK);
	EXPECT_EQ(wait(&barrier), KERNEL_ERROR_EINVAL);

	EXPECT_EQ(posix_init(&barrier, nullptr, 0), Libs::Posix::POSIX_EINVAL);
	ASSERT_EQ(posix_init(&barrier, nullptr, 1), 0);
	EXPECT_EQ(posix_wait(&barrier), -1);
	EXPECT_EQ(posix_destroy(&barrier), 0);
	EXPECT_EQ(posix_wait(&barrier), Libs::Posix::POSIX_EINVAL);

	void*      attribute = nullptr;
	const auto attr_init = Find<int(KYTY_SYSV_ABI*)(void**)>("4nqCnLJSvck");
	const auto attr_set  = Find<int(KYTY_SYSV_ABI*)(void**, int)>("jqrGJJxFhmU");
	const auto attr_get  = Find<int(KYTY_SYSV_ABI*)(void* const*, int*)>("a5JZMyjFV68");
	const auto attr_done = Find<int(KYTY_SYSV_ABI*)(void**)>("AsCQCYTbe80");
	int        shared    = -1;
	EXPECT_EQ(attr_set(&attribute, 0), Libs::Posix::POSIX_EINVAL);
	ASSERT_EQ(attr_init(&attribute), 0);
	EXPECT_EQ(attr_get(&attribute, &shared), 0);
	EXPECT_EQ(shared, 0);
	EXPECT_EQ(attr_set(&attribute, 2), Libs::Posix::POSIX_EINVAL);
	EXPECT_EQ(attr_set(&attribute, 1), 0);
	EXPECT_EQ(attr_get(&attribute, &shared), 0);
	EXPECT_EQ(shared, 1);
	EXPECT_EQ(attr_done(&attribute), 0);
	EXPECT_EQ(attr_done(&attribute), Libs::Posix::POSIX_EINVAL);
}

// No thread leaves a round before the last one came to it, one thread of each round is told, and the thread that is told may
// destroy the barrier at once.
TEST_F(LibraryAnswers, BarrierKeepsThreadsInStep) {
	Libs::InitLibKernel_1(&m_symbols);
	using Barrier      = void*;
	const auto init    = Find<int(KYTY_SYSV_ABI*)(Barrier*, const void*, uint32_t, const char*)>("5dgOEPsEGqw");
	const auto wait    = Find<int(KYTY_SYSV_ABI*)(Barrier*)>("t9vVyTglqHQ");
	const auto destroy = Find<int(KYTY_SYSV_ABI*)(Barrier*)>("HudB2Jv2MPY");
	ASSERT_FALSE(HasFailure());

	constexpr int THREADS = 6;
	constexpr int ROUNDS  = 2000;
	Barrier       barrier = nullptr;

	std::array<std::atomic<int>, ROUNDS> came {};
	std::atomic<int>                     told {0};
	std::atomic<int>                     early {0};
	std::atomic<int>                     wrong {0};
	ASSERT_EQ(init(&barrier, nullptr, THREADS, "test"), OK);
	std::vector<std::thread> threads;
	for (int i = 0; i < THREADS; i++) {
		threads.emplace_back([&] {
			for (int round = 0; round < ROUNDS; round++) {
				came[round]++;
				const int result = wait(&barrier);
				early += came[round] != THREADS ? 1 : 0;
				told += result == -1 ? 1 : 0;
				wrong += result != 0 && result != -1 ? 1 : 0;
			}
		});
	}
	for (auto& thread: threads) {
		thread.join();
	}
	EXPECT_EQ(early, 0);
	EXPECT_EQ(wrong, 0);
	EXPECT_EQ(told, ROUNDS);
	EXPECT_EQ(destroy(&barrier), OK);

	ASSERT_EQ(init(&barrier, nullptr, 2, "busy"), OK);
	std::atomic<bool> started {false};
	std::thread       waiter([&] {
		started = true;
		wait(&barrier);
	});
	while (!started) {
		std::this_thread::yield();
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(200)); // it is in its wait by then
	EXPECT_EQ(destroy(&barrier), Libs::LibKernel::KERNEL_ERROR_EBUSY);
	EXPECT_EQ(wait(&barrier), -1);
	waiter.join();
	EXPECT_EQ(destroy(&barrier), OK);

	for (int round = 0; round < 500; round++) {
		Barrier once = nullptr;
		ASSERT_EQ(init(&once, nullptr, 2, "once"), OK);
		std::atomic<int> destroyed {0};
		const auto       go = [&] {
			if (wait(&once) == -1) {
				destroyed += destroy(&once) == OK ? 1 : 0;
			}
		};
		std::thread other(go);
		go();
		other.join();
		ASSERT_EQ(destroyed, 1);
	}
}

// obSCEne's logs of a PS5 (12.40): some numbers are no module, and all three calls refuse them. Loads are counted. A number it did
// not ask for is accepted.
TEST_F(LibraryAnswers, ModuleNumbers) {
	Libs::InitSysmodule_1(&m_symbols);
	const auto load      = Find<int(KYTY_SYSV_ABI*)(uint16_t)>("g8cM39EUZ6o");
	const auto unload    = Find<int(KYTY_SYSV_ABI*)(uint16_t)>("eR2bZFAAU0Q");
	const auto is_loaded = Find<int(KYTY_SYSV_ABI*)(uint16_t)>("fMP5NHUOaMk");
	constexpr int UNKNOWN    = static_cast<int>(0x805a1000u);
	constexpr int NOT_LOADED = static_cast<int>(0x805a1001u);

	for (const uint16_t id: {0x0000, 0x0008, 0x000e, 0x0033, 0x0080, 0x0097, 0x011b, 0x7fff}) {
		EXPECT_EQ(load(id), UNKNOWN) << id;
		EXPECT_EQ(is_loaded(id), UNKNOWN) << id;
		EXPECT_EQ(unload(id), UNKNOWN) << id;
	}
	for (const uint16_t id: {0x001b, 0x00b4, 0x7ffe}) {
		EXPECT_EQ(is_loaded(id), NOT_LOADED) << id;
		EXPECT_EQ(load(id), OK) << id;
		EXPECT_EQ(load(id), OK) << id;
		EXPECT_EQ(unload(id), OK) << id;
		EXPECT_EQ(is_loaded(id), OK) << id;
		EXPECT_EQ(unload(id), OK) << id;
		EXPECT_EQ(is_loaded(id), NOT_LOADED) << id;
		EXPECT_EQ(unload(id), NOT_LOADED) << id;
	}
}

// obSCEne's log of a PS5 (12.40): the status fills its 136 bytes, and without an event the event record is left alone.
TEST_F(LibraryAnswers, SystemStatusAndNoEvent) {
	Libs::InitSystemService_1(&m_symbols);
	const auto get_status = Find<int(KYTY_SYSV_ABI*)(void*)>("rPo6tV8D9bM");
	const auto receive    = Find<int(KYTY_SYSV_ABI*)(void*)>("656LMQSrg6U");

	std::array<uint8_t, 160> status;
	status.fill(0xa1);
	EXPECT_EQ(get_status(status.data()), OK);
	for (size_t i = 0; i < status.size(); i++) {
		EXPECT_EQ(status[i], i < 136 ? 0 : 0xa1) << i;
	}

	std::vector<uint8_t> event(8200, 0xa1);
	EXPECT_EQ(receive(event.data()), static_cast<int>(0x80a10004u));
	EXPECT_EQ(event, std::vector<uint8_t>(8200, 0xa1));

	Libs::SystemService::NotifyEvent(0x10000001);
	EXPECT_EQ(receive(event.data()), OK);
	int32_t type = 0;
	std::memcpy(&type, event.data(), sizeof(type));
	EXPECT_EQ(type, 0x10000001);
	EXPECT_EQ(event[4], 0);
	EXPECT_EQ(event[8195], 0);
	EXPECT_EQ(event[8196], 0xa1);
}

// A title that does not ask for its events for a while: one of a kind waits, in the order in which they came, but every game intent.
TEST_F(LibraryAnswers, SystemEventsWaitOnceOfAKind) {
	namespace Events = Libs::SystemService;
	Libs::InitSystemService_1(&m_symbols);
	const auto get_status = Find<int(KYTY_SYSV_ABI*)(void*)>("rPo6tV8D9bM");
	const auto receive    = Find<int(KYTY_SYSV_ABI*)(void*)>("656LMQSrg6U");
	const auto waiting    = [&] {
		std::array<int32_t, 34> status {};
		EXPECT_EQ(get_status(status.data()), OK);
		return status[0];
	};
	const auto next = [&] {
		std::vector<uint8_t> event(8196);
		int32_t              type = 0;
		EXPECT_EQ(receive(event.data()), OK);
		std::memcpy(&type, event.data(), sizeof(type));
		return type;
	};
	for (int i = 0; i < 100; i++) {
		Events::NotifyEvent(Events::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
	}
	EXPECT_EQ(waiting(), 1);
	Events::NotifyEvent(Events::SYSTEM_SERVICE_EVENT_GAME_INTENT);
	Events::NotifyEvent(Events::SYSTEM_SERVICE_EVENT_ENTITLEMENT_UPDATE);
	Events::NotifyEvent(Events::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
	Events::NotifyEvent(Events::SYSTEM_SERVICE_EVENT_GAME_INTENT);
	EXPECT_EQ(waiting(), 4);
	EXPECT_EQ(next(), Events::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
	// Fetched: the next one of its kind is news again.
	Events::NotifyEvent(Events::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
	EXPECT_EQ(next(), Events::SYSTEM_SERVICE_EVENT_GAME_INTENT);
	EXPECT_EQ(next(), Events::SYSTEM_SERVICE_EVENT_ENTITLEMENT_UPDATE);
	EXPECT_EQ(next(), Events::SYSTEM_SERVICE_EVENT_GAME_INTENT);
	EXPECT_EQ(next(), Events::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
	EXPECT_EQ(waiting(), 0);
}

// obSCEne's log of a PS5 (12.40).
TEST_F(LibraryAnswers, OpenWithoutAPath) {
	Libs::InitLibKernel_1(&m_symbols);
	const auto open = Find<int(KYTY_SYSV_ABI*)(const char*, int, int)>("1G3lF1Gg1k8");

	EXPECT_EQ(open(nullptr, 0, 0), Libs::LibKernel::KERNEL_ERROR_EFAULT);
}

// obSCEne's log of a PS5 (12.40): a keyboard is opened once until it is closed, and only for a user there is.
TEST_F(LibraryAnswers, KeyboardIsOpenedOnce) {
	Libs::LibKeyboard::InitKeyboard_1(&m_symbols);
	const auto open  = Find<int(KYTY_SYSV_ABI*)(int, int32_t, int32_t, const void*)>("HJ+KnEHcaxI");
	const auto close = Find<int(KYTY_SYSV_ABI*)(int32_t)>("0LWei+c7RNc");
	const auto state = Find<int(KYTY_SYSV_ABI*)(int32_t, void*)>("6HpE68bzX6M");

	std::array<uint8_t, 256> data {};
	EXPECT_EQ(open(-1, 0, 0, nullptr), static_cast<int>(0x809b0001u));
	const int handle = open(Config::GetUserId(), 0, 0, nullptr);
	ASSERT_GT(handle, 0);
	EXPECT_EQ(open(Config::GetUserId(), 0, 0, nullptr), static_cast<int>(0x80da0004u));
	const int second = open(Config::GetUserId(), 0, 1, nullptr);
	EXPECT_GT(second, 0);
	EXPECT_NE(second, handle);
	EXPECT_EQ(state(handle, data.data()), OK);
	EXPECT_EQ(state(-1, data.data()), static_cast<int>(0x80da0003u));
	EXPECT_EQ(close(-1), static_cast<int>(0x80da0003u));
	EXPECT_EQ(close(handle), OK);
	EXPECT_EQ(close(handle), static_cast<int>(0x80da0003u));
	EXPECT_EQ(open(Config::GetUserId(), 0, 0, nullptr), handle);
	EXPECT_EQ(close(handle), OK);
	EXPECT_EQ(close(second), OK);
}

// obSCEne's log of a PS5 (12.40): policies 1 and 3 have bounds, any other is refused. The error number is FreeBSD's.
TEST_F(LibraryAnswers, PriorityBoundsOfAPolicy) {
	Libs::InitLibKernel_1(&m_symbols);
	const auto highest = Find<int(KYTY_SYSV_ABI*)(int)>("CBNtXOoef-E");
	const auto lowest  = Find<int(KYTY_SYSV_ABI*)(int)>("m0iS6jNsXds");

	for (const int policy: {1, 3}) {
		EXPECT_EQ(highest(policy), 767) << policy;
		EXPECT_EQ(lowest(policy), 256) << policy;
	}
	for (const int policy: {0, 2, 4, 99, -1}) {
		*Libs::Posix::GetErrorAddr() = 0;
		EXPECT_EQ(highest(policy), -1) << policy;
		EXPECT_EQ(*Libs::Posix::GetErrorAddr(), Libs::Posix::POSIX_EINVAL) << policy;
		EXPECT_EQ(lowest(policy), -1) << policy;
	}
}

} // namespace

int main(int argc, char** argv) {
	Common::InitializeThreads();
	Common::Subsystems subsystems;
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();
	subsystems.Initialize<Libs::Controller::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::FileSystem::Lifecycle>();
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
