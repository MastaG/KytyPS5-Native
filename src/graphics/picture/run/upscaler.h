// The upscaler that runs or starts: which network, the room it needs, the images it is laid out for, its server (upscale/session.h), and the working
// memory that the game's own FSR 3 lends to the system meanwhile.
//
// Session, SharedImages, LentMemory and FitPolicy have locks of their own; the one here only hands a frame to the watch. RECORD asks for a start and never waits;
// the start's work runs on a thread that the session makes, which also writes what the images are and what the network was told (Images and the questions beside
// it). The watch, one more thread, reads what memory there is: for the upscaler that runs, and for one that waits to start again (memory/returnRule.h).
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/pressure.h"
#include "graphics/picture/memory/returnRule.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/late.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/inFrame.h"
#include "graphics/picture/upscale/networkSize.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/sharedImages.h"
#include "graphics/picture/upscale/upscalers.h"

namespace Picture::Run {

class Upscaler {
public:
	// `wake_worker`: there is something to stop; the frame worker, which does it, must run.
	Upscaler(Title& title, Choices& choices, Guides& guides, OwnPage& page, const Emulator& emulator, std::function<void()> wake_worker);
	Upscaler(const Upscaler&)            = delete;
	Upscaler& operator=(const Upscaler&) = delete;

	// ---- Its run ----
	Upscale::Session&                        Session() { return session_; }
	[[nodiscard]] const Upscale::Session&    Session() const { return session_; }
	[[nodiscard]] const Upscale::Pipelining& Pipelining() const { return pipelining_; }
	// RECORD: whether the upscaler takes a frame, and where none runs and one may, its start.
	Adapters::Admission Ask(const Adapters::CapturedFrame& frame, const Adapters::AdmissionFacts& facts);
	// RECORD, the frames' lock held, of a frame that it takes and that fits: whether its network is for the frame's size. False: it is built for it first
	// (upscale/networkSize.h), and this frame goes without.
	bool                ReadyFor(const Adapters::CapturedFrame& frame);
	void                AskStop() { session_.AskStop(); } // it goes once no frame of it is owed, and with it its memory
	void                BeginHistory() { history_begins_.store(true); } // the next frame builds on none before it
	bool                TakeHistoryBegins() { return history_begins_.exchange(false); }

	// ---- What it was made for ----
	struct Layout { // by role; kExposure unused. Written while the session starts and stops, by the thread that does it
		Adapters::Planes                                 region {};
		std::array<Gpu::Texture, Adapters::kResCount> image {}; // the server's, shared; or Kyty's, for one that works in the game's frame
		bool                                             output_as_target = false; // Upscale::ImageLayout's
	};
	// Nothing but while it runs or drains: the session's phase says when they are there (Upscale::Session::ImagesThere). RECORD holds the frames' lock while it
	// uses them, which the frame worker takes before it lets them go.
	[[nodiscard]] const Layout&             Images() const { return session_.ImagesThere() ? layout_ : kNoLayout; }
	[[nodiscard]] Adapters::UpscalerImages  ImagesForCommands() const { return {Images().region, Images().image}; }
	[[nodiscard]] uint32_t                  Flags() const { return flags_.load(std::memory_order_acquire); } // the network's creation flags; 0: none ran yet
	[[nodiscard]] Adapters::Composite::LastPass LastPass() const { return last_pass_.load(); } // the colours are this one's; None: none ran yet
	// The output of the packets it was set up for (Pssr::WrittenBy). Its own output image is smaller with an "Upscale to" below 4K, so packets are compared with this. At the game's last
	// pass: of the picture made there by one that works in the game's frame.
	[[nodiscard]] Size                      PacketOutput() const { return {packet_output_w_.load(), packet_output_h_.load()}; }
	// The numbers a server gets for this frame, whose extents are set (Adapters::SetExtents): in the sizes that are in the images.
	[[nodiscard]] Upscale::FrameNumbers NumbersOf(const Adapters::CapturedFrame& s) const;
	void     Sharpen(Upscale::FrameNumbers& n) const; // as the Sharpening row says for this game; "Game": as the game tells its own
	// RECORD, before a frame's work with the shared images goes into the game's commands, the frames' lock held; and where the GPU writes that it is through it.
	void                   UsesImages(Upscale::ImageWork work, uint64_t frame) { images_.Note(work, frame); }
	void                   TakeUseBack(Upscale::ImageWork work, uint64_t frame) { images_.TakeBack(work, frame); } // these commands were thrown away
	[[nodiscard]] uint64_t ImagesDoneAt(Upscale::ImageWork work, uint64_t frame) const { return images_.DoneAt(work, frame); }

