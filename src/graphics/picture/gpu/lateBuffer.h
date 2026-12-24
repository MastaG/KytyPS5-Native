// A buffer for threads that need one and must not allocate: made and given back on another thread. While there is none, the one who asks does
// without.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <utility>

#include "graphics/picture/gpu/kfd.h"

namespace Picture::Gpu {

class LateBuffer {
public:
	enum class Phase : uint8_t {
		None,
		Making,
		Ready,
		Failed,
		Leaving, // still there for what the GPU has yet to do with it; nobody else gets it any more
	};

	// Whoever puts the buffer's address into commands, or reads it, has one of these meanwhile: until it is gone the buffer is not freed.
	class Use {
	public:
		Use() = default;
		Use(Use&& from) noexcept: of_(std::exchange(from.of_, nullptr)) {}
		Use& operator=(Use&&) = delete;
		~Use() {
			if (of_ != nullptr) of_->users_.fetch_sub(1);
		}
		explicit operator bool() const { return of_ != nullptr; }

	private:
		friend class LateBuffer;
		explicit Use(const LateBuffer* of): of_(of) {}
		const LateBuffer* of_ = nullptr;
	};

	// ---- Any thread. To whom it says Ready, or gives a Use, everything written before the buffer was made or in `done` is visible too.
	[[nodiscard]] Phase State() const { return phase_.load(std::memory_order_acquire); }
	[[nodiscard]] bool  Ready() const { return State() == Phase::Ready; }
	[[nodiscard]] Use   Enter() const; // empty: there is none
	// Valid within a Use, and for one who knows that it cannot be freed now.
	[[nodiscard]] const OwnedBuffer& Buffer() const { return buffer_; }
	[[nodiscard]] uint32_t           Number() const { return number_.load(); } // of this one: each that is made has another
	// The first call starts to make it on a thread of its own, later ones do nothing: a failure is not tried again before Close. `done` is told
	// there whether there is one, before anybody else is.
	void MakeSoon(uint64_t bytes, std::function<void(bool made)> done);

	// ---- One thread, which may allocate and wait.
	bool Make(uint64_t bytes); // here and now. True: there is one, this or an earlier one
	void Close();              // Ready becomes Leaving, Failed becomes None. One that is being made stays: close it when it is there
	void Reopen();             // Leaving becomes Ready again
	[[nodiscard]] bool Unused() const { return users_.load() == 0; }
	// Leaving becomes None, and the next Make makes another. The buffer is the caller's, who frees it once he knows what Free asks for; dropped, it stays for
	// good. Without one (it was not Leaving) an empty one.
	[[nodiscard]] OwnedBuffer SetAside();
	void Free();               // Leaving becomes None. The caller knows that it is Unused, and that the GPU and any other driver are done with it

private:
	bool Create(uint64_t bytes);

	OwnedBuffer                   buffer_; // written by the making thread before `phase_` says Ready, and by the freeing one after Unused
	std::atomic<Phase>            phase_ {Phase::None};
	mutable std::atomic<uint32_t> users_ {0};
	std::atomic<uint32_t>         number_ {0};
};

} // namespace Picture::Gpu
