#include "graphics/picture/upscale/qssr/dispatchLook.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "graphics/picture/gpu/image.h"
#include "graphics/picture/upscale/qssr/block.h"
#include "graphics/picture/upscale/qssr/commandBuffers.h"
#include "graphics/picture/upscale/qssr/inputs.h"

namespace Picture::Upscale::Qssr {
namespace {
using Bytes = std::vector<uint8_t>;

constexpr uint32_t kProfile = 0;

unsigned long long U(uint64_t n) { return n; }

Inputs::Image MadeUpImage(uint64_t number, Size size, uint32_t format) { // (an address for each, where nothing is)
	const auto    t = Gpu::LinearTexture(0x4000000000ull + (number << 32u), size.w, size.h, format);
	Inputs::Image words;
	std::copy(std::begin(t.fields), std::end(t.fields), words.begin());
	return words;
}
Size RenderOf(Size output) { // two thirds a side, or a little less
	return {output.w * 2 / 3 / 8 * 8, output.h * 2 / 3 / 8 * 8};
}
Inputs MadeUpPicture(Size output, Size network) {
	const Size render = RenderOf(network);
	Inputs     in;
	in.output         = MadeUpImage(1, output, Gpu::kRgba16f);
	in.color          = MadeUpImage(2, render, Gpu::kRgba16f);
	in.motion         = MadeUpImage(3, render, Gpu::kRg16f);
	in.depth          = MadeUpImage(4, render, Gpu::kR32f);
	in.render         = render;
	in.jitter         = {0.25f, -0.125f};
	in.near_plane     = 0.1f;
	in.far_plane      = 1000.0f;
	in.reversed_depth = true;
	return in;
}
// Everything that a picture says is another here, and what the first has not is given.
Inputs AnotherPicture(Size output, Size network) {
	const Size         render = RenderOf(network), smaller = {network.w * 3 / 5, network.h * 3 / 5};
	constexpr uint32_t kR8 = 1; // (the mask's format, the number of the T#)
	Inputs             in;
	in.output        = MadeUpImage(5, output, Gpu::kRgba16f);
	in.color         = MadeUpImage(6, render, Gpu::kRgba16f);
	in.motion        = MadeUpImage(7, render, Gpu::kRg16f);
	in.depth         = MadeUpImage(8, render, Gpu::kR32f);
	in.exposure      = MadeUpImage(9, {1, 1}, Gpu::kR32f);
	in.particle_mask = MadeUpImage(10, render, kR8);
	in.x             = 64;
	in.y             = 32;
	in.render        = smaller;
	in.jitter        = {-0.375f, 0.0625f};
	in.motion_scale  = {static_cast<float>(smaller.w), static_cast<float>(smaller.h)};
	in.motion_offset = {0.5f, -0.5f};
	in.pre_exposure  = 2;
	in.near_plane    = 0.2f;
	in.far_plane     = 500;
	in.particle_bits = 1;
	in.auto_exposure = true;
	in.sharpen       = true;
	in.sharpness     = 0.5f;
	return in;
}

std::span<const uint8_t> At(uint64_t at, uint64_t bytes) {
	return {reinterpret_cast<const uint8_t*>(at), bytes};
}
Bytes Copy(std::span<const uint8_t> of) {
	return {of.begin(), of.end()};
}

// What the GPU does for such a write, done by the processor.
void Write(const Gpu::CallWrite& w) {
	auto* const to = reinterpret_cast<uint8_t*>(w.va);
	if (w.from == nullptr) { // whatever it will be: neither zero nor what is there
		constexpr uint8_t kOne = 0x5a, kOther = 0xa5;
		for (uint64_t i = 0; i < w.bytes; i++) to[i] = to[i] == kOne ? kOther : kOne;
		return;
	}
	uint64_t done = std::min(w.each, w.bytes);
	std::memcpy(to, w.from, done);
	for (uint64_t more = 0; done < w.bytes; done += more) { // (what is there already, once more)
		more = std::min(done, w.bytes - done);
		std::memcpy(to + done, to, more);
	}
}

class Look {
public:
	Look(const Module& module, Size output, Size network, uint32_t color_space, Gpu::CallWalk walk, std::FILE* out) // `network`: Module::AskContextNeed's
	    : module_(module), output_(output), network_(network), color_space_(color_space), walk_(walk), out_(out),
	      where_(std::to_string(output.w) + "x" + std::to_string(output.h) +
	             (network != Size {} ? " from " + std::to_string(network.w) + "x" + std::to_string(network.h) : std::string()) + ", color space " + std::to_string(color_space) + ": ") {}
	~Look() {
		if (context_ != nullptr) (void)module_.EndContext(context_);
	}
	Look(const Look&)            = delete;
	Look& operator=(const Look&) = delete;

