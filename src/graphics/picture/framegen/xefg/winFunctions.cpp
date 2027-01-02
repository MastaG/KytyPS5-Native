#include "graphics/picture/framegen/xefg/winFunctions.h"

#include "graphics/picture/framegen/xefg/winLibrary.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <ctime>
#include <strings.h>
#include <unistd.h>

namespace Picture::FrameGen::Xefg {
namespace {

#define KYTY_WIN __attribute__((ms_abi))

using Call = KYTY_WIN void (*)();

KYTY_WIN uint64_t Zero() {
	return 0;
}
KYTY_WIN uint64_t One() {
	return 1;
}
KYTY_WIN uint64_t Handle() {
	return 0x1000;
}
KYTY_WIN uint32_t NotFound() {
	return 2;
}
KYTY_WIN uint32_t LastError() {
	return 126;
}
KYTY_WIN int32_t BadGuid() {
	return static_cast<int32_t>(0x800401f3u);
}

KYTY_WIN void* Allocate(size_t bytes) {
	return std::malloc(bytes != 0 ? bytes : 1);
}
KYTY_WIN void* AllocateZeroed(size_t count, size_t bytes) {
	return std::calloc(count != 0 ? count : 1, bytes != 0 ? bytes : 1);
}
KYTY_WIN void Free(void* p) {
	std::free(p);
}
KYTY_WIN void* HeapAllocate(void*, uint32_t flags, size_t bytes) {
	return (flags & 8u) != 0 ? std::calloc(1, bytes != 0 ? bytes : 1) : std::malloc(bytes != 0 ? bytes : 1);
}
KYTY_WIN int32_t HeapRelease(void*, uint32_t, void* p) {
	std::free(p);
	return 1;
}

KYTY_WIN void* MemoryCopy(void* to, const void* from, size_t n) {
	return std::memcpy(to, from, n);
}
KYTY_WIN void* MemoryMove(void* to, const void* from, size_t n) {
	return std::memmove(to, from, n);
}
KYTY_WIN void* MemorySet(void* to, int32_t v, size_t n) {
	return std::memset(to, v, n);
}
KYTY_WIN int32_t MemoryCompare(const void* a, const void* b, size_t n) {
	return std::memcmp(a, b, n);
}
KYTY_WIN const void* MemoryFind(const void* p, int32_t v, size_t n) {
	return std::memchr(p, v, n);
}
KYTY_WIN int32_t CompareNoCase(const char* a, const char* b) {
	return ::strcasecmp(a, b);
}
KYTY_WIN int32_t CopyText(char* to, size_t room, const char* from) {
	const size_t n = std::strlen(from) + 1;
	if (to == nullptr || n > room) return 34;
	std::memcpy(to, from, n);
	return 0;
}
KYTY_WIN int32_t AddText(char* to, size_t room, const char* from) {
	const size_t had = ::strnlen(to, room);
	return had == room ? 22 : CopyText(to + had, room - had, from);
}
KYTY_WIN int32_t ToInteger(const char* text) {
	return std::atoi(text);
}
KYTY_WIN int32_t ToLong(const char* text, char** end, int32_t base) {
	return static_cast<int32_t>(std::strtol(text, end, base));
}

KYTY_WIN double SquareRoot(double v) {
	return std::sqrt(v);
}
KYTY_WIN float RoundUp(float v) {
	return std::ceil(v);
}
KYTY_WIN float Power(float a, float b) {
	return std::pow(a, b);
}

int16_t KindOf(double v) {
	switch (std::fpclassify(v)) {
		case FP_NAN: return 2;
		case FP_INFINITE: return 1;
		case FP_ZERO: return 0;
		case FP_SUBNORMAL: return -2;
		default: return -1;
	}
}
KYTY_WIN int16_t KindOfDouble(double v) {
	return KindOf(v);
}
KYTY_WIN int16_t KindOfFloat(float v) {
	return std::fpclassify(v) == FP_SUBNORMAL ? static_cast<int16_t>(-2) : KindOf(v);
}
KYTY_WIN int32_t SignOf(double v) {
	return std::signbit(v) ? 0x8000 : 0;
}

KYTY_WIN void RunAll(const Call* from, const Call* to) {
	for (; from != to; from++) {
		if (*from != nullptr) (*from)();
	}
}
KYTY_WIN int32_t RunAllChecked(const Call* from, const Call* to) {
	for (; from != to; from++) {
		if (*from == nullptr) continue;
		if (const int32_t said = reinterpret_cast<KYTY_WIN int32_t (*)()>(*from)(); said != 0) return said;
	}
	return 0;
}
KYTY_WIN int32_t NoVariable(void** out, size_t* bytes, const char*) {
	if (out != nullptr) *out = nullptr;
	if (bytes != nullptr) *bytes = 0;
	return 0;
}
KYTY_WIN int32_t NoWideVariable(size_t* needs, wchar_t*, size_t, const void*) {
	if (needs != nullptr) *needs = 0;
	return 0;
}
KYTY_WIN int32_t NoKey(uint64_t, const char*, uint32_t, uint32_t, void** out) {
	if (out != nullptr) *out = nullptr;
	return 2;
}

uint64_t Nanoseconds(clockid_t clock) {
	timespec t {};
	::clock_gettime(clock, &t);
	return static_cast<uint64_t>(t.tv_sec) * 1'000'000'000u + static_cast<uint64_t>(t.tv_nsec);
}
KYTY_WIN int32_t Counter(int64_t* out) {
	*out = static_cast<int64_t>(Nanoseconds(CLOCK_MONOTONIC) / 100);
	return 1;
}
KYTY_WIN int64_t CounterNow() {
	return static_cast<int64_t>(Nanoseconds(CLOCK_MONOTONIC) / 100);
}
KYTY_WIN int64_t CounterRate() {
	return 10'000'000;
}
KYTY_WIN void FileTime(uint64_t* out) {
	*out = Nanoseconds(CLOCK_REALTIME) / 100 + 116'444'736'000'000'000u;
}
KYTY_WIN int32_t OnceBegin(uint64_t* once, uint32_t, int32_t* pending, void** context) {
	*pending = *once == 0 ? 1 : 0;
	if (context != nullptr) *context = nullptr;
	return 1;
}
KYTY_WIN int32_t OnceDone(uint64_t* once, uint32_t, void*) {
	*once = 2;
	return 1;
}
KYTY_WIN int32_t Print(uint64_t, char* to, size_t room, const char* format, const void*, const void*) {
	const size_t n = std::strlen(format);
	if (to == nullptr || room == 0) return static_cast<int32_t>(n);
	const size_t fits = std::min(n, room - 1);
	std::memcpy(to, format, fits);
	to[fits] = 0;
	return static_cast<int32_t>(n);
}
KYTY_WIN int32_t NoPath(const char*, char* drive, size_t, char* folder, size_t, char* file, size_t, char* ending, size_t) {
	for (char* part: {drive, folder, file, ending}) {
		if (part != nullptr) *part = 0;
	}
	return 0;
}
KYTY_WIN int32_t ModuleOf(uint32_t, const void*, void** out) {
	*out = reinterpret_cast<void*>(0x1000);
	return 1;
}
template <class Letter>
KYTY_WIN uint32_t ModuleName(void*, Letter* out, uint32_t room) {
	constexpr std::string_view kName = "C:\\libxess_fg.dll";
	if (out == nullptr || room <= kName.size()) return 0;
	for (size_t i = 0; i < kName.size(); i++) out[i] = static_cast<Letter>(kName[i]);
	out[kName.size()] = 0;
	return static_cast<uint32_t>(kName.size());
}
KYTY_WIN int32_t CopyError(const uint64_t* from, uint64_t* to) {
	to[0] = from[0];
	to[1] = 0;
	return 0;
}
KYTY_WIN void SystemInfo(uint32_t* out) {
	std::memset(out, 0, 48);
	out[0] = 9;
	out[1] = 4096;
	out[8] = 1;
	out[10] = 65536;
}

KYTY_WIN void Throw(void* const* object, const void*) {
	const auto* text = object != nullptr ? static_cast<const char*>(object[1]) : nullptr;
	LeaveWinLibrary(text != nullptr ? text : "to throw");
}
KYTY_WIN void ErrorNone(uint64_t* e) {
	e[0] = e[1] = 0;
}
KYTY_WIN void ErrorCopy(uint64_t* to, const uint64_t* from) {
	to[0] = from[0];
	to[1] = from[1];
}
KYTY_WIN uint8_t ErrorIs(const uint64_t* e) {
	return e[0] != 0 ? 1 : 0;
}

struct Chore {
	void* work;
	KYTY_WIN void (*run)(void*);
	void* data;
};
KYTY_WIN int32_t RunChore(Chore* chore) {
	chore->run(chore->data);
	return 0;
}

KYTY_WIN uint64_t* EmptyContext(uint64_t* context) {
	*context = 0;
	return context;
}
struct Callable {
	void* const* methods;
};
struct Function {
	uint64_t  room[7];
	Callable* made;
};
KYTY_WIN void CallInContext(const void*, Function* function, uint8_t) {
	Callable* const made = function->made;
	if (made == nullptr) return;
	reinterpret_cast<KYTY_WIN void (*)(Callable*)>(made->methods[2])(made);
	reinterpret_cast<KYTY_WIN void (*)(Callable*, uint8_t)>(made->methods[4])(made, static_cast<void*>(made) != static_cast<void*>(function) ? 1 : 0);
	function->made = nullptr;
}

struct ObjectLocator {
	uint32_t kind, offset, constructor_offset, type, hierarchy, self;
};
struct ClassHierarchy {
	uint32_t kind, attributes, count, bases;
};
struct BaseClass {
	uint32_t type, contained;
	int32_t  member, table, in_table;
	uint32_t attributes;
};
KYTY_WIN void* DynamicCast(uint8_t* object, int32_t, const char*, const char* target, int32_t) {
	if (object == nullptr) return nullptr;
	const auto* locator   = reinterpret_cast<const ObjectLocator* const*>(*reinterpret_cast<const void* const*>(object))[-1];
	const auto* image     = reinterpret_cast<const uint8_t*>(locator) - locator->self;
	auto*       whole     = object - locator->offset;
	const auto* hierarchy = reinterpret_cast<const ClassHierarchy*>(image + locator->hierarchy);
	const auto* bases     = reinterpret_cast<const uint32_t*>(image + hierarchy->bases);
	for (uint32_t i = 0; i < hierarchy->count; i++) {
		const auto* base = reinterpret_cast<const BaseClass*>(image + bases[i]);
		const auto* type = reinterpret_cast<const char*>(image + base->type);
		if (type != target && std::strcmp(type + 16, target + 16) != 0) continue;
		if (base->table < 0) return whole + base->member;
		const uint8_t* table = *reinterpret_cast<const uint8_t* const*>(whole + base->table);
		int32_t        moved = 0;
		std::memcpy(&moved, table + base->in_table, sizeof(moved));
		return whole + base->table + moved + base->member;
	}
	return nullptr;
}

struct Entry {
	std::string_view name;
	const void*      address;
};
#define KYTY_AS(function) reinterpret_cast<const void*>(&function)

const Entry kFunctions[] = {
    {"malloc", KYTY_AS(Allocate)},
    {"calloc", KYTY_AS(AllocateZeroed)},
    {"free", KYTY_AS(Free)},
    {"HeapAlloc", KYTY_AS(HeapAllocate)},
    {"HeapFree", KYTY_AS(HeapRelease)},
    {"GetProcessHeap", KYTY_AS(Handle)},
    {"LocalFree", KYTY_AS(Zero)},
    {"_callnewh", KYTY_AS(Zero)},

    {"memcpy", KYTY_AS(MemoryCopy)},
    {"memmove", KYTY_AS(MemoryMove)},
    {"memset", KYTY_AS(MemorySet)},
    {"memcmp", KYTY_AS(MemoryCompare)},
    {"memchr", KYTY_AS(MemoryFind)},
    {"_stricmp", KYTY_AS(CompareNoCase)},
    {"strcpy_s", KYTY_AS(CopyText)},
    {"strcat_s", KYTY_AS(AddText)},
    {"atoi", KYTY_AS(ToInteger)},
    {"strtol", KYTY_AS(ToLong)},

    {"sqrt", KYTY_AS(SquareRoot)},
    {"ceilf", KYTY_AS(RoundUp)},
    {"powf", KYTY_AS(Power)},
    {"_dclass", KYTY_AS(KindOfDouble)},
    {"_ldclass", KYTY_AS(KindOfDouble)},
    {"_fdclass", KYTY_AS(KindOfFloat)},
    {"_dsign", KYTY_AS(SignOf)},

    {"_initterm", KYTY_AS(RunAll)},
    {"_initterm_e", KYTY_AS(RunAllChecked)},
    {"_configure_narrow_argv", KYTY_AS(Zero)},
    {"_initialize_narrow_environment", KYTY_AS(Zero)},
    {"_initialize_onexit_table", KYTY_AS(Zero)},
    {"_register_onexit_function", KYTY_AS(Zero)},
    {"_execute_onexit_table", KYTY_AS(Zero)},
    {"_crt_atexit", KYTY_AS(Zero)},
    {"_crt_at_quick_exit", KYTY_AS(Zero)},
    {"_cexit", KYTY_AS(Zero)},
    {"__stdio_common_vsprintf", KYTY_AS(Print)},
    {"__stdio_common_vsprintf_s", KYTY_AS(Print)},
    {"_splitpath_s", KYTY_AS(NoPath)},
    {"_dupenv_s", KYTY_AS(NoVariable)},
    {"_wgetenv_s", KYTY_AS(NoWideVariable)},
    {"__std_type_info_destroy_list", KYTY_AS(Zero)},
    {"_CxxThrowException", KYTY_AS(Throw)},
    {"__RTDynamicCast", KYTY_AS(DynamicCast)},
    {"?__ExceptionPtrCreate@@YAXPEAX@Z", KYTY_AS(ErrorNone)},
    {"?__ExceptionPtrDestroy@@YAXPEAX@Z", KYTY_AS(Zero)},
    {"?__ExceptionPtrCopy@@YAXPEAXPEBX@Z", KYTY_AS(ErrorCopy)},
    {"?__ExceptionPtrAssign@@YAXPEAXPEBX@Z", KYTY_AS(ErrorCopy)},
    {"?__ExceptionPtrToBool@@YA_NPEBX@Z", KYTY_AS(ErrorIs)},
    {"?__ExceptionPtrCurrentException@@YAXPEAX@Z", KYTY_AS(ErrorNone)},
    {"?_Schedule_chore@details@Concurrency@@YAHPEAU_Threadpool_chore@12@@Z", KYTY_AS(RunChore)},
    {"?_Release_chore@details@Concurrency@@YAXPEAU_Threadpool_chore@12@@Z", KYTY_AS(Zero)},
    {"??0task_continuation_context@Concurrency@@AEAA@XZ", KYTY_AS(EmptyContext)},
    {"?_Reset@_ContextCallback@details@Concurrency@@AEAAXXZ", KYTY_AS(EmptyContext)},
    {"?_Capture@_ContextCallback@details@Concurrency@@AEAAXXZ", KYTY_AS(EmptyContext)},
    {"?_CallInContext@_ContextCallback@details@Concurrency@@QEBAXV?$function@$$A6AXXZ@std@@_N@Z", KYTY_AS(CallInContext)},
    {"?_LogScheduleTask@_TaskEventLogger@details@Concurrency@@QEAAX_N@Z", KYTY_AS(Zero)},
    {"?_LogTaskCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ", KYTY_AS(Zero)},
    {"?_LogTaskExecutionCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ", KYTY_AS(Zero)},
    {"?_LogWorkItemStarted@_TaskEventLogger@details@Concurrency@@QEAAXXZ", KYTY_AS(Zero)},
    {"?_LogWorkItemCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ", KYTY_AS(Zero)},
    {"?GetCurrentThreadId@platform@details@Concurrency@@YAJXZ", KYTY_AS(One)},
    {"_Cnd_register_at_thread_exit", KYTY_AS(Zero)},
    {"_Cnd_unregister_at_thread_exit", KYTY_AS(Zero)},
    {"__std_exception_copy", KYTY_AS(CopyError)},
    {"__std_exception_destroy", KYTY_AS(Zero)},

    {"GetCurrentThreadId", KYTY_AS(One)},
    {"GetCurrentProcessId", KYTY_AS(One)},
    {"GetCurrentProcess", KYTY_AS(Handle)},
    {"QueryPerformanceCounter", KYTY_AS(Counter)},
    {"_Query_perf_counter", KYTY_AS(CounterNow)},
    {"_Query_perf_frequency", KYTY_AS(CounterRate)},
    {"_Xtime_get_ticks", KYTY_AS(CounterNow)},
    {"GetSystemTimeAsFileTime", KYTY_AS(FileTime)},
    {"GetSystemInfo", KYTY_AS(SystemInfo)},
    {"InitializeSListHead", KYTY_AS(Zero)},
    {"IsProcessorFeaturePresent", KYTY_AS(Zero)},
    {"IsDebuggerPresent", KYTY_AS(Zero)},
    {"DisableThreadLibraryCalls", KYTY_AS(One)},
    {"GetLastError", KYTY_AS(LastError)},
    {"OutputDebugStringA", KYTY_AS(Zero)},
    {"OutputDebugStringW", KYTY_AS(Zero)},

    {"GetModuleHandleA", KYTY_AS(Zero)},
    {"GetModuleHandleW", KYTY_AS(Handle)},
    {"GetModuleHandleExA", KYTY_AS(ModuleOf)},
    {"GetModuleHandleExW", KYTY_AS(ModuleOf)},
    {"GetModuleFileNameA", KYTY_AS(ModuleName<char>)},
    {"GetModuleFileNameW", KYTY_AS(ModuleName<char16_t>)},
    {"LoadLibraryA", KYTY_AS(Zero)},
    {"LoadLibraryW", KYTY_AS(Zero)},
    {"LoadLibraryExA", KYTY_AS(Zero)},
    {"LoadLibraryExW", KYTY_AS(Zero)},
    {"FreeLibrary", KYTY_AS(One)},
    {"GetProcAddress", KYTY_AS(Zero)},

    {"RegOpenKeyExA", KYTY_AS(NoKey)},
    {"RegGetValueA", KYTY_AS(NotFound)},
    {"RegCloseKey", KYTY_AS(Zero)},
    {"EventRegister", KYTY_AS(Zero)},
    {"EventUnregister", KYTY_AS(Zero)},
    {"EventSetInformation", KYTY_AS(Zero)},
    {"EventWriteTransfer", KYTY_AS(Zero)},
    {"EventActivityIdControl", KYTY_AS(NotFound)},
    {"IIDFromString", KYTY_AS(BadGuid)},

    {"_Mtx_init_in_situ", KYTY_AS(Zero)},
    {"_Mtx_destroy_in_situ", KYTY_AS(Zero)},
    {"_Mtx_lock", KYTY_AS(Zero)},
    {"_Mtx_trylock", KYTY_AS(Zero)},
    {"_Mtx_unlock", KYTY_AS(Zero)},
    {"_Mtx_current_owns", KYTY_AS(One)},
    {"_Cnd_init_in_situ", KYTY_AS(Zero)},
    {"_Cnd_destroy_in_situ", KYTY_AS(Zero)},
    {"_Cnd_broadcast", KYTY_AS(Zero)},
    {"_Cnd_signal", KYTY_AS(Zero)},
    {"AcquireSRWLockExclusive", KYTY_AS(Zero)},
    {"AcquireSRWLockShared", KYTY_AS(Zero)},
    {"ReleaseSRWLockExclusive", KYTY_AS(Zero)},
    {"ReleaseSRWLockShared", KYTY_AS(Zero)},
    {"TryAcquireSRWLockExclusive", KYTY_AS(One)},
    {"TryAcquireSRWLockShared", KYTY_AS(One)},
    {"InitializeCriticalSectionAndSpinCount", KYTY_AS(One)},
    {"EnterCriticalSection", KYTY_AS(Zero)},
    {"LeaveCriticalSection", KYTY_AS(Zero)},
    {"DeleteCriticalSection", KYTY_AS(Zero)},
    {"InitOnceBeginInitialize", KYTY_AS(OnceBegin)},
    {"InitOnceComplete", KYTY_AS(OnceDone)},
    {"CreateEventA", KYTY_AS(Handle)},
    {"CreateEventW", KYTY_AS(Handle)},
    {"SetEvent", KYTY_AS(One)},
    {"ResetEvent", KYTY_AS(One)},
    {"CloseHandle", KYTY_AS(One)},
    {"WaitForSingleObject", KYTY_AS(Zero)},
    {"WaitForSingleObjectEx", KYTY_AS(Zero)},
};

#undef KYTY_AS

} // namespace

const void* FindWinFunction(std::string_view name) {
	for (const auto& f: kFunctions) {
		if (f.name == name) return f.address;
	}
	return FindWinStream(name);
}

} // namespace Picture::FrameGen::Xefg
