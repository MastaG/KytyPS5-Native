#include "graphics/picture/upscale/qssr/host.h"

#include <algorithm>
#include <utility>

#include "common/alignment.h"
#include "graphics/picture/upscale/qssr/dispatchLook.h"
#include "libs/agcWords.h"

namespace Picture::Upscale::Qssr {
namespace {
constexpr uint32_t kProfile = 0; // there is no other
}

Host::~Host() {
	if (memory_ != nullptr) LetGo();
}

// ---- The start's thread ----
std::string Host::Start(const Ask& ask, const std::function<std::string(uint64_t bytes)>& room) {
	if (phase_.load() != Phase::Off) return "it runs already";
	if (!broken_.empty()) return broken_;
	if (const auto mark = store_.LastMark(); mark && mark->since != ask.although) {
		LogJson("{\"event\":\"qssr_mark\",\"title\":\"%s\",\"since\":\"%s\",\"note\":\"KYTY_QSSR_AGAIN with this time starts it once more\"}", mark->title.c_str(), mark->since.c_str());
		return "the last run with QSSR did not end cleanly";
	}
	phase_.store(Phase::Starting);
	std::string wrong = Begin(ask, room);
	if (!wrong.empty()) {
		LetGo();
		ClearMark();
		phase_.store(Phase::Off);
		return wrong;
	}
	new_history_.store(true);
	phase_.store(Phase::Running);
	return {};
}

std::string Host::Begin(const Ask& ask, const std::function<std::string(uint64_t bytes)>& room) {
	if (std::string wrong = OutputTrouble(ask.output); !wrong.empty()) return wrong;
	if (Libs::Graphics::AgcWords::On() && Libs::Graphics::AgcWords::Gen5::AgcRegisterDefaultsVersion() == UINT32_MAX) {
		return "the game has not begun to draw yet";
	}
	if (std::string wrong = store_.Mark(title_); !wrong.empty()) return "the mark of this run cannot be written: " + wrong;
	marked_ = true;
	if (module_ == nullptr) {
		if (std::string wrong = LoadLibrary(); !wrong.empty()) return wrong;
	}
	return MakeContext(ask, room);
}

std::string Host::LoadLibrary() {
	const Loaded copy = store_.Load();
	if (!copy.library) return copy.state == Loaded::State::NoCopy ? "there is no copy of it" : copy.reason;
	if (copy.dispatch_rule != kDispatchRule) return "this copy has not passed its check yet (kyty_emulator --qssr-check)";
	auto loaded = Module::Load(*copy.library, functions_);
	if (loaded.module == nullptr) return std::move(loaded.error);
	if (for_whom_ == Block::For::Gpu) {
		for (const auto& r: loaded.module->Data()) {
			if (!Block::GpuSees(r.from, r.to - r.from)) return "the GPU cannot read the library where it is";
		}
	}
	module_ = std::move(loaded.module);
	return {};
}

std::string Host::MakeContext(const Ask& ask, const std::function<std::string(uint64_t bytes)>& room) {
	const ContextNeed need = module_->AskContextNeed(ask.output, ask.color_space, kProfile);
	if (!need.error.empty()) return need.error;
	const uint64_t context = Common::AlignUp(need.bytes, kCommandAlignment), all = context + CommandBuffers::kCount * uint64_t {kCommandBytes};
	const uint64_t alignment = std::max(need.alignment, kCommandAlignment);
	if (std::string wrong = room(Block::Most(all, alignment, for_whom_)); !wrong.empty()) return wrong;

	auto taken = Block::Take(all, alignment, for_whom_, "qssr");
	if (taken.block == nullptr) return std::move(taken.error);
	const uint64_t at   = taken.block->At();
	auto           made = module_->MakeContext(ask.output, ask.color_space, kProfile, at, need.bytes);
	if (made.context == nullptr) return std::move(made.error);

	context_  = made.context;
	memory_   = std::move(taken.block);
	commands_ = at + context;
	output_   = ask.output;
	reach_    = {.writes = {{at, need.bytes}}, .library = {}};
	for (const auto& r: module_->Data()) reach_.library.push_back({r.from, r.to - r.from});
	return {};
}

bool Host::Stop() {
	if (phase_.load() == Phase::Off) return true;
	phase_.store(Phase::Stopping); // before the question: a picture that is owed from now on sees it (Record)
	if (buffers_.Owed() != 0) return false;
	LetGo();
	ClearMark();
	phase_.store(Phase::Off);
	return true;
}

void Host::LetGo() {
	// A library that went astray is not called again: its context is nothing but the block.
	if (void* const context = std::exchange(context_, nullptr); context != nullptr && broken_.empty()) {
		if (const std::string wrong = module_->EndContext(context); !wrong.empty()) {
			LogJson("{\"event\":\"qssr_stop\",\"error\":\"%s\"}", wrong.c_str());
		}
	} else if (context != nullptr) {
		module_->ForgetContext();
	}
	reach_ = {};
	memory_.reset();
}

void Host::ClearMark() {
	if (!marked_.exchange(false)) return;
	if (const std::string wrong = store_.ClearMark(); !wrong.empty()) {
		LogJson("{\"event\":\"qssr_mark\",\"error\":\"it stays, and the next run will take this one for a bad end: %s\"}", wrong.c_str());
	}
}

// ---- RECORD ----
Recorded Host::Record(const Inputs& in, uint64_t frame, bool reset) {
	using Answer = Recorded::Answer;
	if (const auto* owed = buffers_.Of(frame); owed != nullptr) { // (as long as it is, there is a context)
		if (owed->inputs == in && (owed->reset || !reset)) return Ready(*owed);
		return {.answer = Answer::Refused, .error = "this frame has commands for another picture already"};
	}
	CommandBuffers::Buffer* buffer = frame != 0 ? buffers_.Claim(frame) : nullptr;
	Recorded                out;
	// From here on Stop waits, or it has stopped already.
	if (const Phase now = phase_.load(); now == Phase::Broken) {
		out = {.answer = Answer::Broken, .error = broken_};
	} else if (now != Phase::Running) {
		out = {.answer = Answer::NotRunning, .error = "it does not run"};
	} else if (frame == 0) {
		out = {.answer = Answer::Refused, .error = "a frame needs a number"};
	} else if (buffer == nullptr) {
		out = {.answer = Answer::Busy, .error = "the GPU still has all of its commands"};
	} else {
		out = RecordInto(buffer, in, new_history_.exchange(false) || reset);
	}
	if (out.answer != Answer::Ready) {
		new_history_.store(true);
		if (buffer != nullptr) (void)buffers_.Release(frame);
	}
	return out;
}

Recorded Host::RecordInto(CommandBuffers::Buffer* buffer, const Inputs& in, bool reset) {
	using Answer = Recorded::Answer;
	if (std::string wrong = Trouble(in, output_); !wrong.empty()) return {.answer = Answer::Refused, .error = std::move(wrong)};
	if (const auto here = std::this_thread::get_id(); here != thread_) { // (the question costs an allocation: not for each picture)
		thread_         = here;
		thread_trouble_ = Module::ThreadTrouble();
	}
	if (!thread_trouble_.empty()) return {.answer = Answer::Refused, .error = thread_trouble_};

	bool          asked_for_room = false;
	CommandBuffer into           = EmptyCommandBuffer(commands_ + buffers_.OffsetOf(*buffer), &asked_for_room);
	auto          done           = module_->Dispatch(context_, &into, ParametersOf(in, reset));
	if (done.answer == Dispatched::Answer::Broken || asked_for_room) {
		broken_ = asked_for_room ? "it wanted more room for its commands than it ever does" : std::move(done.error);
		phase_.store(Phase::Broken);
		return {.answer = Answer::Broken, .error = broken_};
	}
	if (done.answer == Dispatched::Answer::Refused) return {.answer = Answer::Refused, .error = std::move(done.error)};
	buffer->inputs = in;
	buffer->reset  = reset;
	return Ready(*buffer);
}

Recorded Host::Ready(const CommandBuffers::Buffer& buffer) const {
	return {.answer  = Recorded::Answer::Ready,
	        .address = commands_ + buffers_.OffsetOf(buffer),
	        .dwords  = kDispatchDwords,
	        .reset   = buffer.reset,
	        .error   = {}};
}

void Host::Passed(uint64_t frame, bool ran) {
	// The history first: when the buffer is free, the next picture may be under way.
	if (!ran && buffers_.Of(frame) != nullptr) new_history_.store(true);
	(void)buffers_.Release(frame);
}

} // namespace Picture::Upscale::Qssr
