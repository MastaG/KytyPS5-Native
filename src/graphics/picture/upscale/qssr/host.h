// QSSR beside a running title: the one object that has the library, its context and its command buffers.
//
// It upscales in the title's own frame. For each picture the library writes a buffer of commands here, and whoever translates the title's commands calls that
// buffer in the place of the title's own upscaling. The host knows neither the translator nor the title: it is asked, and answers with an address or a reason.
//
//   Off --Start--> Starting --> Running --Stop--> Stopping --(no picture owed)--> Off
//                     | refused: Off      \--(the library did what it should not)--> Broken --Stop--> ... Off, and no Start in this process again
//
// What a picture's commands need is in its buffer: the numbers of the picture lie there and not where the GPU looks in the context, so any number of recorded
// buffers may wait for the GPU, in the order in which they were recorded. That is the library's doing: `kyty_emulator --qssr-check` looks whether it holds
// (dispatchLook.h), the store keeps the answer, and there is no start with a copy for which it is not a yes by the rule of today. The history is in the context's images, written by the GPU alone. Hence:
//   - a buffer that the GPU has not run may be called again as it is (Record with the same frame);
//   - after a picture that never ran, or that was refused, the next one begins a new history.
//
// Threads: as inFrame.h says. There is no lock: a picture is owed from before the host looks whether it still runs until Passed, and Stop gives nothing back while
// one is owed.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "graphics/picture/upscale/inFrame.h"
#include "graphics/picture/upscale/qssr/block.h"
#include "graphics/picture/upscale/qssr/commandBuffers.h"
#include "graphics/picture/upscale/qssr/inputs.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "graphics/picture/upscale/qssr/module.h"

namespace Picture::Upscale::Qssr {

class Host final: public InFrame {
public:
	enum class Phase : uint8_t { Off, Starting, Running, Stopping, Broken };

	// `functions`: Kyty's own (Module::Load). `title`: for the mark of the run. `memory`: For::Gpu but in tests. All three stay as long as the host.
	Host(Store store, const Loader::SymbolDatabase& functions, std::string title, Block::For memory = Block::For::Gpu)
	    : store_(std::move(store)), functions_(functions), title_(std::move(title)), for_whom_(memory) {}
	~Host(); // the GPU is through with everything: in tests. A title's host is never destroyed, for the GPU may still read the library

	// Loads the library the first time, and makes a context. Not before the title has begun to draw: the library takes a version of the graphics library, and
	// the title's own comes first. Of a start that fails nothing is left but the library, if it was loaded.
	[[nodiscard]] std::string Start(const Ask& ask, const std::function<std::string(uint64_t bytes)>& room) override;
	// About 0.05 ms.
	[[nodiscard]] Recorded Record(const Inputs& in, uint64_t frame, bool reset) override;
	void                   Passed(uint64_t frame, bool ran) override;
	// When all is given back but the library, the run's mark is gone.
	[[nodiscard]] bool         Stop() override;
	void                       EndsWithTheGpuIdle() override { ClearMark(); }
	[[nodiscard]] const Reach& MayTouch() const override { return reach_; }

	[[nodiscard]] Phase    Now() const { return phase_.load(); }
	[[nodiscard]] uint32_t Owed() const { return buffers_.Owed(); }

private:
	std::string Begin(const Ask& ask, const std::function<std::string(uint64_t bytes)>& room);
	std::string LoadLibrary();
	std::string MakeContext(const Ask& ask, const std::function<std::string(uint64_t bytes)>& room);
	Recorded    RecordInto(CommandBuffers::Buffer* buffer, const Inputs& in, bool reset);
	Recorded    Ready(const CommandBuffers::Buffer& buffer) const;
	void        LetGo();
	void        ClearMark();

	const Store                   store_;
	const Loader::SymbolDatabase& functions_;
	const std::string             title_;
	const Block::For              for_whom_;

	std::atomic<Phase> phase_ {Phase::Off};
	std::atomic<bool>  marked_ {false}; // the mark on the disk is this run's

	// Made by Start before the phase is Running, taken away by Stop when nothing is owed; nobody changes them between.
	std::unique_ptr<Module> module_;
	std::unique_ptr<Block>  memory_; // the context, and behind it the commands
	uint64_t                commands_ = 0;
	void*                   context_  = nullptr;
	Size                    output_;
	Reach                   reach_;

	// RECORD's.
	CommandBuffers    buffers_; // (its owners' numbers: any thread)
	std::string       broken_;  // written before the phase becomes Broken, never changed after it
	std::thread::id   thread_;  // the last one that was looked at, and what was found
	std::string       thread_trouble_;
	std::atomic<bool> new_history_ {true}; // the next picture begins one: a picture of the last history is missing
};

} // namespace Picture::Upscale::Qssr
