// The images the upscaler and the game's GPU work share: made by the upscaler's server, mapped here for the game's rings, and freed when
// nothing on the GPU reads them any more.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/keptForGpu.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/imageLayout.h"

namespace Picture::Upscale {

// What a frame's work does with the images, for each has a count of frames of its own.
enum class ImageWork : uint8_t {
	Frame,       // the copies into them, and all that reads the picture afterwards
	EarlyCopies, // copies into them at a TAA whose frame is upscaled at the last pass
	Count
};

// One for the process. The start's thread imports, the frame worker drops: the session keeps them apart. A thread that translates notes the frames.
//
// That the GPU is done with them is proven, not guessed, once ProvesUse says so: at the end of each frame's work the GPU writes the frame's id into a word of that
// frame's (SetId::ImagesDone). One word for each, because the work can be on any of the game's queues, which run beside each other.
class SharedImages {
public:
	using Textures = std::array<Gpu::Texture, Wire::kRegions>; // in wire order
	struct Ops { // gpu/kfd.h's
		std::optional<Gpu::Imported> (*import)(int fd, uint64_t va, uint64_t bytes, uint32_t format, uint32_t w, uint32_t h) = nullptr;
		void (*free)(std::span<const uint64_t> handles)                                                                      = nullptr;
	};
	// Where the first image is mapped; each has Gpu::kImportRoom.
	static constexpr uint64_t kBase = 0x640000000000ull;
	// `prove`: a stopped server's images stay until the GPU has passed every frame that uses them. Without it Drop frees them at once, and whoever calls it
	// has waited for as long as he thinks it takes.
	SharedImages(const Gpu::ControlPage& page, const Ops& ops, bool prove): page_(page), ops_(ops), prove_(prove), marks_(prove) {}

	[[nodiscard]] bool ProvesUse() const { return prove_; }
	// Too many sets have been kept: there is no further Import in this process, unless the GPU gets through one of them after all. Any thread; ask before
	// anything is given up for a start.
	[[nodiscard]] bool Full() const { return kept_.load() >= Memory::kMostKept; }
	// Maps them. Nothing: one was refused, and none is kept. Waits up to 2 s for a former server's images, whose memory would be there twice, and then
	// goes to other addresses. `keep_output`: OutputFile is wanted. `marks`: Idle will be asked.
	std::optional<Textures> Import(ImageFiles&& files, const ImageLayout& layout, bool keep_output, bool marks = false);
	// The output image, to ask the kernel for the fence of the job that writes it; -1: not kept.
	[[nodiscard]] int OutputFile() const { return output_.Get(); }
	bool              Drop(); // of a server that stops: freed now (true), or once the GPU is done with them
	// Instead of Drop, when nobody knows whether the GPU will still get to them (memory/keptForGpu.h): they stay mapped until Kyty ends, and the
	// next ones get other addresses.
	void              Keep();
	// Frees what Drop left and the GPU is done with now. What it has not got through for so long that its end mark must be lost counts as kept from then on, but
	// goes all the same should the mark come.
	void              Reap();

	// Before the work of frame `id` goes into the game's commands, under the lock that a stop asks for the frames let in.
	void Note(ImageWork work, uint64_t id);
	// That work never goes to the GPU: nobody waits for its end, nor for images that have been dropped since. Under the same lock.
	void TakeBack(ImageWork work, uint64_t id);
	// Where the GPU writes the id at the end of that work. 0: nothing to write.
	[[nodiscard]] uint64_t DoneAt(ImageWork work, uint64_t id) const;
	// Whether the GPU is through every frame noted since the last Import that was told `marks`, or was told to prove.
	[[nodiscard]] bool     Idle() const;

private:
	static constexpr size_t kWorks = static_cast<size_t>(ImageWork::Count);
	// The frames noted last, by their slot; 0: none. A frame that comes to the same slot kSlots later stands for the former one too: no more than kSlots frames are
	// waited for (FrameWorker::Owe), and one that is given up for a newer one's sake makes the stop Keep.
	using Frames = std::array<std::array<uint64_t, Gpu::kSlots>, kWorks>;

	enum class State : uint8_t {
		Free,
		Mapped,
		Left,    // dropped, and the GPU has yet to get through them
		Late,    // the same, for so long that they count as kept
		Freeing, // a thread is at it
		Kept,    // for good
	};
	struct Set { // of images, at addresses of its own
		State                 state = State::Free;
		std::vector<uint64_t> handles;
		uint64_t              bytes = 0; // of them all
		Frames                frames {};
		double                since = 0; // Left
	};
	static constexpr size_t kSets          = Memory::kMostKept + 1;
	static constexpr double kImportWaitSec = 2.0;

	[[nodiscard]] Frames Noted() const;
	[[nodiscard]] size_t Pending(const Frames& frames) const; // how many of them the GPU has not got through
	void                 Free(Set& set); // its state is Freeing
	std::optional<size_t> TakePlace();

	const Gpu::ControlPage& page_;
	const Ops               ops_;
	const bool              prove_;
	std::atomic<bool>       marks_; // the GPU writes them: from the first Import on that wants them
	OwnedFd                 output_;
	std::atomic<uint32_t>   kept_ {0}; // sets of images that stay

	using Words = std::array<std::array<std::atomic<uint64_t>, Gpu::kSlots>, kWorks>;
	Words noted_ {};  // of the set that is Mapped
	Words former_ {}; // what stood there before the last Note, for TakeBack

	std::mutex             sets_mutex_; // for what follows; not held while the kernel maps or frees
	std::array<Set, kSets> sets_;
	size_t                 mapped_ = 0; // which one is Mapped, or was last
};

} // namespace Picture::Upscale
