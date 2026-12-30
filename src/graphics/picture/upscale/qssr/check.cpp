#include "graphics/picture/upscale/qssr/check.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "graphics/picture/upscale/qssr/dispatchLook.h"
#include "graphics/picture/upscale/qssr/module.h"

namespace Picture::Upscale::Qssr {
namespace {

constexpr Size     kOutputs[]  = {{1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}}; // those of "Upscale to"
constexpr uint32_t kColorSpace = 0, kProfile = 0;

int Failed(std::FILE* out, const char* what, const std::string& why) {
	std::fprintf(out, "%s: failed: %s\n", what, why.c_str());
	return 1;
}

// The sizes, each with its line. False: one could not be had.
bool AskSizes(const Module& module, std::FILE* out, std::vector<ContextSize>* sizes) {
	for (const Size output: kOutputs) {
		const ContextNeed need = module.AskContextNeed(output, kColorSpace, kProfile);
		const std::string what = "context for " + std::to_string(output.w) + "x" + std::to_string(output.h);
		if (!need.error.empty()) {
			Failed(out, what.c_str(), need.error);
			continue;
		}
		std::fprintf(out, "%s: %llu bytes (%.1f MiB), alignment %llu, one block\n", what.c_str(), static_cast<unsigned long long>(need.bytes),
		             static_cast<double>(need.bytes) / static_cast<double>(kMiB), static_cast<unsigned long long>(need.alignment));
		sizes->push_back({output, need.bytes});
	}
	return sizes->size() == std::size(kOutputs);
}

bool SayWeights(const Module& module, std::FILE* out) {
	const WeightsLook look = module.LookForWeights(kOutputs[0], kColorSpace, kProfile);
	if (!look.error.empty()) return Failed(out, "weights", look.error) == 0;
	std::fprintf(out, "weights: read in place: %s (%u of %u pieces are in a context as well)\n", look.found == 0 ? "yes" : "no, the library copies them", look.found,
	             look.pieces);
	return true;
}

} // namespace

const char* Name(Taken::Step step) {
	switch (step) {
		case Taken::Step::Stored: return "stored";
		case Taken::Step::AlreadyThere: return "already there";
		case Taken::Step::NotThere: return "not in this game";
		case Taken::Step::Refused: return "refused";
		case Taken::Step::Outranked: return "not needed";
		case Taken::Step::Failed: break;
	}
	return "failed";
}

int Check(const Store& store, const Loader::SymbolDatabase& functions, Gpu::CallWalk walk, const char* kyty, std::FILE* out) {
	const Loaded copy = store.Load();
	if (copy.state == Loaded::State::NoCopy) {
		std::fprintf(out, "skipped: no copy\n");
		return 0;
	}
	if (!copy.library) return Failed(out, "library", copy.reason);
	const KnownBuild& build = copy.library->build;
	std::fprintf(out, "library: %s, checksum %s\n", build.build_text.c_str(), build.checksum.c_str());
	if (!copy.reason.empty()) std::fprintf(out, "passed over: %s\n", copy.reason.c_str());

	Module::Loaded loaded = Module::Load(*copy.library, functions);
	if (loaded.module == nullptr) return Failed(out, "start", loaded.error);
	std::fprintf(out, "start: done\nunanswered imports: %zu, all allowed for this build%s", loaded.unanswered.size(), loaded.unanswered.empty() ? "" : ":");
	for (const std::string& code: loaded.unanswered) std::fprintf(out, " %s", code.c_str());
	std::fprintf(out, "\n");

	ContextSizes answers {kColorSpace, kProfile, kyty, {}};
	const bool   asked = AskSizes(*loaded.module, out, &answers.sizes), looked = SayWeights(*loaded.module, out);
	const bool as_it_should = LookAtDispatch(*loaded.module, kOutputs, walk, out);
	answers.dispatch_rule   = as_it_should ? kDispatchRule : 0;
	loaded.module.reset();
	std::fprintf(out, "end: done\n");
	// (a no is kept too: an earlier yes would let it run)
	if (const std::string error = store.KeepContextSizes(build.checksum, answers); !error.empty()) return Failed(out, "answers in state.json", error);
	std::fprintf(out, "answers in state.json: kept\n");
	return asked && looked && as_it_should ? 0 : 1;
}

} // namespace Picture::Upscale::Qssr
