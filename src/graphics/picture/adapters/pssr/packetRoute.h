// The way of a game's PSSR packets through Kyty: what is remembered from one to the next, what became of each, and what is said about it.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "graphics/picture/adapters/pssr/packetFrame.h"
#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Pssr {

// Why the upscaler did not write a packet's output. Name() is in the log line, and the menu's status asks for some of them.
enum class Reason : uint8_t {
	None,
	Probe,       // nothing is to be written in this mode
	Requested,   // plain scaling is the mode
	Unsafe,      // not even plain scaling can (Verdict::linear)
	NoControl,   // Kyty's GPU memory is not there
	Session,     // the title is none whose packets are known
	Contract,    // UpscalerContract
	Own,         // the player chose the game's own upscaler, which here is nothing
	Settings,    // a frame generation that does not work with PSSR
	Unavailable, // the upscaler failed, or is about to stop
	Memory,      // it waits for room, and starts by itself
	Starting,
	Layout,      // it was made for other frames, and starts again
	Busy,        // the GPU still reads what the frame would write over
	Pack,        // the images do not fit
	Refused,     // an upscaler that works in the game's frame has not made this picture
};
const char* Name(Reason reason);

struct Arrival { // one packet as it came
	Request          r {};
	Extension        e {};
	bool             parsed = false, extended = false; // it holds a Request, an Extension
	bool             compute_ring = false;
	Verdict          verdict;
	const char*      trouble = "nobody has looked at it"; // UpscalerTrouble
	Packet::PacketForm form; // what the title's route file says of its packets
	bool             exposed = false; // whoever writes its output multiplies it by the packet's exposure (PacketForm::output_exposed)
	uint64_t         number = 0; // counted from 1
	const Extension* Ext() const { return extended ? &e : nullptr; }
};
Arrival Read(const uint32_t* body, uint32_t dwords, const Place& place, const BaseSession& session);

enum class Outcome : uint8_t { None, Plain, Upscaled }; // who writes the output

// One for the process. Any thread; no call waits for another part of Kyty. From Follow to HandedOver no other packet comes in between: they come from one thread.
class PacketRoute {
public:
	// `written`: told of the output image (its T#) of each packet that something writes. Null: nobody asks.
	explicit PacketRoute(void (*written)(const uint32_t (&output)[8]) = nullptr): written_(written) {}

	// Gives the packet its number.
	void Count(Arrival& packet) { packet.number = seen_.fetch_add(1) + 1; }

	// A game whose motion offset is the change of its jitter counts from its own picture before. After a cut that is not the one of the packet before: the offset does
	// not fit, and neither does the motion lead to that packet's picture. So the packet begins a new history (kReset), which has no use for either. Only one that
	// stands alone: when the offset did not fit within the last kCutsApart packets either, it is not what the route file says, and the packet stays refused.
	static constexpr uint64_t kCutsApart = 16;
	void                      BeginsAtCut(Arrival& packet, const BaseSession& session);

	// The projection of the scene, read from the pass that draws it, and used by the next packet.
	void ProjectionSeen(const float (&projection)[16]);
	// The vertical field of view of the camera of this packet, when a projection was seen since the last one and matches it; else 0.
	float FieldOfView(const Arrival& packet, bool wanted);

	// Says what the copy of the colours does, when that changes, and once why they are not compressed although the player asked for it.
	void NoteColourWay(const Arrival& packet, const CapturedFrame& s, const char* why_not_compressed);

	// How the packet follows the last one that was handed over to the same. Frame generation gets its guides from more packets than the upscaler, which misses those
	// that are scaled plainly: each has a history of its own.
	enum class To : uint8_t { Upscaler, FrameGen, Count };
	struct Step {
		History  to;
		uint32_t generation = 0; // of the game's PSSR context
		bool     reset      = false;
		float    frame_ms   = 0;
	};
	// `any_size`: another render size alone begins no new history. For a game that changes its size from frame to frame inside images that stay (BaseSession::
	// own_render_size), and one who can follow that: the game's own PSSR keeps its history over it as well, and says itself when it does not (Packet::kReset).
	Step Follow(const Arrival& packet, double now, To to = To::Upscaler, bool any_size = false) const;
	void HandedOver(const Step& step, To to = To::Upscaler); // it has got it: the next one follows it

	// The heights that the packets of the last while were rendered at: of 300 to 600 of them.
	class RenderLines {
	public:
		void                   See(uint32_t lines);
		[[nodiscard]] uint32_t Lowest() const { return before_.lowest != 0 ? std::min(before_.lowest, now_.lowest) : now_.lowest; } // 0: none yet
		[[nodiscard]] uint32_t Highest() const { return std::max(before_.highest, now_.highest); }

	private:
		struct Range {
			uint32_t lowest = 0, highest = 0;
		};
		Range now_, before_;
		int   count_ = 0; // in now_
	};
	struct Status {
		int64_t     plain_since_ms = 0; // plain scaling has written every frame since then; 0: the last was upscaled
		const char* plain_reason   = nullptr;
		int64_t     unwritten_ms   = -1; // for how long nothing has written the output; -1: no packet has come yet
		RenderLines render;
	};
	struct Last { // the last packet handed over
		History  packet;
		uint32_t generation = 0;
	};
	using Lasts = std::array<Last, static_cast<size_t>(To::Count)>;
	// All of it that a packet changes: commands that are thrown away are written once more from where they began (run/written.h).
	struct State {
		uint64_t seen = 0, plain = 0, unwritten = 0;
		int      upscaled = 0;
		Lasts    last;
		bool     projection_new = false;
		Status   status;
		int64_t  unwritten_since_ms = 0;
		uint64_t offset_unfit = 0;
	};
	State All() const;
	void  PutBack(const State& state);

	// What became of the packet: counted, told to the menu, and logged now and then.
	void Done(const Arrival& packet, Outcome outcome, Reason reason, Mode mode, double now);

	Status Now() const;
	// Packets handed to the upscaler: at the same time the count of the game's real frames.
	const std::atomic<int>& Upscaled() const { return upscaled_; }
	uint64_t                Plain() const { return plain_.load(); }
	uint64_t                Unwritten() const { return unwritten_.load(); }

private:
	void Log(const Arrival& packet, Outcome outcome, Reason reason, Mode mode) const;

	void (*const written_)(const uint32_t (&output)[8]);

	std::atomic<uint64_t> seen_ {0}, plain_ {0}, unwritten_ {0};
	std::atomic<int>      upscaled_ {0};
	FirstFew              tell_not_compressed_ {1}, tell_cut_ {20};

	mutable std::mutex mutex_; // over all below
	LogGate            gate_;
	Lasts              last_;
	float              projection_[16] {};
	bool               projection_new_ = false;
	uint64_t           matched_ = 0, missed_ = 0;
	Status             status_;
	int64_t            unwritten_since_ms_ = 0; // 0: the last one was written
	int                told_pack_          = -1;
	uint64_t           offset_unfit_       = 0; // the last packet whose motion offset was not the change of its jitter; 0: none
};

} // namespace Picture::Adapters::Pssr
