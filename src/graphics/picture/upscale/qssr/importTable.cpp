#include "graphics/picture/upscale/qssr/importTable.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <mutex>

#include "common/abi.h"
#include "kernel/memory.h"
#include "libs/agcWords.h"
#include "libs/errno.h"

namespace Picture::Upscale::Qssr {
namespace {

constexpr size_t kMostNotes = 16; // of each kind: a library gone astray must not fill the memory

struct Answers {
	std::mutex                   mutex; // for a few words, never while something is logged or the kernel is asked
	const Loader::PrivateModule* module = nullptr;
	ImportNotes                  notes;
	struct {
		uint64_t address = 0, bytes = 0;
		enum { None, Lent, Mapped, GivenBack } state = None;
	} block;
};
Answers& The() {
	static Answers* const a = new Answers; // (never destroyed: the library may be called until the process has gone)
	return *a;
}

void NoteTrouble(std::string what) {
	Answers&        a = The();
	std::lock_guard lock(a.mutex);
	if (a.notes.trouble.size() < kMostNotes && std::find(a.notes.trouble.begin(), a.notes.trouble.end(), what) == a.notes.trouble.end()) {
		a.notes.trouble.push_back(std::move(what));
	}
}
std::string Hex(uint64_t value) {
	char text[24];
	std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
	return text;
}

// ---- The kernel ----
// The title's direct memory is none of the library's business: a mapping gets the block that Kyty has lent it, or nothing.
int KYTY_SYSV_ABI MapDirectMemory(void** address, size_t length, int /*rights*/, int /*flags*/, int64_t /*start*/, size_t /*alignment*/) {
	{
		Answers&        a = The();
		std::lock_guard lock(a.mutex);
		if (address != nullptr && a.block.state == a.block.Lent && length == a.block.bytes) {
			a.block.state = a.block.Mapped;
			*address      = reinterpret_cast<void*>(a.block.address);
			return 0;
		}
	}
	NoteTrouble("it wanted to map " + std::to_string(length) + " bytes of direct memory");
	return Libs::LibKernel::KERNEL_ERROR_ENOMEM;
}
int KYTY_SYSV_ABI Unmap(uint64_t address, size_t length) {
	{
		Answers&        a = The();
		std::lock_guard lock(a.mutex);
		if (a.block.state == a.block.Mapped && address == a.block.address && length == a.block.bytes) {
			a.block.state = a.block.GivenBack;
			return 0;
		}
	}
	NoteTrouble("it wanted to unmap " + std::to_string(length) + " bytes");
	return Libs::LibKernel::KERNEL_ERROR_EINVAL;
}

// Its set-up takes the rights to write from ranges of its own data. Nothing else may be changed: not its code, not memory of the title.
int KYTY_SYSV_ABI Protect(const void* address, size_t length, int rights) {
	constexpr int kData = 0x33; // the processor and the GPU, each reading and writing; without the right to run
	Answers&      a     = The();
	const auto    from  = reinterpret_cast<uint64_t>(address);
	uint64_t      base  = 0;
	{
		std::lock_guard lock(a.mutex);
		if (a.module != nullptr && (rights & ~kData) == 0 && a.module->OwnsWritable(from, length)) base = a.module->Base();
	}
	if (base == 0) {
		NoteTrouble("it wanted other rights for memory that is not its own data (" + std::to_string(length) + " bytes, rights " + Hex(static_cast<uint32_t>(rights)) + ")");
		return Libs::LibKernel::KERNEL_ERROR_EACCES;
	}
	const int code = Libs::LibKernel::Memory::TryMprotect(address, length, rights);
	if (code != 0) {
		NoteTrouble("the rights of its data could not be changed (" + Hex(static_cast<uint32_t>(code)) + ")");
		return code;
	}
	std::lock_guard lock(a.mutex);
	if (a.notes.protections.size() < kMostNotes) a.notes.protections.push_back({from - base, length, rights});
	return 0;
}

// ---- The graphics library ----
// The version is the title's: on the usual path there is one for the process, and the functions that the library calls next are given their version by it. With
// KYTY_AGC_WORDS=1 there are two places for a version, and the library gets one, if the title has not taken both. It keeps it: a title that wants its second
// version only after that is the one that goes without. So whoever loads the library beside a title has to wait until the title has begun to draw.
int KYTY_SYSV_ABI AgcInit(uint32_t* /*state*/, uint32_t version) {
	if (!Libs::Graphics::AgcWords::On()) return 0;
	const int code = Libs::Graphics::AgcWords::Gen5::AgcInitBesideTitle(version);
	if (code != 0) NoteTrouble("the game uses the graphics library in two versions already, or there is no memory for a second one (" + Hex(static_cast<uint32_t>(code)) + ")");
	return code;
}
// sceVideoOutSetBufferAttribute2: fills a structure of the caller's. No place that calls it is reached.
void KYTY_SYSV_ABI VideoOutAttribute() {
	NoteTrouble("it called a function of VideoOut");
}

// ---- Its messages ----
// They stay in memory, for a debugger: they are the library's own text, which is not for a log that may be passed on. Its answers are numbers, and those are
// logged.
struct Messages {
	static constexpr size_t                       kKept = 32;
	std::array<std::array<char, 256>, kKept>      text {};
	std::atomic<uint32_t>                         next {0};
	[[nodiscard]] std::array<char, 256>& Next() { return text[next.fetch_add(1, std::memory_order_relaxed) % kKept]; }
};
Messages& Kept() {
	[[gnu::used]] static Messages messages; // (nothing in the program reads it)
	return messages;
}
int KYTY_SYSV_ABI Print(const char* format, ...) {
	if (format == nullptr) return -1;
	auto&   line = Kept().Next();
	va_list args;
	va_start(args, format);
	const int length = std::vsnprintf(line.data(), line.size(), format, args);
	va_end(args);
	return length;
}
int KYTY_SYSV_ABI PutLine(const char* text) {
	if (text == nullptr) return -1;
	auto& line = Kept().Next();
	std::snprintf(line.data(), line.size(), "%s", text);
	return 1;
}

// ---- Functions of the C library that Kyty has nowhere else ----
// The two tests look at the bits, so no compiler setting about numbers can take them away.
int KYTY_SYSV_ABI IsFinite(float x) {
	return (std::bit_cast<uint32_t>(x) & 0x7f800000u) != 0x7f800000u ? 1 : 0;
}
int KYTY_SYSV_ABI IsInfinite(float x) {
	return (std::bit_cast<uint32_t>(x) & 0x7fffffffu) == 0x7f800000u ? 1 : 0;
}
float KYTY_SYSV_ABI Exp2(float x) {
	return std::exp2(x);
}
// The value of the greatest, not where it is; 0 when there is none.
uint32_t KYTY_SYSV_ABI MaxOfWords(const uint32_t* first, const uint32_t* last) {
	uint32_t most = 0;
	for (; first != last; first++) most = std::max(most, *first);
	return most;
}
// Where the value is first; `last` when it is not there.
const uint64_t* KYTY_SYSV_ABI FindEightBytes(const uint64_t* first, const uint64_t* last, uint64_t value) {
	return std::find(first, last, value);
}
// snprintf_s of C11's Annex K: as snprintf, but wrong arguments are an answer and not undefined.
int KYTY_SYSV_ABI PrintBounded(char* to, size_t room, const char* format, ...) {
	constexpr size_t kMostRoom = SIZE_MAX >> 1u;
	if (to == nullptr || room == 0 || room > kMostRoom) return -1;
	to[0] = '\0';
	if (format == nullptr) return -1;
	va_list args;
	va_start(args, format);
	const int length = std::vsnprintf(to, room, format, args);
	va_end(args);
	return length;
}
// operator delete(void*, size_t). The library imports nothing that gives memory, so what it might hand over here comes from no heap that Kyty knows.
void KYTY_SYSV_ABI Delete(void* what, size_t /*size*/) {
	if (what != nullptr) NoteTrouble("it wanted to give back memory that it did not get from Kyty");
}

uint64_t KYTY_SYSV_ABI NobodyHasIt() {
	NoteTrouble("it called a function that Kyty lacks");
	return 0;
}

} // namespace

bool AnswerFor(const Loader::PrivateModule& module) {
	Answers&        a = The();
	std::lock_guard lock(a.mutex);
	if (a.module != nullptr) return false;
	a.module = &module;
	a.notes  = {};
	return true;
}
void AnswerNobody() {
	Answers&        a = The();
	std::lock_guard lock(a.mutex);
	a.module = nullptr;
}
ImportNotes TakeNotes() {
	Answers&        a = The();
	std::lock_guard lock(a.mutex);
	return std::exchange(a.notes, {});
}

void LendBlock(uint64_t address, uint64_t bytes) {
	Answers&        a = The();
	std::lock_guard lock(a.mutex);
	a.block = {address, bytes, a.block.Lent};
}
bool TakeBlockBack() {
	Answers&        a = The();
	std::lock_guard lock(a.mutex);
	return std::exchange(a.block, {}).state == a.block.GivenBack;
}

uint64_t OwnAnswer(std::string_view code) {
	const auto of = [](auto* function) { return reinterpret_cast<uint64_t>(function); };
	const struct {
		std::string_view code;
		uint64_t         address;
	} table[] = {
	    {"L-Q3LEjIbgA", of(&MapDirectMemory)},   // sceKernelMapDirectMemory
	    {"cQke9UuBQOk", of(&Unmap)},             // sceKernelMunmap
	    {"vSMAm3cxYTY", of(&Protect)},           // sceKernelMprotect
	    {"23LRUSvYu1M", of(&AgcInit)},           // sceAgcInit
	    {"PjS5uASwcV8", of(&VideoOutAttribute)}, // sceVideoOutSetBufferAttribute2
	    {"hcuQgD53UxM", of(&Print)},             // printf
	    {"YQ0navp+YIc", of(&PutLine)},           // puts
	    {"Q8pvJimUWis", of(&IsFinite)},          // __isfinitef
	    {"rDMyAf1Jhug", of(&IsInfinite)},        // __isinff
	    {"wuAQt-j+p4o", of(&Exp2)},              // exp2f
	    {"fxmF53LHALE", of(&MaxOfWords)},        // __std_max_4u
	    {"3sssb+7Wn9M", of(&FindEightBytes)},    // __std_find_trivial_8
	    {"3BytPOQgVKc", of(&PrintBounded)},      // snprintf_s
	    {"lYDzBVE5mZs", of(&Delete)},            // operator delete(void*, size_t)
	};
	const auto* const it = std::find_if(std::begin(table), std::end(table), [code](const auto& row) { return row.code == code; });
	return it != std::end(table) ? it->address : 0;
}
uint64_t StandIn() {
	return reinterpret_cast<uint64_t>(&NobodyHasIt);
}

} // namespace Picture::Upscale::Qssr
