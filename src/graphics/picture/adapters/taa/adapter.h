// Finds the frames of a game that upscales or smooths with a TAA of its own: recognises the pass among all others by its code, reads its images
// and numbers where the title's profile says, and gives them as one CapturedFrame, or says why not. It replaces nothing itself.
//
// Two passes can follow the TAA proper: one that converts what it wrote into the picture the game goes on with (that is then where the
// upscaler's result has to go), and, for a TAA that is a draw, the first one that reads it.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/taa/depthDonor.h"
#include "graphics/picture/adapters/taa/diagnostics.h"
#include "graphics/picture/adapters/taa/jitter.h"
#include "graphics/picture/adapters/taa/numbers.h"
#include "graphics/picture/adapters/taa/outputPick.h"
#include "graphics/picture/adapters/taa/rasterTaa.h"
#include "graphics/picture/adapters/taa/run.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters::Taa {
using Facts::ExactInputs;

// One for the process. Its calls come from the threads that translate the game's commands: it never waits for guest memory.
class Adapter {
public:
	struct Options {
		Size                 jitter_measured_at {1920, 1080}; // the render size of a calibration that measured the jitter in the picture
		bool                 log_shaders = false;             // the hash of every shader that is not known yet
		Diagnostics::Options diagnostics;
		void (*began)(uint64_t packet) = nullptr; // told at each dispatch of the TAA, whatever comes of it (not for a TAA that is a draw: the translator sees that)
	};
	// `title` and `calibrator` outlive this object. A title without a TAA: no pass is one.
	Adapter(const Facts::TitleProfile& title, const Options& options, Calibration::Calibrator& calibrator);

	enum class Role : uint8_t { Other, Taa, Converter, Reader };
	Role RoleOf(uint64_t shader);

	// ---- every dispatch, and the draw that reads a TAA's draw ----
	struct Found { // at most one of them: most passes are neither
		std::optional<Run>      run;       // the TAA itself, counted
		std::optional<Resource> converted; // the converter: the picture it writes, which from now on counts as the TAA's output
	};
	Found Recognise(const Pass&);
	bool  Indirect(uint64_t shader, bool compute_ring); // a dispatch whose size the GPU decides: counted and told only. True: it is the TAA

	// ---- a run of the TAA ----
	// How the frame will be used, looked up once for the run.
	struct Route {
		const ExactInputs* exact          = nullptr; // not null: only a frame that has all of this is taken
		uint32_t           creation_flags = 0;       // of the upscaler that runs (upscale/convention.h); 0: none does yet
	};
	struct Captured {
		std::optional<CapturedFrame> frame; // all but its id
		std::string                  refused; // why there is none
		Size                         render;  // what the run works at, taken or not; 0 x 0: its colour image could not be read
	};
	Captured Capture(const Run&, const Route&);
	void     Taken(const Run&, const CapturedFrame&); // the frame has its id and goes on

	// ---- what other parts ask ----
	[[nodiscard]] bool     OutputKnown() const { return taa_.images.outputs.size() != 2 || outputs_.Decided(); }
	[[nodiscard]] bool     JitterRefused() const { return jitter_guard_.Lasting(); } // for so long that the player is told
	void                   JitterRoundBegins(Facts::JitterSteps);
	[[nodiscard]] uint64_t Runs() const;
	void                   CompositeReused() { Count(Counter::CompositeReused); } // the last pass took the frame before's table
	DepthDonor&            Depth() { return depth_; }
	RasterTaa&             Raster() { return raster_; }

private:
	enum class Counter : size_t { DirectGraphics, DirectCompute, IndirectGraphics, IndirectCompute, Captured, Unread, InputsReused, JitterPredicted, CompositeReused, Count };
	void                   Count(Counter c) { counters_[static_cast<size_t>(c)].fetch_add(1, std::memory_order_relaxed); }
	[[nodiscard]] uint64_t Counted(Counter c) const { return counters_[static_cast<size_t>(c)].load(std::memory_order_relaxed); }
	void                   LogCounters();

	Role                                  Classify(uint64_t shader, uint64_t hash) const;
	std::optional<Run>                    RunOfDraw(const Pass& reader);
	std::optional<Resource>               Converted(const Pass&);
	[[nodiscard]] const Gpu::Path&        OutputPath() const;
	void                                  ObserveOutputs(const UserData&);
	bool                                  ReadImage(const Run&, unsigned which, CapturedFrame*);
	bool                                  ReadImages(const Run&, CapturedFrame*, std::string* refused);
	bool                                  TakeLastImages(CapturedFrame*);
	void                                  KeepImages(const CapturedFrame&);
	bool                                  TakeConverted(CapturedFrame*);
	void                                  ReadMask(const Run&, const ExactInputs&, CapturedFrame*) const;
	bool                                  ReadNumbers(const Run&, const Calibration::Findings*, CapturedFrame*);
	[[nodiscard]] std::optional<Jitter>   KnownJitter(const Run&, std::optional<Jitter> read, const auto& in_pixels);
	bool                                  IsExact(const Run&, const ExactInputs&, const Calibration::Findings*, const CapturedFrame&);
	void                                  FillTiming(CapturedFrame*);
	void                                  FillCamera(const Run&, const Route&, const Calibration::Findings*, CapturedFrame*) const;

	const Facts::TitleProfile&                                          title_;
	const Facts::Taa&                                                   taa_; // title_'s
	const Options                                                       options_;
	Calibration::Calibrator&                                            calibrator_;
	Gpu::ShaderClasses<Role>                                            roles_ {16384};
	DepthDonor                                                          depth_;
	RasterTaa                                                           raster_;
	OutputPick                                                          outputs_;
	JitterSequence                                                      jitter_;
	CalculatedJitter                                                    calculated_;
	JitterGuard                                                         jitter_guard_;
	Diagnostics                                                         diagnostics_;
	std::array<std::atomic<uint64_t>, static_cast<size_t>(Counter::Count)> counters_ {};
	std::atomic<double>                                                 counters_logged_ {0};
	std::atomic<unsigned>                                               inexact_told_ {0};

	std::mutex mutex_; // over the rest
	double     last_run_ = 0; // when; 0: none yet
	// The images of the last run that could be read: a game that keeps its render targets reads the same ones each frame.
	std::optional<std::array<Resource, 4>> last_images_;
	double                                 last_images_time_ = 0;
	std::optional<Resource>                converted_;
};

} // namespace Picture::Adapters::Taa
