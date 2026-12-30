// The QSSR library as code in this process: loaded beside the title, started, and asked how much memory it wants.
//
// Sony's code runs here. It gets checked bytes (library.h), its imports from importTable.h and from Kyty's own functions, never from a module of the
// title, and the numbers it is called with are checked before. A crash in it is a crash of Kyty.
//
// Threads: whoever starts an upscaler, on that thread; one with too little stack is refused, as a thread of the title can be. One module at a time in the
// process. Its owner keeps it until the process ends once it has made GPU work: the GPU reads the library's shaders where they are.
// No line is logged here but the one that says what was loaded; every failure is a reason for the caller's.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/qssr/library.h"
#include "loader/privateModule.h"
#include "loader/symbolDatabase.h"

namespace Picture::Upscale::Qssr {

struct ContextNeed { // one block of memory for a context
	uint64_t    bytes = 0, alignment = 0;
	std::string error; // not empty: there are no numbers
};

struct WeightsLook {
	uint32_t    pieces = 0, found = 0; // of the network's weights: looked for, and seen in the context
	std::string error;                 // not empty: there was no look
};

class Module {
public:
	struct Loaded {
		std::unique_ptr<Module>  module; // null: `error` says why, and nothing of it is left
		std::string              error;
		std::vector<std::string> unanswered; // imports that nobody has and that this build may lack
	};
	// Loads it, runs its start function and its init. `kyty`: Kyty's own functions (Libs::InitAll), those of RuntimeLinker or a table of the caller's when
	// there is no title. The guest's memory (Libs::LibKernel::Memory) and the table of shaders (Libs::Graphics::ShaderInit, a part of the start of Graphics)
	// have to be there: init makes the library's shaders known. No GPU is needed.
	static Loaded Load(const CheckedLibrary& library, const Loader::SymbolDatabase& kyty);
	~Module();
	Module(const Module&)            = delete;
	Module& operator=(const Module&) = delete;

	// What a context takes. `color_space` and `profile` as in the game's own parameters (libs/mfsr2Parameters.h).
	[[nodiscard]] ContextNeed AskContextNeed(Size output, uint32_t color_space, uint32_t profile) const;

	// Whether the library makes a copy of its weights in the context, or can only read them where they are: makes a context in memory of Kyty's, looks for
	// pieces of them there, and gives both back. The processor alone does it.
	[[nodiscard]] WeightsLook LookForWeights(Size output, uint32_t color_space, uint32_t profile) const;

private:
	Module(std::unique_ptr<Loader::PrivateModule> code, uint64_t weights_at, uint64_t weights_bytes)
	    : code_(std::move(code)), weights_at_(weights_at), weights_bytes_(weights_bytes) {}
	std::string Begin(const std::string& build);

	std::unique_ptr<Loader::PrivateModule> code_;
	bool                                   answered_ = false; // importTable's answers are for this one
	const uint64_t                         weights_at_, weights_bytes_; // in the module
	uint64_t                               init_ = 0, context_size_ = 0, create_ = 0, release_ = 0; // its functions
};

} // namespace Picture::Upscale::Qssr
