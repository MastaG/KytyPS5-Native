#include "graphics/picture/framegen/xefg/winLibrary.h"

#include "graphics/picture/framegen/xefg/winFunctions.h"

#include <algorithm>
#include <array>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace Picture::FrameGen::Xefg {
namespace {

#define KYTY_WIN __attribute__((ms_abi))

struct DataDirectory {
	uint32_t at, size;
};
struct Section {
	char     name[8];
	uint32_t size, at, file_size, file_at, unused[3], flags;
};
struct ImportEntry {
	uint32_t names, stamp, chain, library, slots;
};
struct TlsEntry {
	uint64_t begin, end, index, callbacks;
	uint32_t zeros, flags;
};

constexpr size_t kPage      = 4096;
constexpr size_t kTrapBytes = 32;

struct Inside {
	jmp_buf      back;
	const char*  what = nullptr;
};
constexpr int kSetGs = 0x1001, kGetGs = 0x1004;

Inside*& Current() {
	static thread_local Inside* inside = nullptr;
	return inside;
}

size_t PageUp(size_t n) {
	return (n + kPage - 1) & ~(kPage - 1);
}

KYTY_WIN void Trap(const char* name) {
	LeaveWinLibrary(name);
}

template <class T>
T Read(std::span<const uint8_t> file, size_t at) {
	T v {};
	if (at <= file.size() && sizeof(T) <= file.size() - at) std::memcpy(&v, file.data() + at, sizeof(T));
	return v;
}

struct Headers {
	size_t                     start = 0;
	uint16_t                   sections = 0;
	size_t                     table = 0;
	std::array<DataDirectory, 16> directories {};
};

Headers HeadersOf(std::span<const uint8_t> file) {
	Headers h;
	h.start    = Read<uint32_t>(file, 0x3c);
	h.sections = Read<uint16_t>(file, h.start + 6);
	h.table    = h.start + 24 + Read<uint16_t>(file, h.start + 20);
	for (size_t i = 0; i < h.directories.size(); i++) h.directories[i] = Read<DataDirectory>(file, h.start + 24 + 112 + i * 8);
	return h;
}

} // namespace

void LeaveWinLibrary(const char* what) {
	if (Current() == nullptr) std::abort();
	Current()->what = what;
	std::longjmp(Current()->back, 1);
}

WinLibrary::~WinLibrary() {
	if (traps_ != nullptr) ::munmap(traps_, traps_size_);
	if (base_ != nullptr) ::munmap(base_, size_);
}

bool WinLibrary::Map(std::span<const uint8_t> file, std::string* why) {
	const auto h = HeadersOf(file);
	if (Read<uint16_t>(file, 0) != 0x5a4d || Read<uint32_t>(file, h.start) != 0x4550 || Read<uint16_t>(file, h.start + 24) != 0x20b) {
		*why = "not a 64-bit Windows library";
		return false;
	}
	size_     = PageUp(Read<uint32_t>(file, h.start + 24 + 56));
	void* got = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (got == MAP_FAILED) {
		*why = "no memory for the library";
		return false;
	}
	base_ = static_cast<uint8_t*>(got);
	std::memcpy(base_, file.data(), std::min<size_t>({Read<uint32_t>(file, h.start + 24 + 60), file.size(), size_}));
	for (size_t i = 0; i < h.sections; i++) {
		const auto   s = Read<Section>(file, h.table + i * sizeof(Section));
		const size_t n = std::min(s.size, s.file_size);
		if (n == 0) continue;
		if (size_t {s.at} + n > size_ || size_t {s.file_at} + n > file.size()) {
			*why = "a section lies outside of the file";
			return false;
		}
		std::memcpy(base_ + s.at, file.data() + s.file_at, n);
	}
	return true;
}

bool WinLibrary::Relocate() {
	const std::span<const uint8_t> image {base_, size_};
	const auto     h     = HeadersOf(image);
	const uint64_t moved = Base() - Read<uint64_t>(image, h.start + 24 + 24);
	const auto     where = h.directories[5];
	for (size_t at = where.at, end = size_t {where.at} + where.size; at + 8 <= end;) {
		const auto page = Read<uint32_t>(image, at), bytes = Read<uint32_t>(image, at + 4);
		if (bytes < 8 || at + bytes > end) return false;
		for (size_t i = at + 8; i + 2 <= at + bytes; i += 2) {
			const auto entry = Read<uint16_t>(image, i);
			if ((entry >> 12) == 0) continue;
			const size_t target = size_t {page} + (entry & 0xfffu);
			if ((entry >> 12) != 10 || target + 8 > size_) return false;
			uint64_t v = 0;
			std::memcpy(&v, base_ + target, 8);
			v += moved;
			std::memcpy(base_ + target, &v, 8);
		}
		at += bytes;
	}
	return true;
}

