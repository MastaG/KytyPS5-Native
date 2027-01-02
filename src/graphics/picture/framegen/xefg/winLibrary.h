#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Picture::FrameGen::Xefg {

struct WinFunction {
	const char* name;
	const void* address;
};

class WinLibrary {
public:
	[[nodiscard]] static std::unique_ptr<WinLibrary> Load(std::span<const uint8_t> file, std::span<const WinFunction> given, std::string* why);
	~WinLibrary();
	WinLibrary(const WinLibrary&)            = delete;
	WinLibrary& operator=(const WinLibrary&) = delete;

	[[nodiscard]] uintptr_t Base() const { return reinterpret_cast<uintptr_t>(base_); }
	[[nodiscard]] bool      Enter(const std::function<void()>& call);
	[[nodiscard]] bool      Broken() const { return broken_; }
	[[nodiscard]] const std::string& Wanted() const { return wanted_; }

private:
	WinLibrary() = default;
	bool Map(std::span<const uint8_t> file, std::string* why);
	bool Relocate();
	bool Import(std::span<const WinFunction> given);
	bool Protect(std::span<const uint8_t> file);
	bool Start(std::string* why);

	template <class T>
	T* At(uint64_t rva) const {
		return reinterpret_cast<T*>(base_ + rva);
	}

	uint8_t*                 base_ = nullptr;
	size_t                   size_ = 0;
	uint8_t*                 traps_ = nullptr;
	size_t                   traps_size_ = 0;
	std::vector<std::string> trapped_;
	std::string              wanted_;
	bool                     broken_ = false;
	std::vector<uint8_t>     tls_;
	alignas(16) uint8_t      thread_[0x2000] {};
	alignas(16) uint8_t      process_[0x1000] {};
	void*                    slots_[64] {};
};

[[noreturn]] void LeaveWinLibrary(const char* what);

} // namespace Picture::FrameGen::Xefg
