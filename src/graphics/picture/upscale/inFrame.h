// An upscaler that works in the game's own frame (Server::InFrame): no program and no gate. For each picture it writes commands of its own, and the translator puts
// them in the place of the game's upscaling (Boundary::call, run/answers.h), or in front of the draw that shows the picture. On the GPU they read the images and write
// the output that the picture names: the game's own at a PSSR packet, for the most part Kyty's at a game's last pass (Upscaler::SetUpAtLastPass).
//
// Threads: Session starts and stops it, one after the other, on a thread that may wait; RECORD asks for the commands of a picture; the end mark behind them says
// that the GPU is through. It takes no lock that RECORD could wait for: a picture is owed from before it looks whether it still runs, and Stop gives nothing back
// while one is. None of the picture's own locks is held while it is asked, but one of the translator's is, under which every command buffer is translated and
// submitted (native_gpu/nativeShadow.cpp, Submit): the packet is found while its buffer is translated, and its commands belong there. So Record has to be over in
// well under a millisecond, and one that hangs hangs the game.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/call.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Upscale {

// Images as the game describes them (T#). Motion times its scale is render pixels to the last picture; what the numbers mean is what they mean to PSSR 2.
struct InFramePicture {
	using Image = std::array<uint32_t, 8>; // all zero: not given
	Image                output {}, color {}, motion {}, depth {};
	Image                exposure {}, particle_mask {}; // these two may be missing
	uint32_t             x = 0, y = 0;                  // where the picture begins in its images
	Size                 render;
	std::array<float, 2> jitter {}, motion_scale {1, 1}, motion_offset {};
	float                pre_exposure = 1, near_plane = 0, far_plane = 0; // far may be infinite
	uint8_t              encoding      = 0;                               // of the colours; 0: linear
	uint8_t              particle_bits = 0;
	bool                 reversed_depth = false, auto_exposure = false;
	bool                 sharpen   = false; // with the upscaler's own filter
	float                sharpness = 0;     // of that, 0 to 1
	friend bool          operator==(const InFramePicture&, const InFramePicture&) = default;
};

struct Recorded {
	enum class Answer {
		Ready,      // `address` and `dwords`: commands for the graphics ring. The picture is owed until Passed
		Busy,       // the GPU still has every command buffer
		Refused,    // it does not take this picture
		NotRunning, // not started, or stopping
		Broken,     // never again in this process: Stop
	};
	Answer      answer  = Answer::NotRunning;
	uint64_t    address = 0; // the same for the processor and the GPU
	uint32_t    dwords  = 0;
	bool        reset   = false; // it begins a new history, asked for or not
	std::string error;           // empty when Ready
};

// The picture that the commands leave. It is the same from Start to Stop.
struct Makes {
	Size         size;            // of what the upscaler itself makes: the output, or less with "Upscale to"
	bool         in_image = false; // it is in `image` once the commands have run, and whoever calls them takes it to the game's output behind them. Else that has it
	Gpu::Texture image {};
};

// What the commands may touch, for the check before they go into the frame (Gpu::Call). The same from Start to Stop.
struct Reach {
	std::vector<Gpu::Memory> writes;  // where packets may write. (The output is written by shaders alone)
	std::vector<Gpu::Memory> library; // where packets may load registers from, and where every shader lies
};

class InFrame {
public:
	struct Ask {
		Size     output;
		uint32_t color_space = 0;     // as the game's own PSSR context has it
		std::string although = {}; // it starts although a run ended badly: the time of that run, so once and not after the next bad end
		Size     makes = {};           // what it is to make, where that is less than the output ("Upscale to"); empty: the output
		uint32_t format = 0;           // of the game's output image, by the T#'s number: for an image of Kyty's own
		bool     resizes_itself = false; // from `makes` to the output with its own filter, if it has one; else it makes the picture in an image of Kyty's
	};
	// `room`: asked with the bytes it will take, before it takes them; not empty: why they cannot be had. The answer is empty when it runs. Else why not, and what it
	// took is given back.
	[[nodiscard]] virtual std::string Start(const Ask& ask, const std::function<std::string(uint64_t bytes)>& room) = 0;
	// Commands for `picture`, frame `frame` (not 0). `reset`: a new history. With a frame that is still owed: its commands once more, for a translation that was thrown
	// away and is made again; the picture has to be the same. No wait, no line of the log.
	[[nodiscard]] virtual Recorded Record(const InFramePicture& picture, uint64_t frame, bool reset) = 0;
	// The GPU has passed the frame's commands, or (`ran` false) it will never see them. A frame that is not owed is no error. Any thread; a few words.
	virtual void Passed(uint64_t frame, bool ran) = 0;
	// No new pictures from now on. True: all is given back. False: pictures are owed; ask again.
	[[nodiscard]] virtual bool Stop() = 0;
	// The process ends now, by a signal, and the GPU has nothing of it left to do: this run ended in order. Any thread; it may wait for the disk.
	virtual void EndsWithTheGpuIdle() = 0;
	[[nodiscard]] virtual const Reach& MayTouch() const = 0; // for whoever has a picture that is owed
	[[nodiscard]] virtual const Makes& Leaves() const   = 0; // the same

protected:
	~InFrame() = default; // the one of a game is never destroyed: the GPU may still read what is its
};

// It stops when so many pictures in a row were refused, by itself or by the check of its commands.
class RefusedInARow {
public:
	static constexpr uint32_t kMost = 8;
	[[nodiscard]] bool        Refused() { return ++count_ >= kMost; } // true: it is to stop now
	void                      Taken() { count_ = 0; }

private:
	uint32_t count_ = 0;
};

} // namespace Picture::Upscale
