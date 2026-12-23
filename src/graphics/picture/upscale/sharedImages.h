// The images the upscaler and the game's GPU work share: made by the upscaler's server, mapped here for the game's rings, and freed when
// nothing on the GPU reads them any more.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/keptForGpu.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/imageLayout.h"

namespace Picture::Upscale {

// Who reads (or, for the early copies, writes) the images on the GPU. In the order of SetId::RefDone.
enum class Reader : uint8_t { Graphics, Compute, EarlyGraphics, EarlyCompute, Count };

// One for the process. The start's thread imports, the frame worker drops: the session keeps them apart. A thread that translates marks.
class SharedImages {
public:
	using Textures = std::array<Gpu::Texture, Wire::kRegions>; // in wire order
	struct Ops { // gpu/kfd.h's
		std::optional<Gpu::Imported> (*import)(int fd, uint64_t va, uint64_t bytes, uint32_t format, uint32_t w, uint32_t h) = nullptr;
		void (*free)(std::span<const uint64_t> handles)                                                                      = nullptr;
	};
	// Where the first image is mapped; each has Gpu::kImportRoom.
	static constexpr uint64_t kBase = 0x640000000000ull;
	// `defer_free`: a stopped server's images wait until the GPU has passed their last reader (Mark), for 10 s at most. Work queued behind a
	// held gate can still run after the server has gone.
	SharedImages(const Gpu::ControlPage& page, const Ops& ops, bool defer_free): page_(page), ops_(ops), defer_(defer_free) {}

	// Too many sets have been kept: there is no further Import in this process. Any thread; ask before anything is given up for a start.
	[[nodiscard]] bool Full() const { return kept_.load() >= Memory::kMostKept; }
	// Maps them. Nothing: one was refused, and none is kept. Waits up to 2 s for a former server's images, which lie at the same addresses.
	// `keep_output`: OutputFile is wanted.
	std::optional<Textures> Import(ImageFiles&& files, const ImageLayout& layout, bool keep_output);
	// The output image, to ask the kernel for the fence of the job that writes it; -1: not kept.
	[[nodiscard]] int OutputFile() const { return output_.Get(); }
	bool              Drop(); // of a server that stops: freed now (true), or once the GPU is done with them
	// Instead of Drop, when nobody knows whether the GPU will still get to them (memory/keptForGpu.h): they stay mapped until Kyty ends, and the
	// next ones get other addresses.
	void              Keep();
	void              Reap() { Reap(0); } // frees what Drop left and the GPU is done with now

	// Notes frame `id` as the latest of this kind that uses the images, and answers where the GPU writes the id at the end of that work. 0:
	// nothing to write.
	uint64_t Mark(Reader reader, uint64_t id);
	// That work was never given to the GPU: `marked`, if it is still the latest, is no reader; the one before it was `before` (Latest, before Mark).
	void                   Unmark(Reader reader, uint32_t marked, uint32_t before) { last_[static_cast<size_t>(reader)].compare_exchange_strong(marked, before); }
	[[nodiscard]] uint32_t Latest(Reader reader) const { return last_[static_cast<size_t>(reader)].load(); }

private:
	using Marks = std::array<uint32_t, static_cast<size_t>(Reader::Count)>;
	struct Left {
		std::vector<uint64_t> handles;
		Marks                 last {}; // the last user of each kind when the server stopped; 0: none
		double                since = 0;
	};
	static constexpr double kLongestSec = 10.0, kImportWaitSec = 2.0;

	void                      FreeNow();
	void                      Reap(double wait_sec);
	bool                      FreeLeft(bool even_if_read);
	[[nodiscard]] uint32_t    Done(size_t reader) const;
	[[nodiscard]] bool        Passed(const Marks& last) const;
	[[nodiscard]] std::string MarksJson(const Marks& last) const;

	const Gpu::ControlPage& page_;
	const Ops               ops_;
	const bool              defer_;
	std::vector<uint64_t>   handles_;
	uint64_t                bytes_ = 0; // of them all
	OwnedFd                 output_;
	std::atomic<uint32_t>   kept_ {0}; // sets of images that stay

	std::array<std::atomic<uint32_t>, static_cast<size_t>(Reader::Count)> last_ {};

	std::mutex          left_mutex_;
	std::optional<Left> left_; // of the last server; without handles while a thread is freeing them. There are no more: an import waits for their end.
};

} // namespace Picture::Upscale
