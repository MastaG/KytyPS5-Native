// What a shader is to an adapter, by the hash of its code: asked for every dispatch and draw of a game, hashed once for each shader the game makes.
#pragma once
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <type_traits>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/codeCreated.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Gpu {

// Class: a small value; Class {} is what most shaders are. Any thread.
//
// A shader that is known costs one look into one table, and no lock: a frame has thousands of passes with more than a thousand different shaders, so
// that a few answers kept in front of a locked table miss for every second pass. An entry is one word, the address with its class: it is read whole or
// not at all. Whoever does not find one asks again under the lock, so that a table that is just being changed can only cost time.
template <class Class>
class ShaderClasses {
	static_assert(std::is_trivially_copyable_v<Class> && sizeof(Class) <= sizeof(uint16_t), "it shares a word with a shader's address, which has 48 bits");

public:
	// At most `limit` addresses are remembered; the next one starts anew. A game that loads code all the time uses ever new addresses. The table is
	// made whole, 16 to 32 bytes for each.
	explicit ShaderClasses(size_t limit): limit_(limit), slots_(std::bit_ceil(2 * limit)), table_(std::make_unique<std::atomic<uint64_t>[]>(slots_)) {}

	// `classify(shader, hash)` is called the first time an address is seen, and again when the game has made another shader there, under this
	// object's lock (a line of the log that it makes is written after it); hash 0: its code will never be known. Nothing: the code cannot be read
	// now. It is asked for again the next time, and then without waiting for a taken lock: such a shader may be drawn with a thousand times while the
	// lock is held.
	template <class Classify>
	std::optional<Class> Of(uint64_t shader, Classify classify) {
		// Codes that this table has not heard of yet may be at any address. (The game makes a shader before it submits a pass with it: whoever
		// translates that pass sees the count that has it.)
		if (created_.load(std::memory_order_acquire) == CodesCreated()) {
			if (const uint64_t entry = Look(shader); entry != 0) return ClassOf(entry);
		}
		return Learn(shader, classify);
	}

	// More than `limit` shaders were met. For `classify`: read under the lock.
	[[nodiscard]] bool Cleared() const { return cleared_; }

private:
	static constexpr uint64_t kAddress = 0xffffffffffffull;

	static uint64_t Entry(uint64_t shader, Class is) {
		uint16_t bits = 0;
		std::memcpy(&bits, &is, sizeof(is));
		return shader | static_cast<uint64_t>(bits) << 48u;
	}
	static Class ClassOf(uint64_t entry) {
		const auto bits = static_cast<uint16_t>(entry >> 48u);
		Class      is;
		std::memcpy(&is, &bits, sizeof(is));
		return is;
	}
	[[nodiscard]] size_t Home(uint64_t shader) const { return (shader >> 8u) * 0x9E3779B97F4A7C15ull >> 32u & (slots_ - 1); } // (it starts at a multiple of 256)
	// Its entry; 0: there is none now. At most half of the places are taken, so every search ends.
	[[nodiscard]] uint64_t Look(uint64_t shader) const {
		for (size_t at = Home(shader);; at = (at + 1) & (slots_ - 1)) {
			const uint64_t entry = table_[at].load(std::memory_order_relaxed);
			if (entry == 0 || (entry & kAddress) == shader) return entry;
		}
	}
	// Under the lock: where its entry is, or the empty place it would get.
	[[nodiscard]] size_t Find(uint64_t shader) const {
		size_t at = Home(shader);
		while (table_[at].load(std::memory_order_relaxed) != 0 && (table_[at].load(std::memory_order_relaxed) & kAddress) != shader) at = (at + 1) & (slots_ - 1);
		return at;
	}

	template <class Classify>
	[[gnu::noinline]] std::optional<Class> Learn(uint64_t shader, Classify& classify) {
		if (shader == 0 || shader > kAddress) return std::nullopt;
		const QuietLock lock(mutex_);
		ForgetReplaced();
		if (const uint64_t entry = Look(shader); entry != 0) return ClassOf(entry);
		const uint64_t hash = Hash(shader);
		if (hash == 0 && !NeverHashed(shader)) return std::nullopt;
		if (known_ >= limit_) {
			ForgetAll();
			cleared_ = true;
		}
		const Class is = classify(shader, hash);
		table_[Find(shader)].store(Entry(shader, is), std::memory_order_relaxed);
		known_++;
		return is;
	}
	uint64_t Hash(uint64_t shader) {
		const bool                   again = unread_.count(shader) != 0;
		std::optional<SingleAttempt> once;
		if (again) once.emplace();
		const uint64_t hash = CodeHash64(shader);
		if (hash != 0) {
			unread_.erase(shader);
		} else if (!again) {
			if (unread_.size() >= limit_) unread_.clear();
			unread_.insert(shader);
		}
		return hash;
	}
	void ForgetReplaced() {
		uint32_t created = created_.load(std::memory_order_relaxed);
		if (created == CodesCreated()) return;
		if (const auto replaced = CodesSince(&created)) {
			for (const uint64_t address: *replaced) Forget(address);
		} else {
			ForgetAll();
		}
		created_.store(created, std::memory_order_release); // (only now: nobody finds an old class behind the new count)
	}
	void ForgetAll() {
		for (size_t at = 0; at < slots_; at++) table_[at].store(0, std::memory_order_relaxed);
		known_ = 0;
	}
	// The entries behind it move up, so that no search for one ends at the place it leaves. Each is written to its new place before the old one is
	// used again: a search meanwhile finds it, or ends early and asks under the lock.
	void Forget(uint64_t shader) {
		size_t gap = Find(shader);
		if (table_[gap].load(std::memory_order_relaxed) == 0) return;
		for (size_t at = (gap + 1) & (slots_ - 1);; at = (at + 1) & (slots_ - 1)) {
			const uint64_t entry = table_[at].load(std::memory_order_relaxed);
			if (entry == 0) break;
			const size_t home = Home(entry & kAddress);
			if (((at - home) & (slots_ - 1)) < ((at - gap) & (slots_ - 1))) continue; // (its search begins behind the gap)
			table_[gap].store(entry, std::memory_order_relaxed);
			gap = at;
		}
		table_[gap].store(0, std::memory_order_relaxed);
		known_--;
	}

	const size_t                             limit_, slots_;
	std::unique_ptr<std::atomic<uint64_t>[]> table_;        // written under mutex_; 0: empty
	std::atomic<uint32_t>                    created_ {0};  // of the codes created, those that table_ has heard of
	std::mutex                               mutex_;        // over the rest
	size_t                                   known_ = 0;    // entries in table_
	std::set<uint64_t>                       unread_;       // those whose code could not be read when they were last asked for
	bool                                     cleared_ = false;
};

} // namespace Picture::Gpu