	bool Run() {
		if (!Begin()) return false;
		const bool good = SamePlaceSameCommands() && Numbers() && End();
		return good && !refused_; // (after a refusal the rest is looked at too: a no says all there is to say at once)
	}

private:
	bool Failed(const char* what, const std::string& why) {
		std::fprintf(out_, "%s%s: failed: %s\n", where_.c_str(), what, why.c_str());
		return false;
	}
	Size                     Network() const { return network_ != Size {} ? network_ : output_; }
	std::span<const uint8_t> Context() const { return At(memory_->At(), memory_->Bytes()); }

	bool Begin() {
		const ContextNeed need = module_.AskContextNeed(output_, color_space_, kProfile, network_);
		if (!need.error.empty()) return Failed("dispatch", need.error);
		auto memory   = Block::Take(need.bytes, need.alignment, Block::For::Processor, "qssr context");
		auto commands = Block::Take(kCommandBytes, kCommandAlignment, Block::For::Processor, "qssr commands");
		if (memory.block == nullptr || commands.block == nullptr) return Failed("dispatch", memory.error + commands.error);
		memory_   = std::move(memory.block);
		commands_ = std::move(commands.block);
		auto made = module_.MakeContext(output_, color_space_, kProfile, memory_->At(), need.bytes, network_);
		context_  = made.context;
		return context_ != nullptr || Failed("dispatch", made.error);
	}
	bool End() {
		const std::string wrong = module_.EndContext(std::exchange(context_, nullptr));
		return wrong.empty() || Failed("dispatch", wrong);
	}

	// All into the one place, so that addresses in the commands are the same and only what a picture says is not.
	Dispatched Record(const Inputs& in, bool reset, Bytes* commands = nullptr) {
		bool          asked = false;
		CommandBuffer into  = EmptyCommandBuffer(commands_->At(), &asked);
		auto          done  = module_.Dispatch(context_, &into, ParametersOf(in, reset));
		if (asked) done = {Dispatched::Answer::Broken, "it wanted more room for its commands"};
		if (commands != nullptr) *commands = Copy(At(commands_->At(), kDispatchDwords * sizeof(uint32_t)));
		return done;
	}

	// Leaves the context and the command buffer as the GPU would once it has run them, as far as commands write there. (What programs write, into the images, is not known.)
	bool RunWrites(const char* name, const Bytes& commands) {
		Gpu::Call call {.va = commands_->At(), .dwords = kDispatchDwords, .writes = {{memory_->At(), memory_->Bytes()}}, .library = {}, .instead = {}, .behind = {}, .answer = {}};
		for (const auto& r: module_.Data()) call.library.push_back({r.from, r.to - r.from});
		std::vector<uint32_t>       words(kDispatchDwords);
		std::vector<Gpu::CallWrite> writes; // (they can point into the words)
		std::memcpy(words.data(), commands.data(), kDispatchDwords * sizeof(uint32_t));
		Gpu::CallAnswer answer = walk_(words, call, &writes);
		if (answer.kind != Gpu::CallAnswer::Kind::Taken) {
			refused_ = true;
			(void)Failed(name, "the translator would not take its commands: " + answer.Text());
			if (!WithoutTheRefused(name, words, call, answer, writes)) return false;
		}
		for (const Gpu::CallWrite& w: writes) {
			Write(w);
			if (Gpu::Memory::Holds(call.writes, w.va, w.bytes)) written_.insert(w.va);
		}
		return true;
	}

	// What else it would refuse: once more without the packet it refused, and so on, until the rest is taken. (A wait can be among them only because what it waits for
	// was taken out.) False: it is not taken after all of these either.
	bool WithoutTheRefused(const char* name, std::vector<uint32_t>& words, const Gpu::Call& call, Gpu::CallAnswer& answer, std::vector<Gpu::CallWrite>& writes) {
		constexpr uint32_t kMost = 16;
		for (uint32_t i = 0; i < kMost && answer.at_packet && answer.dword < words.size(); i++) {
			uint32_t& header = words[answer.dword];
			if ((header >> 30u) != 3u) return false;
			header = (header & 0xffff0000u) | 0x1000u; // a NOP of the same length
			writes.clear();
			answer = walk_(words, call, &writes);
			if (answer.kind != Gpu::CallAnswer::Kind::Refused) {
				std::fprintf(out_, "%s%s: without %s the rest is taken\n", where_.c_str(), name, i == 0 ? "that one" : "these");
				return true;
			}
			std::fprintf(out_, "%s%s: without that one: %s\n", where_.c_str(), name, answer.Text().c_str());
		}
		return false;
	}

