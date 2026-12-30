#include "graphics/picture/upscale/qssr/dispatchLook.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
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

constexpr Size     kOutput = {1920, 1080}, kRender = {1280, 720};
constexpr uint32_t kColorSpace = 0, kProfile = 0;

unsigned long long U(uint64_t n) { return n; }

Inputs::Image MadeUpImage(uint64_t number, Size size, uint32_t format) { // (an address for each, where nothing is)
	const auto    t = Gpu::LinearTexture(0x4000000000ull + (number << 32u), size.w, size.h, format);
	Inputs::Image words;
	std::copy(std::begin(t.fields), std::end(t.fields), words.begin());
	return words;
}
Inputs MadeUpPicture() {
	Inputs in;
	in.output         = MadeUpImage(1, kOutput, Gpu::kRgba16f);
	in.color          = MadeUpImage(2, kRender, Gpu::kRgba16f);
	in.motion         = MadeUpImage(3, kRender, Gpu::kRg16f);
	in.depth          = MadeUpImage(4, kRender, Gpu::kR32f);
	in.render         = kRender;
	in.jitter         = {0.25f, -0.125f};
	in.near_plane     = 0.1f;
	in.far_plane      = 1000.0f;
	in.reversed_depth = true;
	return in;
}
// Everything that a picture says is another here, and what the first has not is given.
Inputs AnotherPicture() {
	constexpr Size     kSmaller = {1152, 648};
	constexpr uint32_t kR8      = 1; // (the mask's format, the number of the T#)
	Inputs             in;
	in.output        = MadeUpImage(5, kOutput, Gpu::kRgba16f);
	in.color         = MadeUpImage(6, kRender, Gpu::kRgba16f);
	in.motion        = MadeUpImage(7, kRender, Gpu::kRg16f);
	in.depth         = MadeUpImage(8, kRender, Gpu::kR32f);
	in.exposure      = MadeUpImage(9, {1, 1}, Gpu::kR32f);
	in.particle_mask = MadeUpImage(10, kRender, kR8);
	in.x             = 64;
	in.y             = 32;
	in.render        = kSmaller;
	in.jitter        = {-0.375f, 0.0625f};
	in.motion_scale  = {1152, 648};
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

Bytes Copy(uint64_t at, uint64_t bytes) {
	const auto* const from = reinterpret_cast<const uint8_t*>(at);
	return {from, from + bytes};
}

class Look {
public:
	Look(const Module& module, std::FILE* out): module_(module), out_(out) {}
	~Look() {
		if (context_ != nullptr) (void)module_.EndContext(context_);
	}
	Look(const Look&)            = delete;
	Look& operator=(const Look&) = delete;

	bool Run() {
		if (!Begin()) return false;
		return SamePlaceSameCommands() && Numbers() && End();
	}

private:
	bool Failed(const char* what, const std::string& why) {
		std::fprintf(out_, "%s: failed: %s\n", what, why.c_str());
		return false;
	}

	bool Begin() {
		const ContextNeed need = module_.AskContextNeed(kOutput, kColorSpace, kProfile);
		if (!need.error.empty()) return Failed("dispatch", need.error);
		auto memory   = Block::Take(need.bytes, need.alignment, Block::For::Processor, "qssr context");
		auto commands = Block::Take(kCommandBytes, kCommandAlignment, Block::For::Processor, "qssr commands");
		if (memory.block == nullptr || commands.block == nullptr) return Failed("dispatch", memory.error + commands.error);
		memory_   = std::move(memory.block);
		commands_ = std::move(commands.block);
		auto made = module_.MakeContext(kOutput, kColorSpace, kProfile, memory_->At(), need.bytes);
		context_  = made.context;
		return context_ != nullptr || Failed("dispatch", made.error);
	}
	bool End() {
		const std::string wrong = module_.EndContext(std::exchange(context_, nullptr));
		return wrong.empty() || Failed("dispatch", wrong);
	}

	// All into the one place, so that addresses in the commands are the same and only what a picture says is not.
	Dispatched Record(const Inputs& in, bool reset, Bytes* commands = nullptr) {
		std::memset(reinterpret_cast<void*>(commands_->At()), 0, commands_->Bytes());
		bool          asked = false;
		CommandBuffer into  = EmptyCommandBuffer(commands_->At(), &asked);
		auto          done  = module_.Dispatch(context_, &into, ParametersOf(in, reset));
		if (asked) done = {Dispatched::Answer::Broken, "it wanted more room for its commands"};
		if (commands != nullptr) *commands = Copy(commands_->At(), kDispatchDwords * sizeof(uint32_t));
		return done;
	}

	bool SamePlaceSameCommands() {
		const Inputs picture = MadeUpPicture(), other = AnotherPicture();
		const struct {
			const char*   name;
			const Inputs& in;
			bool          reset;
		} pictures[] = {{"picture 1, a new history", picture, true},
		                {"picture 2, like the first", picture, false},
		                {"picture 3, another in everything", other, true},
		                {"picture 4, like the second", picture, false}};
		Bytes commands[std::size(pictures)], contexts[std::size(pictures)];
		Bytes    before = Copy(memory_->At(), memory_->Bytes());
		uint64_t from = memory_->Bytes(), to = 0; // of the context, what the processor writes for a picture
		for (size_t i = 0; i < std::size(pictures); i++) {
			const auto done = Record(pictures[i].in, pictures[i].reset, &commands[i]);
			if (done.answer != Dispatched::Answer::Recorded) return Failed(pictures[i].name, done.error);
			contexts[i]        = Copy(memory_->At(), memory_->Bytes());
			const Difference d = Compare(i == 0 ? before : contexts[i - 1], contexts[i]);
			std::fprintf(out_, "%s: taken, %u words; bytes of the context that changed: %llu", pictures[i].name, kDispatchDwords, U(d.bytes));
			if (d.bytes != 0) std::fprintf(out_, " in %llu places, from byte %llu to %llu", U(d.places), U(d.first), U(d.last));
			std::fprintf(out_, "\n");
			if (i != 0 && d.bytes != 0) from = std::min(from, d.first), to = std::max(to, d.last + 1); // (the first comes before any work of the GPU)
			if (i == 0) before = {};
		}
		const auto told = Compare(commands[1], commands[2]), again = Compare(commands[1], commands[3]), left = Compare(contexts[1], contexts[3]);
		std::fprintf(out_, "commands of 2 and 3: %llu bytes differ; of 2 and 4: %llu; the context after 2 and after 4: %llu\n", U(told.bytes), U(again.bytes), U(left.bytes));
		// The memory of a context holds its images, then the library's own object, whose address is the context's, and then more that the GPU reads.
		const uint64_t own = reinterpret_cast<uint64_t>(context_) - memory_->At();
		uint64_t       named = memory_->Bytes(), notes = to; // the first byte that the commands name: of all of it, and of the object up to the last note (`to`: none)
		for (const Bytes& c: commands) {
			named = std::min(named, LowestNamed(c, memory_->At(), memory_->Bytes()));
			if (own < to) notes = std::min(notes, own + LowestNamed(c, memory_->At() + own, to - own));
		}
		std::fprintf(out_, "the library's object begins at byte %llu of the context; ", U(own));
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
		// else, and no command may let the GPU look there. (That the commands name some place shows that such an address is seen here at all.)
		const bool in_commands = told.bytes != 0 && again.bytes == 0 && named != memory_->Bytes() && (to == 0 || (from >= own && notes == to));
		std::fprintf(out_, "the numbers of a picture are in its commands alone: %s\n", in_commands ? "yes" : "no");
		return in_commands;
	}

	// The three functions with numbers that the dispatch calls are Kyty's own: it has to take what is right and refuse what is not. (Past Trouble, which would not
	// let the wrong ones through.)
	bool Numbers() {
		constexpr float kEndless = std::numeric_limits<float>::infinity(), kNoNumber = std::numeric_limits<float>::quiet_NaN();
		Inputs          endless = MadeUpPicture(), sharp = endless, no_jitter = endless, no_near = endless, no_far = endless;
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
			std::fprintf(out_, "%s: %s%s\n", c.name, taken ? "taken" : ("refused, " + done.error).c_str(), good ? "" : ": that is wrong");
			all = all && good;
		}
		return all;
	}

	const Module&          module_;
	std::FILE* const       out_;
	std::unique_ptr<Block> memory_, commands_;
	void*                  context_ = nullptr;
};
} // namespace

Difference Compare(std::span<const uint8_t> a, std::span<const uint8_t> b) {
	constexpr uint64_t kApart = 16;
	Difference         d;
	for (uint64_t i = 0; i < std::min(a.size(), b.size()); i++) {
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

bool LookAtDispatch(const Module& module, std::FILE* out) {
	return Look(module, out).Run();
}

} // namespace Picture::Upscale::Qssr