bool WinLibrary::Import(std::span<const WinFunction> given) {
	const auto h = HeadersOf({base_, size_});
	struct Slot {
		uint64_t*   slot;
		std::string name;
	};
	std::vector<Slot> open;
	for (const auto* e = At<ImportEntry>(h.directories[1].at); e->library != 0; e++) {
		const auto* names = At<uint64_t>(e->names != 0 ? e->names : e->slots);
		auto*       slots = At<uint64_t>(e->slots);
		for (; *names != 0; names++, slots++) {
			const std::string name = (*names >> 63) != 0 ? "#" + std::to_string(*names & 0xffff) : std::string(At<char>(*names + 2));
			const void*       at   = nullptr;
			for (const auto& g: given) {
				if (name == g.name) at = g.address;
			}
			if (at == nullptr) at = FindWinFunction(name);
			if (at != nullptr) {
				*slots = reinterpret_cast<uint64_t>(at);
			} else {
				open.push_back({slots, name});
			}
		}
	}
	trapped_.reserve(open.size());
	traps_size_ = PageUp(std::max<size_t>(1, open.size() * kTrapBytes));
	void* got   = ::mmap(nullptr, traps_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (got == MAP_FAILED) return false;
	traps_ = static_cast<uint8_t*>(got);
	for (size_t i = 0; i < open.size(); i++) {
		trapped_.push_back(open[i].name);
		uint8_t*       code = traps_ + i * kTrapBytes;
		const uint64_t name = reinterpret_cast<uint64_t>(trapped_.back().c_str()), jump = reinterpret_cast<uint64_t>(&Trap);
		code[0]             = 0x48;
		code[1]             = 0xb9;
		std::memcpy(code + 2, &name, 8);
		code[10] = 0x48;
		code[11] = 0xb8;
		std::memcpy(code + 12, &jump, 8);
		code[20]      = 0xff;
		code[21]      = 0xe0;
		*open[i].slot = reinterpret_cast<uint64_t>(code);
	}
	return ::mprotect(traps_, traps_size_, PROT_READ | PROT_EXEC) == 0;
}

bool WinLibrary::Protect(std::span<const uint8_t> file) {
	const auto h = HeadersOf(file);
	for (size_t i = 0; i < h.sections; i++) {
		const auto s     = Read<Section>(file, h.table + i * sizeof(Section));
		const int  right = (s.flags & 0x20000000u) != 0 ? PROT_READ | PROT_EXEC : (s.flags & 0x80000000u) != 0 ? PROT_READ | PROT_WRITE : PROT_READ;
		if (::mprotect(base_ + s.at, PageUp(s.size), right) != 0) return false;
	}
	return true;
}

bool WinLibrary::Start(std::string* why) {
	const auto h   = HeadersOf({base_, size_});
	const auto put = [](uint8_t* to, size_t at, const void* value) { std::memcpy(to + at, &value, sizeof(value)); };
	put(thread_, 0x08, reinterpret_cast<void*>(~uint64_t {0} >> 1));
	put(thread_, 0x30, thread_);
	put(thread_, 0x40, reinterpret_cast<void*>(1));
	put(thread_, 0x48, reinterpret_cast<void*>(1));
	put(thread_, 0x58, slots_);
	put(thread_, 0x60, process_);
	put(process_, 0x10, base_);
	const TlsEntry* tls = h.directories[9].size != 0 ? At<TlsEntry>(h.directories[9].at) : nullptr;
	if (tls != nullptr) {
		tls_.assign(reinterpret_cast<const uint8_t*>(tls->begin), reinterpret_cast<const uint8_t*>(tls->end));
		tls_.resize(tls_.size() + tls->zeros + 64);
		slots_[0] = tls_.data();
		*reinterpret_cast<uint32_t*>(tls->index) = 0;
	}
	using Entry = KYTY_WIN int (*)(void*, uint32_t, void*);
	const auto entry = reinterpret_cast<Entry>(base_ + *At<uint32_t>(h.start + 24 + 16));
	int        said  = 0;
	const bool whole = Enter([&] {
		if (tls != nullptr && tls->callbacks != 0) {
			for (auto* c = reinterpret_cast<const uint64_t*>(tls->callbacks); *c != 0; c++) reinterpret_cast<Entry>(*c)(base_, 1, nullptr);
		}
		said = entry(base_, 1, nullptr);
	});
	if (whole && said != 0) return true;
	*why = whole ? "the library did not start" : "the library wants " + wanted_;
	return false;
}

std::unique_ptr<WinLibrary> WinLibrary::Load(std::span<const uint8_t> file, std::span<const WinFunction> given, std::string* why) {
	std::unique_ptr<WinLibrary> lib(new WinLibrary);
	if (!lib->Map(file, why)) return nullptr;
	if (!lib->Relocate() || !lib->Import(given) || !lib->Protect(file)) {
		*why = "the library could not be laid out";
		return nullptr;
	}
	if (!lib->Start(why)) return nullptr;
	return lib;
}

__attribute__((noinline)) bool WinLibrary::Enter(const std::function<void()>& call) {
	static std::mutex one;
	const std::scoped_lock lock(one);
	if (broken_) return false;
	Inside inside;
	uint64_t before = 0;
	::syscall(SYS_arch_prctl, kGetGs, &before);
	::syscall(SYS_arch_prctl, kSetGs, thread_);
	Inside* const outer = Current();
	Current()           = &inside;
	if (setjmp(inside.back) == 0) {
		call();
	} else {
		broken_ = true;
		wanted_ = inside.what;
	}
	Current() = outer;
	::syscall(SYS_arch_prctl, kSetGs, before);
	return !broken_;
}

} // namespace Picture::FrameGen::Xefg