	// ---- One that works in the game's own frame (upscale/inFrame.h) ----
	[[nodiscard]] Upscale::InFrame* InFrame() const { // null: none has been started
		auto* const* there = in_frame_.There();
		return there != nullptr ? *there : nullptr;
	}
	[[nodiscard]] bool ReadsSceneInPlace() const { return Upscale::Of(session_.Now().kind).server == Upscale::Server::InFrame; } // it has no colour image of Kyty's
	bool               MadeInFrame(const Adapters::CapturedFrame& s); // RECORD, of a packet. False: it has to start again for this one
	// RECORD, of each packet: whether the game has rendered no larger than "Upscale to" for long enough after it was larger. True: what runs has been told to stop, and
	// the next start makes that size.
	bool               OutputFreed(const Adapters::CapturedFrame& s);
	// The one that runs takes pictures of any render size up to what it makes: on the packets' route its context is for the output alone, for a game may change its
	// render size from one picture to the next. At the last pass it has images of Kyty's, which are for one size. Where the render size has kept it from "Upscale to"
	// (KeepsOutput), another may allow that.
	[[nodiscard]] bool TakesAnyRenderSize() const { return ReadsSceneInPlace() && title_.PssrSession() && !output_kept_.load(); }
	void               CalledInFrame(Size picture) { made_lines_ = static_cast<int>(picture.h); } // one that it made is in the game's commands
	void               GameWillEnd(); // run/start.h, as the next three
	void               GameEnds();
	void               EndsWithTheGpuIdle();
	void               GameEndedWithTheGpuIdle();

	// The shared images, and with them every server's context, take the job's size; with KYTY_UPSCALER_FIT=0 the largest a title of its kind
	// reaches. Measured without a game (native_fsr3_bench, 2026-12-12), a 2560x1440 job: FSR 3.1.6 (Kyty) 706 -> 334 MiB, HLX FSR 4 677 -> 477.
	[[nodiscard]] bool Fits() const { return fit_.On(); }
	void               Fitted() { fit_.Fitted(); }
	void               TooSmallFor(const Adapters::FrameFit::TooSmall& frame); // for a frame; it may start again with larger images

	// ---- Memory ----
	// What an upscaler takes at these heights: by image-options.json, "memory", or by what it took when it last ran here. -1: not known.
	[[nodiscard]] long NeedMiB(Control::UpscalerKind upscaler, int render_h, int output_h) const;
	[[nodiscard]] int  TableMiB(Control::UpscalerKind upscaler, int render_h, int output_h) const; // the former alone
	// Whether it fits beside the title. `given_back`: what goes back before it starts. Reads /proc.
	Memory::Room       RoomFor(Control::UpscalerKind upscaler, int render_h, int output_h, long given_back) const;
	[[nodiscard]] long         HoldsMiB() const { return Upscale::IsUp(session_.Now()) ? holds_mib_.load() : 0; } // the one that runs, as its start asked for it
	[[nodiscard]] Memory::Took LastTook(Control::UpscalerKind upscaler) const { return took_[static_cast<size_t>(upscaler)].load(); }
	// Whether `run`, the session's now, waits and starts by itself: for memory (Machine::no_room; never without the guard), or, where it was late, for a while
	// (LookForItsReturn).
	[[nodiscard]] static bool WaitsForRoom(const Upscale::Machine& run) { return run.phase == Upscale::Phase::Waiting; }
	// Whether it waits so and may start again within seconds (memory/order.h).
	[[nodiscard]] bool ComesSoon(const Upscale::Machine& run) const {
		return WaitsForRoom(run) && soon_.load(std::memory_order_acquire) == run.generation && choices_.Upscales();
	}
	// Whether its start waits for what frame generation holds, which makes the room it needs.
	[[nodiscard]] bool TakesRoom(const Upscale::Machine& run) const {
		return run.phase == Upscale::Phase::Starting && takes_.load(std::memory_order_acquire) == run.generation;
	}
	Memory::LentMemory&                     GameMemory() { return game_memory_; }
	[[nodiscard]] const Memory::LentMemory& GameMemory() const { return game_memory_; }
	void                                    GiveGameMemoryBack(); // on a thread of its own, unless an upscaler of Kyty's is chosen again
	[[nodiscard]] const Gpu::OwnedBuffer&   Staging() const { return staging_; } // linear images of the diagnostic modes', and of dumps

	// ---- The frame worker ----
	void Served(const Adapters::CapturedFrame& frame, Size picture, float gpu_ms); // `picture`: what it was told to make
	void ImagesGone();

