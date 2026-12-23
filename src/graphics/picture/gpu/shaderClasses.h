// What a shader is to an adapter, by the hash of its code: asked for every dispatch and draw of a game, hashed once for each shader the game makes.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>

#include "graphics/picture/gpu/codeCreated.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Gpu {

// Class: a small value that can be copied; Class {} is what most shaders are. Any thread. One object for each Class: the answers a thread has
// had are kept by type.
template <class Class>
class ShaderClasses {
public:
	// At most `limit` addresses are remembered; the next one starts anew. A game that loads code all the time uses ever new addresses.
	explicit ShaderClasses(size_t limit): limit_(limit), generation_(NextGeneration()) {}

	// `classify(shader, hash)` is called the first time an address is seen, and again when the game has made another shader there, under this
	// object's lock; hash 0: its code will never be known. Nothing: the code cannot be read now. It is asked for again the next time.
	template <class Classify>
	std::optional<Class> Of(uint64_t shader, Classify classify) {
		struct Hit {
			uint64_t shader     = 0;
			uint32_t generation = 0; // (no object has 0)
			uint32_t created    = 0; // CodesCreated then
			Class    is {};
		};
		thread_local std::array<Hit, 64> hits {};
		Hit&                             hit = hits[((shader >> 8u) ^ (shader >> 14u)) & 63u]; // (a shader starts at a multiple of 256)
		if (hit.shader == shader && hit.generation == generation_.load(std::memory_order_acquire) && hit.created == CodesCreated()) return hit.is;
		std::lock_guard lock(mutex_);
		ForgetReplaced();
		auto            it = known_.find(shader);
		if (it == known_.end()) {
			const uint64_t hash = CodeHash64(shader);
			if (hash == 0 && !NeverHashed(shader)) return std::nullopt;
			if (known_.size() >= limit_) {
				known_.clear();
				generation_.store(NextGeneration(), std::memory_order_release);
			}
			it = known_.emplace(shader, classify(shader, hash)).first;
		}
		hit = {shader, generation_.load(std::memory_order_relaxed), created_, it->second};
		return it->second;
	}

private:
	void ForgetReplaced() {
		if (created_ == CodesCreated()) return;
		if (const auto replaced = CodesSince(&created_)) {
			for (const uint64_t address: *replaced) known_.erase(address);
		} else {
			known_.clear();
		}
	}
	// (counted over all objects, so that a thread's answers of one are never taken for another's)
	static uint32_t NextGeneration() {
		static std::atomic<uint32_t> last {0};
		return last.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	const size_t              limit_;
	std::atomic<uint32_t>     generation_;
	std::mutex                mutex_;
	std::map<uint64_t, Class> known_;
	uint32_t                  created_ = 0; // of the codes created, those that known_ has heard of
};

} // namespace Picture::Gpu
