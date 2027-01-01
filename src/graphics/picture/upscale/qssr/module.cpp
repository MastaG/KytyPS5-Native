#include "graphics/picture/upscale/qssr/module.h"

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstdio>
#include <cstring>
#include <span>
#include <utility>

#include "common/abi.h"
#include "common/fpEnv.h"
#include "common/platform/sysDbg.h"
#include "graphics/picture/upscale/qssr/block.h"
#include "graphics/picture/upscale/qssr/importTable.h"
#include "graphics/picture/upscale/qssr/inputs.h"
#include "libs/mfsr2Parameters.h"

namespace Picture::Upscale::Qssr {
namespace {
using Libs::LibPsml::Mfsr2::ContextExtension;
using Libs::LibPsml::Mfsr2::ContextParameters;
using Libs::LibPsml::Mfsr2::DispatchParameters;

// Of the library's exports, the plain calls; they are called as the game that brings it calls them.
constexpr const char* kInit        = "qK6Ll0jePDs";
constexpr const char* kContextSize = "+f2lu7RLR8w";
constexpr const char* kCreate      = "TYJO30eBgDU";
constexpr const char* kRelease     = "SRRwSchoJ8Q";
constexpr const char* kDispatch    = "PZazHznDmRk";
// Two of the longer ones, which no game that Kyty knows calls. A context that they make takes the plain dispatch.
constexpr const char* kContextSizeMore = "uRTsFXYzZDM";
constexpr const char* kCreateMore      = "BUEzu5r4sfE";

constexpr uint64_t kStackNeeded  = 256u << 10; // (the size query takes about 44 KiB)
constexpr uint64_t kMostContext  = 1ull << 30; // an answer above it is none: the memory that contexts come from ends there

// The settings under which the title's code runs, for as long as this lives.
class GuestNumbers {
public:
	GuestNumbers() { Common::WriteFpEnv(Common::GuestFpEnv); }
	~GuestNumbers() { Common::WriteFpEnv(before_); }
	GuestNumbers(const GuestNumbers&)            = delete;
	GuestNumbers& operator=(const GuestNumbers&) = delete;

private:
	const Common::FpEnv before_ = Common::ReadFpEnv();
};

std::string Code(int code) {
	char text[16];
	std::snprintf(text, sizeof(text), "0x%x", static_cast<uint32_t>(code));
	return text;
}
// What the library's answer means.
std::string Meaning(int code) {
	const char* what = nullptr;
	switch (static_cast<uint32_t>(code)) {
		case 0x8a8a0001u: what = "it was not started"; break;
		case 0x8a8a0003u: what = "it does not know this profile"; break;
		case 0x8a8a0008u: what = "it has too little room"; break;
		case 0x8a8a000au: what = "an image is missing"; break;
		case 0x8a8a000bu: what = "an image does not suit it"; break;
		case 0x8a8a000du: what = "a value is out of its range"; break;
		case 0x8a8a000eu: what = "it cannot use this render size"; break;
		case 0x8a8a0013u: what = "it cannot make a picture of this size"; break;
		case 0x8a8a0016u: what = "it does not work in PS5 Pro mode"; break; // (of a picture: motion at output size, which Inputs cannot ask for)
		default: break;
	}
	return what != nullptr ? std::string(what) + " (" + Code(code) + ")" : "it answered " + Code(code);
}
std::string Joined(const std::vector<std::string>& parts) {
	std::string all;
	for (const std::string& p: parts) all += (all.empty() ? "" : "; ") + p;
	return all;
}

ContextParameters ParametersOf(Size output, uint32_t color_space, uint32_t profile) {
	ContextParameters p {};
	p.profile     = profile;
	p.width       = static_cast<uint16_t>(output.w);
	p.height      = static_cast<uint16_t>(output.h);
	p.color_space = color_space;
	return p;
}

// The plain calls' values, but for the size of the network.
ContextExtension ExtensionOf(Size network) {
	ContextExtension e = ContextExtension::Plain();
	e.network_width    = static_cast<uint16_t>(network.w);
	e.network_height   = static_cast<uint16_t>(network.h);
	return e;
}

using Bytes = std::span<const uint8_t>;

// Pieces from all over the weights, and how many of them are somewhere in `where`. The library may write some in another order or scaled, so not every piece of
// a copy is found; of what is no copy none is.
WeightsLook Look(Bytes weights, Bytes where) {
	constexpr size_t kPieces = 32, kBytes = 64;
	WeightsLook      look;
	for (size_t i = 0; i < kPieces && weights.size() >= kPieces * kBytes; i++) {
		const Bytes      piece = weights.subspan(weights.size() / kPieces * i, kBytes);
		std::bitset<256> values;
		for (const uint8_t b: piece) values.set(b);
		if (values.count() < 16) continue; // (zeros, say, are everywhere)
		look.pieces++;
		if (memmem(where.data(), where.size(), piece.data(), piece.size()) != nullptr) look.found++;
	}
	if (look.pieces == 0) look.error = "Kyty's table names no weights in it";
	return look;
}

} // namespace

Module::Loaded Module::Load(const CheckedLibrary& library, const Loader::SymbolDatabase& kyty) {
	const auto&              may_lack = library.build.may_stay_unanswered;
	const bool               tested   = library.build.tested; // (of another nobody knows yet which it does without. A call of one is noted all the same, and is the end of it)
	std::vector<std::string> unanswered;
	const auto               answer = [&](const Loader::PrivateModule::Import& import) -> uint64_t {
		if (import.type == Loader::SymbolType::Func) {
			if (const uint64_t own = OwnAnswer(import.code); own != 0) return own;
		}
		// By its code alone, which is made of its name: Kyty has the graphics functions under other library names than the console.
		if (const auto* known = kyty.FindByNid(import.code, import.type); known != nullptr && known->vaddr != 0) return known->vaddr;
		if (import.type != Loader::SymbolType::Func || (tested && std::find(may_lack.begin(), may_lack.end(), import.code) == may_lack.end())) return 0;
		unanswered.push_back(import.code);
		return StandIn();
	};
	auto code = Loader::PrivateModule::Load(library.bytes, "qssr", answer);
	if (code.module == nullptr) return {nullptr, std::move(code.error), {}, code.passing};
	std::unique_ptr<Module> module(new Module(std::move(code.module), library.build.weights_at, library.build.weights_bytes));
	bool passing = false;
	if (std::string wrong = module->Begin(library.build.build_text, &passing); !wrong.empty()) return {nullptr, std::move(wrong), {}, passing};
	return {std::move(module), {}, std::move(unanswered)};
}

// After a failure the module is not started a second time but loaded anew: an init whose set-up was refused would wait forever for the first one's end.
std::string Module::Begin(const std::string& build, bool* passing) {
	init_         = code_->Function(kInit);
	context_size_ = code_->Function(kContextSize);
	create_       = code_->Function(kCreate);
	release_      = code_->Function(kRelease);
	dispatch_     = code_->Function(kDispatch);
	context_size_more_ = code_->Function(kContextSizeMore);
	create_more_       = code_->Function(kCreateMore);
	if (init_ == 0 || context_size_ == 0 || create_ == 0 || release_ == 0 || dispatch_ == 0) return "it lacks one of the functions that Kyty calls";
	*passing = true;
	if (std::string wrong = ThreadTrouble(); !wrong.empty()) return wrong;
	answered_ = AnswerFor(*code_);
	if (!answered_) return "it is loaded already";
	*passing = false;

	int started = 0, ready = 0;
	{
		const GuestNumbers numbers;
		started = code_->Start();
		if (started == 0) ready = reinterpret_cast<KYTY_SYSV_ABI int (*)()>(init_)();
	}
	const ImportNotes notes = TakeNotes();
	// First what was refused: init says that all is well even when its set-up has failed.
	if (!notes.trouble.empty()) return Joined(notes.trouble);
	if (started != 0) return "its start function answered " + Code(started);
	if (ready != 0) return Meaning(ready);

	std::string rights;
	for (const Protection& p: notes.protections) {
		char text[80];
		std::snprintf(text, sizeof(text), "%s\"0x%llx+0x%llx:0x%x\"", rights.empty() ? "" : ",", static_cast<unsigned long long>(p.offset),
		              static_cast<unsigned long long>(p.size), static_cast<uint32_t>(p.rights));
		rights += text;
	}
	LogJson("{\"event\":\"qssr_loaded\",\"build\":\"%s\",\"base\":\"0x%llx\",\"bytes\":%llu,\"rights_changed\":[%s]}", build.c_str(),
	        static_cast<unsigned long long>(code_->Base()), static_cast<unsigned long long>(code_->Size()), rights.c_str());
	return {};
}

Module::~Module() {
	if (answered_) AnswerNobody();
}

std::string Module::ThreadTrouble() {
	const uint64_t end  = SysStackUsage().reserved_addr; // of the host's stack: on a guest's own, `here` is not in it
	const auto     here = reinterpret_cast<uint64_t>(__builtin_frame_address(0));
	return end != 0 && here > end && here - end >= kStackNeeded ? "" : "this thread has too little stack for it";
}

ContextNeed Module::AskContextNeed(Size output, uint32_t color_space, uint32_t profile, Size network) const {
	const auto refused = [](std::string why) { return ContextNeed {.error = std::move(why)}; };
	const bool resizes = network != Size {};
	if (std::string wrong = resizes ? NetworkTrouble(network, output) : OutputTrouble(output); !wrong.empty()) return refused(std::move(wrong));
	if (resizes && !ResizesItself()) return refused("it lacks the functions for that");
	if (color_space >= kColorSpaces || profile != 0) return refused("there is no such color space or profile");
	if (std::string wrong = ThreadTrouble(); !wrong.empty()) return refused(std::move(wrong));

	const ContextParameters           parameters = ParametersOf(output, color_space, profile);
	const ContextExtension            more       = ExtensionOf(network);
	Libs::LibPsml::MemoryRequirements need {};
	int                               code = 0;
	{
		using Function = KYTY_SYSV_ABI int (*)(Libs::LibPsml::MemoryRequirements*, const ContextParameters*);
		using Longer   = KYTY_SYSV_ABI int (*)(Libs::LibPsml::MemoryRequirements*, const ContextParameters*, const ContextExtension*);
		const GuestNumbers numbers;
		code = resizes ? reinterpret_cast<Longer>(context_size_more_)(&need, &parameters, &more) : reinterpret_cast<Function>(context_size_)(&need, &parameters);
	}
	if (const ImportNotes notes = TakeNotes(); !notes.trouble.empty()) return refused(Joined(notes.trouble));
	if (code != 0) return refused(Meaning(code));
	if (need.block_count != 1 || need.block_size == 0 || need.block_size > kMostContext || need.alignment > kMostContext ||
	    !std::has_single_bit(need.alignment)) {
		return refused("its answer about the memory of a context makes no sense");
	}
	return {need.block_size, need.alignment, {}};
}

Module::Made Module::MakeContext(Size output, uint32_t color_space, uint32_t profile, uint64_t at, uint64_t bytes, Size network) const {
	const bool resizes = network != Size {};
	if (resizes && (!ResizesItself() || !NetworkTrouble(network, output).empty())) return {nullptr, "it was not asked for its memory first"};
	const Libs::LibPsml::DirectMemoryBlock given   = {0, bytes}; // (where it is in direct memory: nowhere, the mapping gets the block)
	ContextParameters                      asked   = ParametersOf(output, color_space, profile);
	const ContextExtension                 more    = ExtensionOf(network);
	void*                                  context = nullptr;
	int                                    code    = 0;
	asked.blocks      = &given;
	asked.block_count = 1;
	LendBlock(at, bytes);
	{
		const GuestNumbers numbers;
		code = resizes ? reinterpret_cast<KYTY_SYSV_ABI int (*)(void**, const ContextParameters*, const ContextExtension*)>(create_more_)(&context, &asked, &more)
		               : reinterpret_cast<KYTY_SYSV_ABI int (*)(void**, const ContextParameters*)>(create_)(&context, &asked);
	}
	std::string wrong;
	if (const ImportNotes notes = TakeNotes(); !notes.trouble.empty()) {
		wrong = Joined(notes.trouble);
	} else if (code != 0 || context == nullptr) {
		wrong = "it made no context: " + (code != 0 ? Meaning(code) : std::string("it says that all is well"));
	}
	if (wrong.empty()) return {context, {}};
	(void)TakeBlockBack();
	return {nullptr, std::move(wrong)};
}

std::string Module::EndContext(void* context) const {
	int code = 0;
	{
		const GuestNumbers numbers;
		code = reinterpret_cast<KYTY_SYSV_ABI int (*)(void*)>(release_)(context);
	}
	const bool        given_back = TakeBlockBack();
	const ImportNotes notes      = TakeNotes();
	if (!notes.trouble.empty()) return Joined(notes.trouble);
	if (code != 0) return "it did not let go of the context: " + Meaning(code);
	return given_back ? "" : "it did not give back the memory of the context";
}

void Module::ForgetContext() const {
	(void)TakeBlockBack();
	(void)TakeNotes();
}

Dispatched Module::Dispatch(void* context, CommandBuffer* into, const DispatchParameters& picture) const {
	using Answer               = Dispatched::Answer;
	const CommandBuffer before = *into;
	int                 code   = 0;
	{
		using Function = KYTY_SYSV_ABI int (*)(const void*, CommandBuffer*, const DispatchParameters*);
		const GuestNumbers numbers;
		code = reinterpret_cast<Function>(dispatch_)(context, into, &picture);
	}
	if (const ImportNotes notes = TakeNotes(); !notes.trouble.empty()) return {Answer::Broken, Joined(notes.trouble)};
	if (code != 0) return {Answer::Refused, Meaning(code)};
	if (into->bottom != before.bottom || into->top != before.top || into->down != before.down || into->up != before.up + kDispatchDwords) {
		return {Answer::Broken, "it did not write the " + std::to_string(kDispatchDwords) + " words of commands that a picture has"};
	}
	return {Answer::Recorded, {}};
}

WeightsLook Module::LookForWeights(Size output, uint32_t color_space, uint32_t profile) const {
	const auto        none = [](std::string why) { return WeightsLook {.error = std::move(why)}; };
	const ContextNeed need = AskContextNeed(output, color_space, profile); // (looks at the sizes and at this thread's stack as well)
	if (!need.error.empty()) return none(need.error);
	if (weights_at_ > code_->Size() || weights_bytes_ > code_->Size() - weights_at_) return none("Kyty's table names weights outside of it");

	const auto memory = Block::Take(need.bytes, need.alignment, Block::For::Processor, "qssr context");
	if (memory.block == nullptr) return none(memory.error);
	const auto made = MakeContext(output, color_space, profile, memory.block->At(), need.bytes);
	if (made.context == nullptr) return none(made.error);
	WeightsLook look = Look({reinterpret_cast<const uint8_t*>(code_->Base() + weights_at_), weights_bytes_},
	                        {reinterpret_cast<const uint8_t*>(memory.block->At()), need.bytes});
	if (std::string wrong = EndContext(made.context); !wrong.empty()) return none(std::move(wrong));
	return look;
}

} // namespace Picture::Upscale::Qssr