	bool SamePlaceSameCommands() {
		const Inputs picture = MadeUpPicture(output_, Network()), other = AnotherPicture(output_, Network());
		const struct {
			const char*   name;
			const Inputs& in;
			bool          reset;
		} pictures[] = {{"picture 1, a new history", picture, true},
		                {"picture 2, like the first", picture, false},
		                {"picture 3, another in everything", other, true},
		                {"picture 4, like the second", picture, false}};
		Bytes    commands[std::size(pictures)];
		Bytes    before = Copy(Context()), second; // the context as the GPU leaves it after the picture before, and after the second
		uint64_t from = memory_->Bytes(), to = 0; // of the context, what the processor writes for a picture
		for (size_t i = 0; i < std::size(pictures); i++) {
			const auto done = Record(pictures[i].in, pictures[i].reset, &commands[i]);
			if (done.answer != Dispatched::Answer::Recorded) return Failed(pictures[i].name, done.error);
			const Difference d = Compare(before, Context());
			std::fprintf(out_, "%s%s: taken, %u words; bytes of the context that changed: %llu", where_.c_str(), pictures[i].name, kDispatchDwords, U(d.bytes));
			if (d.bytes != 0) std::fprintf(out_, " in %llu places, from byte %llu to %llu", U(d.places), U(d.first), U(d.last));
			std::fprintf(out_, "\n");
			if (i != 0 && d.bytes != 0) from = std::min(from, d.first), to = std::max(to, d.last + 1); // (the first comes before any work of the GPU)
			if (!RunWrites(pictures[i].name, commands[i])) return false;
			std::ranges::copy(Context(), before.begin()); // (after the GPU's writes: a label that the next picture takes back is a change then)
			if (i == 1) second = before;
		}
		const auto told = Compare(commands[1], commands[2]), again = Compare(commands[1], commands[3]), left = Compare(second, before);
		std::fprintf(out_, "%scommands of 2 and 3: %llu bytes differ; of 2 and 4: %llu; the context after 2 and after 4: %llu\n", where_.c_str(), U(told.bytes), U(again.bytes),
		             U(left.bytes));
		std::fprintf(out_, "%splaces of the context that the commands write: %llu\n", where_.c_str(), U(written_.size()));
		// The memory of a context holds its images, then the library's own object, whose address is the context's, and then more that the GPU reads.
		const uint64_t own = reinterpret_cast<uint64_t>(context_) - memory_->At();
		uint64_t       named = memory_->Bytes(), notes = to; // the first byte that the commands name: of all of it, and of the object up to the last note (`to`: none)
		for (const Bytes& c: commands) {
			named = std::min(named, LowestNamed(c, memory_->At(), memory_->Bytes()));
			if (own < to) notes = std::min(notes, own + LowestNamed(c, memory_->At() + own, to - own));
		}
		std::fprintf(out_, "%sthe library's object begins at byte %llu of the context; ", where_.c_str(), U(own));
		if (to == 0) {
			std::fprintf(out_, "the processor writes nothing; ");
		} else {
			std::fprintf(out_, "the processor writes from byte %llu to %llu; ", U(from), U(to - 1));
		}
		if (named == memory_->Bytes()) {
			std::fprintf(out_, "the commands name no place in it\n");
		} else if (notes == to) {
			std::fprintf(out_, "the commands name it from byte %llu on, but not the object up to there\n", U(named));
		} else {
			std::fprintf(out_, "the commands name it from byte %llu on, and byte %llu of the object's\n", U(named), U(notes));
		}
		// Another picture has to show in the commands, or they say nothing of it. What was before a picture must not. And in its object the library keeps notes for
		// itself (the last jitter, an image's description): the next picture writes over them while the GPU has yet to run this one. So the processor may write nowhere
		// else, and no command may let the GPU look or write there: a label that the processor takes back is one that a command names. (That the commands
		// name some place shows that such an address is seen here at all.)
		const bool in_commands = told.bytes != 0 && again.bytes == 0 && named != memory_->Bytes() && (to == 0 || (from >= own && notes == to));
		std::fprintf(out_, "%sthe numbers of a picture are in its commands alone: %s\n", where_.c_str(), in_commands ? "yes" : "no");
		return in_commands;
	}

