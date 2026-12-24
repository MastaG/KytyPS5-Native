// Kyty's end of the connection to an upscaler server (wire.h): the layout of the shared images first, then the frames, one at a time.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/upscalers.h"
#include "graphics/picture/upscale/wire.h"

namespace Picture::Upscale {

// Ways to put the server's work for a frame closer to the game's (wire.h). A server that knows them says so in a note at each frame, the trial among them.
struct Pipelining {
	bool prerecord     = false; // the server records a frame while the GPU still renders it
	bool early_start   = false; // and hands it to the GPU as soon as the game's own work is there, which it waits for
	bool early_release = false; // the game's work after the gate goes to the GPU while the server's job still runs, and waits for it there
};

enum class LayoutEnd : uint8_t { Ok, Send, Timeout, Receive, Closed, Refused, BadReply };
const char* Name(LayoutEnd end); // for hlx_start_failed

// The images as the server made them, in wire order: DMA-BUF files.
struct ImageFiles {
	std::array<OwnedFd, Wire::kRegions>  file;
	std::array<uint64_t, Wire::kRegions> bytes {};
};
struct LayoutAnswer {
	LayoutEnd   end    = LayoutEnd::Ok;
	int         err    = 0; // errno of Send, Timeout and Receive
	int         status = 0; // the server's own word on a layout it refuses (Wire::Status)
	ImageFiles  images;
	uint32_t    runs = Wire::kRunsUnknown; // what it serves on (Wire::Runs), and why not on what it was asked to
	std::string runs_why;

	[[nodiscard]] bool NoRoom() const { return end == LayoutEnd::Refused && status == Wire::kStatusNoRoom; } // it had too little memory
};

enum class FrameEnd : uint8_t { Ok, Send, Timeout, Receive, Closed, BadReply, OtherFrame, Refused };
const char* Name(FrameEnd end); // for hlx_failed

struct FrameAnswer {
	FrameEnd end      = FrameEnd::Ok;
	int      err      = 0; // errno of Send, Timeout and Receive
	int      status   = 0; // of the last message that came
	uint64_t reply_id = 0;
	float    gpu_ms_total = 0, gpu_ms = 0; // the whole job; the upscaler's own part
	double   waited_ms = 0;
	int      limit_ms  = 0;
	bool     first     = false; // no frame of the game's had come back before it

	[[nodiscard]] bool NoRoom() const { return end == FrameEnd::Refused && status == Wire::kStatusNoRoom; } // the server had too little memory
};

Wire::WireFrame Encode(uint64_t id, const FrameNumbers& numbers, Kind kind, uint32_t magic);

// Made and laid out on the start's thread, the frame worker's from then on: one thread at a time.
class HelperLink {
public:
	// The trial builds the network and its pipelines: seconds. A frame that takes longer than kFrameMs keeps the game's picture, and ends the run. That is right for
	// one that is late for lack of memory too: the kernel has taken the server's pages, every further frame would hold the game's GPU at its gate as long again, and
	// what the end brings back is what the game asks for (PPSA03671, a load: 36 MiB available, 351 came back). It starts again by itself (memory/returnRule.h).
	static constexpr int kTrialMs = 15000, kFrameMs = 500;

	HelperLink(OwnedFd socket, Kind kind): socket_(std::move(socket)), kind_(kind) {} // the server ends when this closes the socket

	LayoutAnswer Layout(const ImageLayout& layout, uint32_t create_flags, const Pipelining& asks, int limit_ms);

	// A frame before the game's first, and before its first in another size where the network is for one, for the server to build what it needs while nothing waits for it. What the images hold is no matter: to a server it is a
	// frame as any other, and its answer the same. Its history is worth nothing: the next frame has to reset it.
	FrameAnswer Trial(const FrameNumbers& numbers, int limit_ms);

	[[nodiscard]] bool TakesPrepared() const { return noted_; }  // it sends notes, so it knows Prepare
	[[nodiscard]] bool TakesFence() const { return fences_; }    // and StartOnFence. Either sent to a server that does not know it ends it.

	// Has the server record a frame without submitting it. One at a time.
	bool               Prepare(uint64_t id, const FrameNumbers& numbers);
	[[nodiscard]] bool HasPrepared() const { return prepared_ != 0; }
	[[nodiscard]] bool Prepared(uint64_t id) const { return prepared_ == id && id != 0; }
	void               DropPrepared();
	// Submits the prepared frame, whose job then waits on the GPU for `fence` (a sync_file; the caller's). Once a frame.
	bool StartOnFence(uint64_t id, int fence);
	// Waits for the note that the server has submitted `id`, and takes it. Any other message stays for Render.
	bool TakeNote(uint64_t id, int limit_ms);

	// One frame, until its picture is there or it has failed. A prepared frame is submitted, any other prepared one dropped. `on_note`: at
	// each note of the server's, with the frame it has submitted.
	FrameAnswer Render(uint64_t id, const FrameNumbers& numbers, const std::function<void(uint64_t)>& on_note);

private:
	static constexpr uint64_t kTrialId = 0; // (the game's begin at 1)

	bool Send(const void* message, size_t bytes);
	bool SendGo(uint64_t id, bool cancel);
	bool Submit(uint64_t id, const FrameNumbers& numbers);
	FrameAnswer Ask(uint64_t id, const FrameNumbers& numbers, int limit_ms, const std::function<void(uint64_t)>& on_note);
	void Receive(uint64_t id, double until, const std::function<void(uint64_t)>& on_note, FrameAnswer* answer);
	void LimitReceive(double until); // of the next message; MonoSec()

	OwnedFd  socket_;
	Kind     kind_;
	bool     served_ = false, noted_ = false, fences_ = false;
	uint64_t prepared_ = 0; // the frame the server holds recorded; 0: none
	bool     started_  = false; // it has been submitted already, on its fence
};

} // namespace Picture::Upscale
