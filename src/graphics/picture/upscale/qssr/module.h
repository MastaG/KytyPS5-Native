// The QSSR library as code in this process: loaded beside the title, started, asked how much memory it wants, and called for a context and its pictures.
//
// Sony's code runs here. It gets checked bytes (library.h), its imports from importTable.h and from Kyty's own functions, never from a module of the
// title, and the numbers it is called with are checked before. A crash in it is a crash of Kyty.
//
// Threads: whoever starts an upscaler, on that thread, and RECORD for Dispatch. It takes no lock of the title's loader: the module is in none of its lists, and
// Kyty's own functions are a table that does not change any more once a title runs. A thread with too little stack is refused, as one of the title's can be.
// One module at a time in the process, and one context. Its owner keeps it until the process ends once it has made GPU work: the GPU reads the library's shaders where they are.
// No line is logged here but the one that says what was loaded; every failure is a reason for the caller's.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/qssr/commandBuffers.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "loader/privateModule.h"
#include "loader/symbolDatabase.h"

namespace Picture::Upscale::Qssr {

inline constexpr uint32_t kColorSpaces = 2; // that a context can have: 0 and 1

struct ContextNeed { // one block of memory for a context
	uint64_t    bytes = 0, alignment = 0;
	std::string error; // not empty: there are no numbers
};

struct WeightsLook {
	uint32_t    pieces = 0, found = 0; // of the network's weights: looked for, and seen in the context
	std::string error;                 // not empty: there was no look
};

struct Dispatched {
	enum class Answer {
		Recorded,
		Refused, // this picture: nothing is lost, the next may be taken
		Broken,  // it did what is not expected of it: nobody should call it again
	};
	Answer      answer = Answer::Broken;
	std::string error; // empty when Recorded
};

class Module {
public:
	struct Loaded {
		std::unique_ptr<Module>  module; // null: `error` says why, and nothing of it is left
		std::string              error;
		std::vector<std::string> unanswered; // imports that nobody has: of a tested build those that it may lack, of another all functions
		bool                     passing = false; // null, and for no fault of the library's: another time it may load
	};
	// Loads it, runs its start function and its init. `kyty`: Kyty's own functions (Libs::InitAll), those of RuntimeLinker or a table of the caller's when
	// there is no title. The guest's memory (Libs::LibKernel::Memory) and the table of shaders (Libs::Graphics::ShaderInit, a part of the start of Graphics)
	// have to be there: init makes the library's shaders known. No GPU is needed.
	static Loaded Load(const CheckedLibrary& library, const Loader::SymbolDatabase& kyty);
	~Module();
	Module(const Module&)            = delete;
	Module& operator=(const Module&) = delete;

	// What a context takes. `color_space` and `profile` as in the game's own parameters (libs/mfsr2Parameters.h). `network`: what the network makes, which a filter of
	// the library's takes to `output` (ResizesItself); without it the network makes the output, and the plain calls are used.
	[[nodiscard]] ContextNeed AskContextNeed(Size output, uint32_t color_space, uint32_t profile, Size network = {}) const;
	// Whether this library has the calls for a `network` size.
	[[nodiscard]] bool ResizesItself() const { return context_size_more_ != 0 && create_more_ != 0; }

	// Makes a context in `bytes` at `at`, as AskContextNeed wants them and all zero. The processor alone does it. Null: `error` says why, and nobody has the memory.
	struct Made {
		void*       context = nullptr;
		std::string error;
	};
	[[nodiscard]] Made MakeContext(Size output, uint32_t color_space, uint32_t profile, uint64_t at, uint64_t bytes, Size network = {}) const;
	// The library lets go of it. Whatever comes of it (empty: all is well), nobody has the memory afterwards.
	[[nodiscard]] std::string EndContext(void* context) const;
	// The same without a call of the library, when it is Broken: a context has nothing but its memory.
	void ForgetContext() const;
	// The library writes the commands for one picture into `into`, an empty buffer. It looks at no image. The caller has seen to the stack (ThreadTrouble) and to
	// the parameters (inputs.h). No wait and no line of the log.
	[[nodiscard]] Dispatched Dispatch(void* context, CommandBuffer* into, const Libs::LibPsml::Mfsr2::DispatchParameters& picture) const;
	// Why the library cannot be called on this thread; empty: it can. The same for as long as the thread lives.
	[[nodiscard]] static std::string ThreadTrouble();

	// Where the GPU finds its shaders, their tables and its weights: whole pages.
	[[nodiscard]] const std::vector<Loader::PrivateModule::Range>& Data() const { return code_->Data(); }

	// Whether the library makes a copy of its weights in the context, or can only read them where they are: makes a context in memory of Kyty's, looks for
	// pieces of them there, and gives both back. The processor alone does it.
	[[nodiscard]] WeightsLook LookForWeights(Size output, uint32_t color_space, uint32_t profile) const;

private:
	Module(std::unique_ptr<Loader::PrivateModule> code, uint64_t weights_at, uint64_t weights_bytes)
	    : code_(std::move(code)), weights_at_(weights_at), weights_bytes_(weights_bytes) {}
	std::string Begin(const std::string& build, bool* passing);

	std::unique_ptr<Loader::PrivateModule> code_;
	bool                                   answered_ = false; // importTable's answers are for this one
	const uint64_t                         weights_at_, weights_bytes_; // in the module
	uint64_t                               init_ = 0, context_size_ = 0, create_ = 0, release_ = 0, dispatch_ = 0; // its functions
	uint64_t                               context_size_more_ = 0, create_more_ = 0; // the two that take a ContextExtension; 0: it has none
};

} // namespace Picture::Upscale::Qssr