	// The three functions with numbers that the dispatch calls are Kyty's own: it has to take what is right and refuse what is not. (Past Trouble, which would not
	// let the wrong ones through.)
	bool Numbers() {
		constexpr float kEndless = std::numeric_limits<float>::infinity(), kNoNumber = std::numeric_limits<float>::quiet_NaN();
		Inputs          endless = MadeUpPicture(output_, Network()), sharp = endless, no_jitter = endless, no_near = endless, no_far = endless;
		endless.far_plane   = kEndless;
		sharp.sharpen       = true;
		sharp.sharpness     = 0.5f;
		no_jitter.jitter[0] = kNoNumber;
		no_near.near_plane  = kEndless;
		no_far.far_plane    = kNoNumber;
		const struct {
			const char*   name;
			const Inputs& in;
			bool          right;
		} cases[] = {{"an endless far plane", endless, true},
		             {"its own sharpening", sharp, true},
		             {"a jitter that is no number", no_jitter, false},
		             {"an endless near plane", no_near, false},
		             {"a far plane that is no number", no_far, false}};
		bool all = true;
		for (const auto& c: cases) {
			const auto done  = Record(c.in, false);
			const bool taken = done.answer == Dispatched::Answer::Recorded;
			if (done.answer == Dispatched::Answer::Broken) return Failed(c.name, done.error);
			const bool good = taken == c.right;
			std::fprintf(out_, "%s%s: %s%s\n", where_.c_str(), c.name, taken ? "taken" : ("refused, " + done.error).c_str(), good ? "" : ": that is wrong");
			all = all && good;
		}
		return all;
	}

	const Module&          module_;
	const Size             output_, network_;
	const uint32_t         color_space_;
	const Gpu::CallWalk    walk_;
	std::FILE* const       out_;
	const std::string      where_; // before each line
	std::unique_ptr<Block> memory_, commands_;
	std::set<uint64_t>     written_; // the places of the context that commands write
	void*                  context_ = nullptr;
	bool                   refused_ = false; // some commands: the answer is no, whatever the rest says
};
} // namespace

Difference Compare(std::span<const uint8_t> a, std::span<const uint8_t> b) {
	constexpr uint64_t kApart = 16, kPiece = 4096;
	const uint64_t     size = std::min(a.size(), b.size());
	Difference         d;
	for (uint64_t i = 0; i < size; i++) {
		while (i % kPiece == 0 && size - i >= kPiece && std::memcmp(a.data() + i, b.data() + i, kPiece) == 0) i += kPiece; // (a context has 160 MiB, and nearly all of it is alike)
		if (i == size) break;
		if (a[i] == b[i]) continue;
		if (d.bytes == 0) d.first = i;
		if (d.bytes == 0 || i - d.last > kApart) d.places++;
		d.last = i;
		d.bytes++;
	}
	return d;
}

uint64_t LowestNamed(std::span<const uint8_t> commands, uint64_t at, uint64_t bytes) {
	uint64_t lowest = bytes;
	for (size_t i = 0; i + 2 * sizeof(uint32_t) <= commands.size(); i += sizeof(uint32_t)) {
		uint32_t words[2];
		std::memcpy(words, commands.data() + i, sizeof(words));
		const uint64_t whole = words[0] | (uint64_t {words[1] & 0xffffu} << 32u), short_of_8 = (words[0] | (uint64_t {words[1] & 0xffu} << 32u)) << 8u;
		for (const uint64_t place: {whole, short_of_8}) {
			if (place >= at) lowest = std::min(lowest, place - at);
		}
	}
	return lowest;
}

bool LookAtDispatch(const Module& module, std::span<const Size> outputs, Gpu::CallWalk walk, std::FILE* out) {
	bool all = true; // (after a no the others are looked at too: which of them it is says more)
	for (const Size output: outputs) {
		for (uint32_t color_space = 0; color_space < kColorSpaces; color_space++) all = Look(module, output, {}, color_space, walk, out).Run() && all;
	}
	return all;
}
bool LookAtResizing(const Module& module, Size output, std::span<const Size> networks, Gpu::CallWalk walk, std::FILE* out) {
	bool all = true;
	for (const Size network: networks) {
		for (uint32_t color_space = 0; color_space < kColorSpaces; color_space++) all = Look(module, output, network, color_space, walk, out).Run() && all;
	}
	return all;
}

} // namespace Picture::Upscale::Qssr