	// ---- What the player is told ----
	[[nodiscard]] float LastMs() const { return last_ms_.load(); } // of the last frame, on the GPU
	[[nodiscard]] int   MadeLines() const { return made_lines_.load(); } // the height of the last picture it made; 0: this run has made none, or none runs
	[[nodiscard]] bool  SizeMoves() const { return sizes_.InVain() && Upscale::Of(session_.Now().kind).per_size; } // too fast for a network that is for one size
	[[nodiscard]] std::string TierNote() const { return tier_.Note(); } // which shader set FSR 4 took (Upscale::TierNote)

private:
	[[nodiscard]] Upscale::Kind        Chosen() const;
	uint32_t                           CreateFlags(uint32_t packet_flags);
	[[nodiscard]] Size                 PacketRender(const Adapters::CapturedFrame& s) const;
	[[nodiscard]] Upscale::LayoutFacts FactsOf(const Adapters::CapturedFrame& s) const;
	void                               LogLayout(const Upscale::LayoutFacts& facts, const Upscale::Fit& fit, const Upscale::ImageLayout& layout);
	struct Lines { // of the images that a start for this frame lays out: what its memory is counted by
		int render = 0, output = 0;
	};
	[[nodiscard]] Lines                LinesFor(const Adapters::CapturedFrame& s) const;
	bool                               MakeRoom(const Adapters::CapturedFrame& s);
	void                               TakeAsked(const Adapters::CapturedFrame& s, uint64_t bytes);
	void                               WatchFrom(const Adapters::CapturedFrame& s);
	void                               Watch();
	bool                               Look();
	void                               LookAtTheRun(const Upscale::Machine& run);
	bool                               LookForItsReturn(const Upscale::Machine& run);
	void                               BroughtBack(long mib, bool short_of_memory);
	[[nodiscard]] bool                 GameMemoryFits() const;
	bool                               SetUp(const Adapters::CapturedFrame& s);
	bool                               SetUpInFrame(const Adapters::CapturedFrame& s);
	[[nodiscard]] bool                 KeepsOutput(const Adapters::CapturedFrame& s, Size makes) const;
	bool                               SetUpAtLastPass(const Adapters::CapturedFrame& s);
	[[nodiscard]] uint64_t             LastPassBytes() const;
	bool                               MakeLastPassImages();
	void                               TakeLayout(const Upscale::ImageLayout& layout);
	[[nodiscard]] Upscale::FrameNumbers TrialOf(Adapters::CapturedFrame s) const;
	bool                               SetUpStaging(uint64_t bytes);

	Title&          title_;
	Choices&        choices_;
	Guides&         guides_;
	OwnPage&        page_;
	const Emulator& emulator_;

	std::atomic<bool>  output_kept_told_ {false};
	std::atomic<bool>  history_begins_ {true};
	std::atomic<float> last_ms_ {0.0f};
	std::atomic<int>   made_lines_ {0};

	std::atomic<Adapters::Composite::LastPass> last_pass_ {Adapters::Composite::LastPass::None};
	std::atomic<uint32_t>                      packet_output_w_ {0}, packet_output_h_ {0};
	std::atomic<uint32_t>                      flags_ {0};
	std::atomic<uint32_t>                      color_space_ {0}; // of the context of one that works in the game's frame
	// Of the same one: the size below the output that it was started for ("Upscale to"; all 0: the output itself), and whether the render size has kept it from that.
	std::atomic<Size>                          in_frame_makes_ {};
	std::atomic<bool>                          output_kept_ {false};
	double                                     small_since_ = 0; // RECORD's (OutputFreed); 0: the last picture was larger, or nothing keeps the output
	struct InFrameAsked { // what it has asked for at its last start, and for which picture. All 0: it has not said yet
		uint16_t render, output;
		int32_t  mib;
	};
	std::atomic<InFrameAsked>                  in_frame_asked_ {};
	std::atomic<bool>                          game_ends_ {false};
	std::atomic<double>                        asked_to_end_ {0}; // when GameWillEnd was called first
	Late<Upscale::InFrame* const>              in_frame_;
	Gpu::OwnedBuffer                           staging_;
	Layout                                     layout_;
	static const Layout                        kNoLayout;

	const Upscale::Pipelining pipelining_;
	Upscale::SharedImages     images_;
	Upscale::Fsr31::Host      fsr31_;
	Upscale::TierNote         tier_;
	Upscale::Session          session_;
	Upscale::FitPolicy        fit_;
	Upscale::SizeChanges      sizes_; // RECORD's
	Memory::LentMemory        game_memory_;
	struct {
		Control::UpscalerKind upscaler = Control::UpscalerKind::Game;
		long                  mib      = -1;
	} counted_; // what the table says of the present run. Its start writes it, its end reads it
	std::array<std::atomic<Memory::Took>, static_cast<size_t>(Control::UpscalerKind::Count)> took_ {}; // the last run of each
	std::atomic<long>         holds_mib_ {0}; // of the last start that there was room for
	std::atomic<uint32_t>     takes_ {0}; // the run (Machine::generation) for whose start frame generation gives way
	std::atomic<uint32_t>     soon_ {0};  // the run whose wait is in its last seconds; 0: none
	struct Watched {
		Adapters::CapturedFrame frame; // that asked for the last start: the next one is counted for the like
		uint32_t                run  = 0;
		Upscale::Kind           kind = Upscale::Kind::Game;
		Memory::SecondPressure  pressure;                               // of this run
		Memory::ReturnRule      back {Memory::ReturnRule::kUpscaler}; // of all runs of this upscaler
		Memory::ReturnRule      late {Memory::ReturnRule::kUpscaler}; // the same for those that ended because they were late: time alone
		bool                    lost = false;                           // the rule knows that this run is
		double                  told = 0;                               // the last log line of its wait
	};
	Watched                                watched_; // the watch's own thread's
	std::once_flag                         watch_started_;
	std::mutex                             watch_mutex_; // for the next
	std::condition_variable                watch_wakes_;
	std::optional<Adapters::CapturedFrame> begins_; // a start has just begun, for this frame
};

} // namespace Picture::Run
