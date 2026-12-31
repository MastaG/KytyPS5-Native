#include "graphics/picture/upscale/qssr/check.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "graphics/picture/upscale/qssr/dispatchLook.h"
#include "graphics/picture/upscale/qssr/module.h"

namespace Picture::Upscale::Qssr {
namespace {

constexpr Size     kOutputs[]  = {{1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}}; // those of "Upscale to"
constexpr Size     kFull       = {3840, 2160}, kNetworks[] = {{1920, 1080}, {2560, 1440}, {3200, 1800}}; // where the library resizes itself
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

// Its own resizing: the memory, each size with its line, and the look. False: the host does without it.
bool LookAtItsResizing(const Module& module, Gpu::CallWalk walk, std::FILE* out) {
	for (const Size network: kNetworks) {
		const ContextNeed need = module.AskContextNeed(kFull, kColorSpace, kProfile, network);
		const std::string what = "context for 3840x2160 from " + std::to_string(network.w) + "x" + std::to_string(network.h);
		if (!need.error.empty()) return Failed(out, what.c_str(), need.error) == 0;
		std::fprintf(out, "%s: %llu bytes (%.1f MiB)\n", what.c_str(), static_cast<unsigned long long>(need.bytes), static_cast<double>(need.bytes) / static_cast<double>(kMiB));
	}
	return LookAtResizing(module, kFull, kNetworks, walk, out);
}

bool SayWeights(const Module& module, const KnownBuild& build, std::FILE* out) {
	if (!build.tested) return std::fprintf(out, "weights: Kyty does not know where this build has them\n") > 0;
	const WeightsLook look = module.LookForWeights(kOutputs[0], kColorSpace, kProfile);
	if (!look.error.empty()) return Failed(out, "weights", look.error) == 0;
	std::fprintf(out, "weights: read in place: %s (%u of %u pieces are in a context as well)\n", look.found == 0 ? "yes" : "no, the library copies them", look.found,
	             look.pieces);
	return true;
}

} // namespace

std::string WhyNoAnswer(std::string_view written) {
	constexpr std::string_view kFailed = "failed: ", kSkipped = "skipped: ", kEnded[] = {"--- Error ---", "--- Fatal Error ---"}; // (Failed above, run/qssr/start.cpp, common/assert.cpp)
	constexpr size_t           kMost   = 160;
	std::string why;
	for (bool ended = false; !written.empty();) {
		const std::string_view line = written.substr(0, written.find('\n'));
		written.remove_prefix(std::min(line.size() + 1, written.size()));
		if (ended) {
			why = line;
		} else if (line.starts_with(kSkipped)) {
			why = line.substr(kSkipped.size());
		} else if (const size_t at = line.find(kFailed); at != std::string_view::npos && (at == 0 || line.substr(0, at).ends_with(": "))) {
			why = std::string(line.substr(0, at)) + std::string(line.substr(at + kFailed.size()));
		}
		ended = std::ranges::find(kEnded, line) != std::end(kEnded);
	}
	if (why.size() > kMost) why.resize(kMost);
	for (char& c: why) {
		if (c == '"' || c == '\\') c = '\'';
		if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) c = ' ';
	}
	return why;
}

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

int Check(const Store& store, const Loader::SymbolDatabase& functions, Gpu::CallWalk walk, const char* kyty, std::FILE* out, bool missing) {
	const Loaded copy = store.Load();
	if (copy.state == Loaded::State::NoCopy) {
		std::fprintf(out, "skipped: no copy\n");
		return 0;
	}
	if (!copy.library) return Failed(out, "library", copy.reason);
	const KnownBuild& build = copy.library->build;
	std::fprintf(out, "library: %s, checksum %s%s\n", build.build_text.empty() ? "without a name" : build.build_text.c_str(), build.checksum.c_str(),
	             build.tested ? "" : ", not tested with Kyty");
	if (!copy.reason.empty()) std::fprintf(out, "passed over: %s\n", copy.reason.c_str());

	Module::Loaded loaded = Module::Load(*copy.library, functions);
	if (loaded.module == nullptr) {
		// Of a tested build it is not the library's fault, and the next look can do better. Of another it is the answer, unless this process lacked something.
		if (!build.tested && !loaded.passing) {
			if (const auto error = store.KeepContextSizes(build.checksum, {kColorSpace, kProfile, kyty, {}}); !error.empty()) return Failed(out, "answers in state.json", error);
		}
		return Failed(out, "start", loaded.error);
	}
	std::fprintf(out, "start: done\nunanswered imports: %zu, %s%s", loaded.unanswered.size(), build.tested ? "all allowed for this build" : "none of which it may call",
	             loaded.unanswered.empty() ? "" : ":");
	for (const std::string& code: loaded.unanswered) std::fprintf(out, " %s", code.c_str());
	std::fprintf(out, "\n");

	const auto kept = [&](const std::string& error) { // whether the answers are in state.json
		loaded.module.reset();
		std::fprintf(out, "end: done\n");
		if (!error.empty()) return Failed(out, "answers in state.json", error) == 0;
		std::fprintf(out, "answers in state.json: kept\n");
		return true;
	};
	const auto resizing = [&](bool may) { // its line, and whether nothing is wrong
		const bool can = may && loaded.module->ResizesItself(), yes = can && LookAtItsResizing(*loaded.module, walk, out);
		std::fprintf(out, "its own resizing: %s\n", yes ? "yes" : can ? "no" : may ? "it lacks the functions for that" : "not looked at");
		return std::pair {yes ? kResizeRule : 0u, yes == can};
	};
	if (missing && copy.dispatch_rule == kDispatchRule) {
		const auto [rule, well] = resizing(true);
		return kept(store.KeepResizeRule(build.checksum, kyty, rule)) && well ? 0 : 1;
	}

	ContextSizes answers {kColorSpace, kProfile, kyty, {}};
	const bool   asked = AskSizes(*loaded.module, out, &answers.sizes), looked = SayWeights(*loaded.module, build, out);
	const bool as_it_should = LookAtDispatch(*loaded.module, kOutputs, walk, out);
	answers.dispatch_rule   = as_it_should ? kDispatchRule : 0;
	const auto [rule, well] = resizing(as_it_should); // (what the plain calls get wrong these would too)
	answers.resize_rule     = rule;
	// (a no is kept too: an earlier yes would let it run)
	return kept(store.KeepContextSizes(build.checksum, answers)) && asked && looked && as_it_should && well ? 0 : 1;
}

} // namespace Picture::Upscale::Qssr
