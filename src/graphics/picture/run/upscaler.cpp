#include "graphics/picture/run/upscaler.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <thread>
#include <utility>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/fsr31Settings.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/order.h"
#include "graphics/picture/memory/pressure.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/convention.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/sharedImages.h"
#include "graphics/picture/upscale/upscalers.h"
#include "graphics/picture/upscale/usableNumbers.h"
#include "graphics/picture/upscale/wire.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)
using Control::UpscalerKind;
using Control::UpscalerName;
using Composite::LastPass;

constexpr unsigned kWireOrder[] = {kColor, kDepth, kMotion, kReactive, kComposition, kOutput}; // (Wire::Region's)
static_assert(std::size(kWireOrder) == Upscale::Wire::kRegions);

Upscale::Role RoleOf(unsigned res) { // (kExposure has none: no image of it is made)
	return static_cast<Upscale::Role>(res < kExposure ? res : res - 1u);
}
static_assert(kDepth == 1 && kMotion == 2 && kExposure == 3 && kReactive == 4 && kOutput == 6 && kDilatedDepth == 8);
} // namespace

const Upscaler::Layout Upscaler::kNoLayout {};

// (KYTY_HLX_PRERECORD and the two that build on it are dmorazasanchez's: upscale/wire.h. A stopped helper's images stay until the GPU has passed their last
// reader, but with KYTY_HLX_DEFER_FREE=0.)
Upscaler::Upscaler(Title& title, Choices& choices, Guides& guides, OwnPage& page, const Emulator& emulator, std::function<void()> wake_worker)
    : title_(title), choices_(choices), guides_(guides), page_(page), emulator_(emulator),
      pipelining_ {.prerecord     = title.Switches().helper.prerecord,
                   .early_start   = title.Switches().helper.early_start, // (what it starts early is a prerecorded job)
                   .early_release = title.Switches().helper.early_release},
      images_(page.Page(), {Gpu::ImportImage, Gpu::FreeImported}, title.Switches().helper.defer_free),
      fsr31_(Upscale::Fsr31::Serve, Control::ReadFsr31Settings()), tier_(title.Switches().helper.paths),
      session_({.paths       = title.Switches().helper.paths,
                .tier        = tier_,
                .images      = images_,
                .fsr31_start = [this] { return fsr31_.Start(); },
                .fsr31_join  = [this](double seconds) { return fsr31_.Join(seconds); },
                .in_frame    = [this] { return in_frame_.Get([this] { return emulator_.qssr(emulator_.title_id()); }); },
                .network_new = [this] { BeginHistory(); },
                .images_gone = [this] { ImagesGone(); },
                .memory_back = [this](long mib, bool short_of_memory) { BroughtBack(mib, short_of_memory); },
                .wake_worker = std::move(wake_worker),
                .looks_for_room = title.Switches().helper.room_guard,
                .patient        = title.Switches().helper.patient},
               pipelining_),
      fit_(title.Switches().helper.fit_images), game_memory_(emulator.lend) {
	staging_.Keep(); // (nothing here knows when the GPU has read it for the last time)
}

// What the present choice starts. Game: the game's own upscaler, or a diagnostic mode.
Upscale::Kind Upscaler::Chosen() const {
	return choices_.Upscales() ? choices_.Now().upscaler : Upscale::Kind::Game;
}
Admission Upscaler::Ask(const CapturedFrame& frame, const AdmissionFacts& facts) {
	const Admission answer = Admit(facts);
	// (on a thread of its own: an allocation on the translator could wait behind GPU work that waits for the commands it still owes)
	if (answer == Admission::Starts) {
		(void)session_.Start([this] { return Chosen(); }, [this, copy = frame] {
			if (choices_.Upscales()) WatchFrom(copy); // (a diagnostic mode takes none of the memory that this is about)
			if (Upscale::Of(session_.Now().kind).server == Upscale::Server::InFrame) return SetUpInFrame(copy);
			return MakeRoom(copy) && SetUp(copy);
		});
	}
	return answer;
}
bool Upscaler::ReadyFor(const CapturedFrame& frame) {
	const auto built = session_.BuiltFor();
	if (!built) return true;
	const Upscale::FrameNumbers n = TrialOf(frame);
	const Upscale::NetworkSize  size {n.render, n.output};
	if (size == *built) {
		sizes_.Taken();
		return true;
	}
	if (sizes_.Due(size, MonoSec())) session_.AskBuild(n);
	return false;
}
void Upscaler::TooSmallFor(const FrameFit::TooSmall& frame) {
	if (Upscale::StopAhead(session_.Now())) return;
	if (fit_.Missed(frame.output, frame.need, frame.have)) AskStop(); // (between frames; the next invocation sets it up with the new needs)
}

// ---- The start, on its own thread ----
// What the network is told of the frames it will get. `packet_flags`: a PSSR packet's own conventions (Pssr::UpscalerFlags); 0 on the other routes.
uint32_t Upscaler::CreateFlags(uint32_t packet_flags) {
	// HDR, depth inverted, infinite far, dynamic resolution. No auto exposure: the title's FSR3 reads its default exposure
	// (FidelityFX's 1x1 R32G32 "DefaultExposure", 0 = exposure 1) with the title's own pre-exposure.
	// (HDR, inverted and infinite depth are not verified from the title's context flags.)
	uint32_t    flags = 0x1u | 0x8u | 0x10u | 0x40u;
	const auto& taa   = title_.Profile().taa;
	if (taa && taa->creation_flags != 0) flags = taa->creation_flags; // (the TAA title's depth / HDR conventions)
	title_.MeasuredFlags(&flags); // (a calibrated static TAA: its measured depth convention)
	last_pass_.store(title_.LastPassIsHdr() ? LastPass::Hdr : LastPass::Sdr);
	const bool display_colours = title_.LastPassScene().display_colours && choices_.UpscalesAtLastPass();
	if (display_colours && title_.ExactInputs() != nullptr) {
		// The display-referred scene is gamma-encoded; FidelityFX's LDR default is linear. FSR 4 (HLX FSR 4
		// and Full) gets the perceptual-colour flag: PPSA38500's calibrated 0x79 becomes 0x158. DLSS (its LDR mode expects
		// encoded colour already) and FSR 3.1.6 (Kyty) get 0x58, as without the switch. (David's 68c0ce0f5.)
		flags = Upscale::DisplayFlags(flags, Upscale::Of(session_.Now().kind).told_encoded);
	} else if (display_colours) {
		flags &= ~(0x1u | 0x20u); // (display-referred scene: no HDR, no auto exposure)
	}
	if (const auto& wanted = title_.Switches().helper.flags) flags = *wanted;
	if (packet_flags != 0) flags = packet_flags;
	flags_.store(flags, std::memory_order_release);
	return flags;
}
// What the images for a PSSR packet are to hold: the packet's render size; on a base-console entry whose title sets its own render size
// frame by frame (loader/pssrUnlock.h DynamicInputs, PPSA07631), at least the largest size its dynamic resolution allows
// now, so the size can change without a new layout (as the TAA route lays out for dynamic resolution). Never more than the output, which can be a smaller one.
Size Upscaler::PacketRender(const CapturedFrame& s) const {
	const Size largest = emulator_.pssr_session().own_render_size ? emulator_.pssr_largest_render() : Size {};
	// More than the game said that it would render: what it said is no measure, and to follow it size by size would start the upscaler again with each.
	if (largest != Size {} && (s.n.render.w > largest.w || s.n.render.h > largest.h)) return s.n.output;
	return {std::max(s.n.render.w, std::min(largest.w, s.n.output.w)), std::max(s.n.render.h, std::min(largest.h, s.n.output.h))};
}
// What the layout of the shared images depends on, for the invocation that starts the upscaler.
Upscale::LayoutFacts Upscaler::FactsOf(const CapturedFrame& s) const {
	const auto&          title = title_.Profile();
	Upscale::LayoutFacts f;
	for (unsigned i = 0; i < kResCount; i++) {
		if (i == kExposure) continue;
		const auto& r  = s.res[i];
		auto&       to = f.source[static_cast<size_t>(RoleOf(i))];
		to.extent      = Gpu::SizeOf(r.t);
		to.format      = static_cast<uint32_t>(r.t.Format());
		to.present     = r.present;
		// (a velocity that mv_ue4.s converts is read through its own T#: its format was checked at the capture)
		to.usable = r.present && (title.RebuildsMotion() && i == kMotion ? Gpu::Plain2DShape(r.t) : Gpu::Plain2D(r.t));
	}
	f.output       = s.n.output;
	f.upscales     = choices_.Upscales();
	f.output_lines = static_cast<uint32_t>(Control::TargetLines(choices_.Now(), Titles::kFullLines)); // (2160: all of the output, whatever that is)
	if (const auto level = Titles::LevelSize(choices_.Now().level); level.w != 0 && (f.output == Titles::kFullOutput || title_.SizedAtStart())) {
		f.fixed_render = level;
	}
	f.target = choices_.Target();
	f.packet = s.stage == kPssrStage;
	if (f.packet && ReadsSceneInPlace() && choices_.KeepsOutput(choices_.Now())) f.output_lines = Titles::kFullLines;
	if (f.packet) {
		f.packet_render       = PacketRender(s);
		f.packet_keeps_output = title_.Switches().pssr.tonemap;
	}
	f.taa              = title.taa.has_value();
	f.own_reactive     = title_.ExactInputs() != nullptr;
	f.motion_two       = title.TaaIsDraw();
	f.motion_rebuilt   = title.RebuildsMotion();
	f.before_last_pass = choices_.UpscalesAtLastPass();
	if (f.before_last_pass && Upscale::Of(session_.Now().kind).server == Upscale::Server::InFrame) {
		f.colour_in_place = true;
		f.output_format   = title_.LastPassScene().scene_format; // (the draw that shows the picture takes it for the scene)
	}
	return f;
}
void Upscaler::LogLayout(const Upscale::LayoutFacts& facts, const Upscale::Fit& fit, const Upscale::ImageLayout& layout) {
	using Note         = Upscale::OutputNote;
	const auto &colour = layout_.region[kColor], &output = layout_.region[kOutput];
	if (facts.packet && layout.note == Note::Scaled) {
		LogJson("{\"event\":\"pssr_upscale_to\",\"size\":[%u,%u],\"render_max\":[%u,%u]}", output.w, output.h, colour.w, colour.h);
	} else if (facts.packet && layout.note != Note::None) {
		LogJson("{\"event\":\"hlx_output_kept\",\"route\":\"pssr\",\"why\":\"%s\",\"render_max_h\":%u,\"output_h\":%u}",
		        layout.note == Note::KeptForBridge ? "tonemap bridge" : "render above output", colour.h, facts.output_lines);
	} else if (layout.note == Note::KeptForRender && !output_kept_told_.exchange(true)) {
		LogJson("{\"event\":\"hlx_output_kept\",\"why\":\"render above output\",\"render\":[%u,%u],\"output_h\":%u}", facts.fixed_render.w,
		        facts.fixed_render.h, facts.output_lines);
	}
	if (fit.on) {
		LogJson("{\"event\":\"upscaler_fit\",\"bytes\":%llu,\"bytes_without\":%llu,\"saved_mib\":%.1f,\"color\":[%u,%u],\"output\":[%u,%u],"
		        "\"output_from_extent\":%d,\"grows\":%d}",
		        static_cast<unsigned long long>(layout.bytes), static_cast<unsigned long long>(layout.bytes_unfitted),
		        (static_cast<double>(layout.bytes_unfitted) - static_cast<double>(layout.bytes)) / 1048576.0, colour.w, colour.h, output.w, output.h,
		        layout.output_as_target ? 1 : 0, fit_.Grows());
	}
}

// What is counted is what will be laid out (SetUp), for this frame's images and output.
Upscaler::Lines Upscaler::LinesFor(const CapturedFrame& s) const {
	const auto facts  = FactsOf(s);
	const auto layout = Upscale::Plan(facts, fit_.Need());
	return {.render = static_cast<int>(layout.At(facts.colour_in_place ? Upscale::Role::Depth : Upscale::Role::Colour).h), .output = static_cast<int>(layout.At(Upscale::Role::Output).h)};
}
// Before anything is allocated: the title's own FSR3 gives its memory back first, and a start that would not fit even then does not happen (the title's
// own upscaler goes on, untouched).
bool Upscaler::MakeRoom(const CapturedFrame& s) {
	if (!choices_.Upscales()) return true;
	const auto up       = choices_.Now().upscaler;
	const bool packet   = s.stage == kPssrStage;
	const bool own_fsr3 = !title_.Profile().taa && !packet;
	if (own_fsr3 && title_.Switches().game_fsr3.lend_memory) { // (its images are located some 60 frames after the check that lets a start happen)
		const double until = MonoSec() + 5.0;
		while (!game_memory_.Located() && MonoSec() < until && !game_ends_) std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	const auto [render_h, output_h] = LinesFor(s);
	const auto fits = [&, r = render_h, o = output_h](long frames) { return RoomFor(up, r, o, game_memory_.MiB() + frames) == Memory::Room::Fits; };
	// Frame generation gives way (memory/order.h), unless even that is not enough. It takes the presenter's next flip and those until the GPU is done with the
	// guides; a game that does not flip meanwhile is not waited for longer than that.
	const auto& stage = guides_.Stage();
	if (stage.Holds() && !fits(stage.HeldMiB())) {
		session_.RefuseForMemory();
		return false;
	}
	takes_.store(session_.Now().generation, std::memory_order_release);
	for (int i = 0; i < 150 && !game_ends_ && !Memory::MayTake(Memory::Stage::Upscaler, {.framegen_holds = stage.Holds()}); i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	if (!fits(0)) {
		session_.RefuseForMemory();
		return false;
	}
	holds_mib_.store(std::max(0L, NeedMiB(up, render_h, output_h)));
	counted_ = {up, TableMiB(up, render_h, output_h)};
	game_memory_.Give();
	return true;
}
Upscale::FrameNumbers Upscaler::NumbersOf(const CapturedFrame& s) const {
	const auto&           out = layout_.region[kOutput];
	Upscale::FrameNumbers n   = s.n;
	n.render                  = {s.dims[kColor][0], s.dims[kColor][1]};
	n.output                  = {std::min(s.dims[kOutput][0], out.w), std::min(s.dims[kOutput][1], out.h)}; // (the output resolution setting)
	return n;
}
void Upscaler::Sharpen(Upscale::FrameNumbers& n) const {
	const int sharp = choices_.Now().sharpness;
	if (sharp < 0) return; // (a TAA title passes none)
	n.sharpen   = sharp > 0 ? 1u : 0u;
	n.sharpness = static_cast<float>(sharp) / 10.0f;
}
// For a trial: this frame's numbers, as the server will get the first real one's.
Upscale::FrameNumbers Upscaler::TrialOf(CapturedFrame s) const {
	SetExtents(s);
	Upscale::FrameNumbers n = NumbersOf(s);
	if (choices_.UpscalesAtLastPass()) n.output = {layout_.region[kOutput].w, layout_.region[kOutput].h}; // (its TAA's output is as small as the scene)
	n.reset = 1u;
	Sharpen(n);
	(void)Upscale::UsableNumbers().Mend(n);
	return n;
}
void Upscaler::TakeLayout(const Upscale::ImageLayout& layout) {
	for (unsigned i = 0; i < kResCount; i++) layout_.region[i] = i == kExposure ? Gpu::LinearPlane {} : layout.At(RoleOf(i));
	layout_.output_as_target = layout.output_as_target;
}
// Once there is room: the shared images laid out for this frame's kind, and the server that makes them.
bool Upscaler::SetUp(const CapturedFrame& s) {
	if (!page_.Open()) return false;
	const auto facts  = FactsOf(s);
	const auto fit    = choices_.Upscales() ? fit_.Need() : Upscale::Fit {};
	const auto layout = Upscale::Plan(facts, fit);
	TakeLayout(layout);
	if (facts.packet) {
		packet_output_w_.store(facts.output.w);
		packet_output_h_.store(facts.output.h);
		choices_.OutputKept(choices_.Now(), layout.note == Upscale::OutputNote::KeptForRender);
	}
	LogLayout(facts, fit, layout);
	const auto mode  = choices_.Mode();
	uint64_t   bytes = layout.bytes;
	if (mode == Control::Mode::Off) {
		bytes = 0; // (the choice went back to the title's own upscaler during the start: a stop follows)
	} else if (mode == Control::Mode::Hlx) {
		const auto images = bytes == 0 ? std::nullopt
		                               : session_.Connect({.layout       = layout,
		                                                   .create_flags = [this, flags = facts.packet ? s.pssr_flags : 0u] { return CreateFlags(flags); },
		                                                   .pipelining   = !facts.packet,
			                                                   .trial        = TrialOf(s)});
		if (!images) {
			LogJson("{\"event\":\"error\",\"what\":\"hlx server\",\"bytes\":%llu}", static_cast<unsigned long long>(bytes));
			return false;
		}
		for (size_t k = 0; k < std::size(kWireOrder); k++) layout_.image[kWireOrder[k]] = (*images)[k];
		BeginHistory(); // (what the network has now is the trial's)
		if (title_.Switches().diagnostics.dump_count != 0) (void)SetUpStaging(bytes); // (without it the dump says so)
	} else if (!SetUpStaging(bytes)) {
		return false;
	}
	LogJson("{\"event\":\"device\",\"mode\":\"%s\",\"control_va\":\"0x%llx\",\"staging_va\":\"0x%llx\",\"staging_bytes\":%llu}",
	        Control::Name(choices_.Mode()), static_cast<unsigned long long>(page_.Page().Va()), static_cast<unsigned long long>(staging_.Va()),
	        static_cast<unsigned long long>(bytes));
	return true;
}
// One without a server of its own. It says itself how much memory it takes, so there is room to be made only once it is asked.
// "Upscale to" is `makes`, and the game's pictures are larger: an upscaler does not make one smaller, so it makes the whole output, as every other does
// (Upscale::OutputNote::KeptForRender). A game that moves its render size may have been below it at the start; once it was above, this holds until the player
// chooses another size or OutputFreed ends it, or the upscaler would start again with every turn.
bool Upscaler::KeepsOutput(const CapturedFrame& s, Size makes) const {
	const Size render = PacketRender(s);
	return render.w > makes.w || render.h > makes.h || choices_.KeepsOutput(choices_.Now());
}
// Each end of the hold costs a start of the upscaler, and its next turn another one: about a second of plainly scaled pictures for each, more with one that has a
// process of its own. A render size that follows the load comes and goes within seconds; after a minute without one that is larger it is another scene or mode of the
// game, and at worst there are two starts a minute. (The row says "a minute" too: beta/image-options.json, render_larger.)
bool Upscaler::OutputFreed(const CapturedFrame& s) {
	constexpr double kSmallForSec = 60;
	const auto       now          = choices_.Now();
	const Size       render = PacketRender(s), makes = Upscale::AtLines(s.n.output, static_cast<uint32_t>(Control::TargetLines(now, static_cast<int>(s.n.output.h))));
	if (!choices_.KeepsOutput(now) || render.w > makes.w || render.h > makes.h) {
		small_since_ = 0;
		return false;
	}
	const double time = MonoSec();
	if (small_since_ == 0) small_since_ = time;
	if (time - small_since_ < kSmallForSec) return false;
	small_since_ = 0;
	choices_.OutputKept(now, false);
	LogJson("{\"event\":\"hlx_output_freed\",\"route\":\"pssr\",\"render_max_h\":%u,\"output_h\":%u}", render.h, makes.h);
	AskStop();
	BeginHistory();
	return true;
}
bool Upscaler::MadeInFrame(const CapturedFrame& s) {
	if (PacketOutput() != s.n.output || color_space_.load() != s.pssr_color_space) return false;
	const Size makes = in_frame_makes_.load();
	if (makes == Size {} || (s.n.render.w <= makes.w && s.n.render.h <= makes.h)) return true;
	choices_.OutputKept(choices_.Now(), true);
	return false;
}
bool Upscaler::SetUpInFrame(const CapturedFrame& s) {
	if (game_ends_) return false;
	layout_ = {};
	if (choices_.UpscalesAtLastPass()) return SetUpAtLastPass(s);
	packet_output_w_.store(s.n.output.w);
	packet_output_h_.store(s.n.output.h);
	color_space_.store(s.pssr_color_space);
	const auto room = [&](uint64_t bytes) -> std::string {
		TakeAsked(s, bytes);
		const bool there = MakeRoom(s);
		return game_ends_ ? "the game ends" : there ? "" : "there is too little memory for it";
	};
	const auto now  = choices_.Now();
	const int  full = static_cast<int>(s.n.output.h), lines = Control::TargetLines(now, full); // ("Upscale to")
	Size       makes = lines < full ? Upscale::AtLines(s.n.output, static_cast<uint32_t>(lines)) : Size {};
	const bool kept  = makes != Size {} && KeepsOutput(s, makes);
	if (kept) {
		LogJson("{\"event\":\"hlx_output_kept\",\"route\":\"pssr\",\"why\":\"render above output\",\"render_max_h\":%u,\"output_h\":%d}", PacketRender(s).h, lines);
		makes = {};
		choices_.OutputKept(now, true);
	}
	in_frame_makes_ = makes, output_kept_ = kept;
	const auto& qssr = title_.Switches().qssr;
	if (!session_.StartInFrame({.output         = s.n.output,
	                            .color_space    = s.pssr_color_space,
	                            .although       = choices_.Although(),
	                            .makes          = makes,
	                            .format         = Gpu::FormatOf(s.res[kOutput].t),
	                            .resizes_itself = qssr.resize == Control::QssrResize::Own},
	                           room)) {
		return false;
	}
	choices_.InFrameRan();
	BeginHistory();
	return true;
}
// The same at the game's last pass. There the picture goes into an image that the game's draw reads in the place of its scene, and depth and motion are copies from the
// game's TAA, for the game uses their memory again before this pass: three images of Kyty's, made in one piece when there is room for them and for the upscaler.
constexpr unsigned kLastPassImages[] = {kDepth, kMotion, kOutput};

uint64_t Upscaler::LastPassBytes() const { // 0: one of them cannot be made
	uint64_t all = 0;
	for (const unsigned i: kLastPassImages) {
		const auto&    plane = layout_.region[i];
		const uint64_t bytes = plane.bytes != 0 ? Gpu::TiledBytes({plane.w, plane.h}, plane.format) : 0;
		if (bytes == 0) return 0;
		all += bytes;
	}
	return all;
}
bool Upscaler::MakeLastPassImages() {
	Gpu::OwnedBuffer memory;
	if (!memory.Create(LastPassBytes(), false)) return false;
	uint64_t at = memory.Va(); // (2 MiB aligned)
	auto     images = layout_.image;
	for (const unsigned i: kLastPassImages) {
		const auto& plane = layout_.region[i];
		images[i]         = Gpu::TiledTexture(at, {plane.w, plane.h}, plane.format);
		at += Gpu::TiledBytes({plane.w, plane.h}, plane.format);
	}
	if (!images_.Adopt(std::move(memory))) return false;
	layout_.image = images;
	return true;
}
bool Upscaler::SetUpAtLastPass(const CapturedFrame& s) {
	if (!page_.Open()) return false;
	const auto facts  = FactsOf(s);
	const auto layout = Upscale::Plan(facts, {});
	TakeLayout(layout);
	LogLayout(facts, {}, layout);
	(void)CreateFlags(0); // (what the images mean, for the frames to come)
	const auto& picture = layout_.region[kOutput];
	packet_output_w_.store(picture.w);
	packet_output_h_.store(picture.h);
	color_space_.store(0);
	const auto room = [&](uint64_t bytes) -> std::string {
		const uint64_t images = LastPassBytes();
		if (images == 0) return "one of the game's images has a format that Kyty cannot make";
		TakeAsked(s, bytes + images);
		const bool there = MakeRoom(s);
		return game_ends_ ? "the game ends" : !there ? "there is too little memory for it" : MakeLastPassImages() ? "" : "its images could not be made";
	};
	if (!session_.StartInFrame({.output = {picture.w, picture.h}, .although = choices_.Although(), .format = picture.format}, room)) {
		(void)images_.Drop();
		layout_ = {};
		return false;
	}
	choices_.InFrameRan();
	LogJson("{\"event\":\"in_frame_images\",\"render\":[%u,%u],\"output\":[%u,%u],\"format\":%u,\"mib\":%.1f}", layout_.region[kDepth].w, layout_.region[kDepth].h, picture.w,
	        picture.h, picture.format, static_cast<double>(LastPassBytes()) / static_cast<double>(kMiB));
	BeginHistory();
	return true;
}
void Upscaler::GameWillEnd() {
	double first = 0;
	(void)asked_to_end_.compare_exchange_strong(first, MonoSec());
	game_ends_ = true; // (a start that has not looked yet starts nothing; one that has is seen in GameEnds)
	if (Upscale::Of(session_.Now().kind).server == Upscale::Server::InFrame) session_.AskStop();
}
void Upscaler::GameEnds() {
	constexpr double kMostSec = 2;
	GameWillEnd();
	const auto run = [this] { return session_.Now(); };
	if (Upscale::Of(run().kind).server != Upscale::Server::InFrame) return;
	const auto over = [&] { return Upscale::MayStart(run()) || run().phase == Upscale::Phase::Failed || run().phase == Upscale::Phase::Waiting; };
	while (!over() && MonoSec() - asked_to_end_.load() < kMostSec) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	if (over()) return;
	LogJson("{\"event\":\"in_frame_not_stopped\",\"why\":\"%s\"}", run().phase == Upscale::Phase::Starting ? "it is still starting" : "the GPU has not finished its pictures");
}
void Upscaler::EndsWithTheGpuIdle() {
	game_ends_ = true;
	if (auto* const server = InFrame(); server != nullptr) server->EndsWithTheGpuIdle();
}
void Upscaler::GameEndedWithTheGpuIdle() {
	if (asked_to_end_.load() != 0) EndsWithTheGpuIdle();
}
bool Upscaler::SetUpStaging(uint64_t bytes) { // (a diagnostic mode, or dumps. One that is there is used again: it is never freed, so a restart must not add one)
	if (bytes == 0 || (staging_.Size() < bytes && !staging_.Create(bytes, false))) {
		LogJson("{\"event\":\"error\",\"what\":\"staging buffer\",\"bytes\":%llu}", static_cast<unsigned long long>(bytes));
		return false;
	}
	if (title_.Switches().diagnostics.fill_staging) { // a recognisable pattern: a dump still showing it means no pack dispatch wrote there
		staging_.Sync(true, false);
		std::memset(staging_.Cpu(), 0xAB, bytes);
		staging_.Sync(false, false);
	}
	return true;
}
void Upscaler::ImagesGone() {
	layout_.image            = {};
	layout_.output_as_target = false;
	made_lines_              = 0;
}

// ---- Memory ----
long Upscaler::NeedMiB(UpscalerKind upscaler, int render_h, int output_h) const {
	if (const auto asked = in_frame_asked_.load(); Upscale::Of(upscaler).server == Upscale::Server::InFrame && asked.mib != 0 && asked.output == output_h &&
	    (asked.render == render_h || title_.PssrSession())) { // (there its context is for the output alone)
		return asked.mib; // (its own word is better than the table's)
	}
	return Memory::CountedAgain(TableMiB(upscaler, render_h, output_h), LastTook(upscaler));
}
int Upscaler::TableMiB(UpscalerKind upscaler, int render_h, int output_h) const {
	const int mib = Control::UpscalerNeedMiB(upscaler, render_h, output_h, fit_.On());
	return mib >= 0 && Upscale::Of(upscaler).server == Upscale::Server::InFrame && !title_.PssrSession() ? mib + Control::LastPassImagesMiB(render_h, output_h, title_.LastPassScene().scene_format) : mib;
}
void Upscaler::TakeAsked(const CapturedFrame& s, uint64_t bytes) {
	const auto lines = LinesFor(s);
	in_frame_asked_.store({static_cast<uint16_t>(lines.render), static_cast<uint16_t>(lines.output), static_cast<int32_t>((bytes + kMiB - 1) / kMiB)});
}
void Upscaler::BroughtBack(long mib, bool short_of_memory) {
	const auto took = Memory::Measured(counted_.mib, mib);
	if (took.measured == 0) return;
	auto& last = took_[static_cast<size_t>(counted_.upscaler)];
	if (const auto was = last.load(); short_of_memory && was.counted == took.counted && was.measured > took.measured) return; // (the game has taken the rest)
	last.store(took);
	LogJson("{\"event\":\"upscaler_took\",\"upscaler\":\"%s\",\"counted_mib\":%d,\"mib\":%d}", UpscalerName(counted_.upscaler), took.counted, took.measured);
}
Memory::Room Upscaler::RoomFor(UpscalerKind upscaler, int render_h, int output_h, long given_back) const {
	const auto ms   = Memory::ReadSystemMemory(true);
	const long need = NeedMiB(upscaler, render_h, output_h);
	const auto room = title_.Switches().helper.room_guard ? Memory::Judge(ms, need, given_back) : Memory::Room::Fits;
	LogJson("{\"event\":\"upscaler_room\",\"where\":\"start\",\"upscaler\":\"%s\",\"render_h\":%d,\"output_h\":%d,\"answer\":\"%s\",\"need_mib\":%ld,"
	        "\"given_back_mib\":%ld,\"available_mib\":%ld,\"swappable_mib\":%ld,\"gpu_mib\":%ld,\"gpu_limit_mib\":%ld}",
	        UpscalerName(upscaler), render_h, output_h, Memory::Name(room), need, given_back, ms.available, ms.swappable, ms.gpu, ms.gpu_limit);
	return room;
}
// ---- The watch: a thread of its own, from the first start on ----
// It reads four times a second what memory there is: while the upscaler starts and runs, whether that is too little for it to stay, and while it waits for memory,
// whether there is enough again. The frame worker cannot, which may be waiting for a server that is late for just that reason. At any other time it sleeps.
void Upscaler::WatchFrom(const CapturedFrame& s) { // (a start's own thread)
	std::call_once(watch_started_, [this] { std::thread([this] { Watch(); }).detach(); });
	{
		std::lock_guard lock(watch_mutex_);
		begins_ = s;
	}
	watch_wakes_.notify_one();
}
void Upscaler::Watch() {
	for (bool looks = false;;) {
		if (looks) std::this_thread::sleep_for(std::chrono::milliseconds(250)); // (memory/pressure.h)
		{
			std::unique_lock lock(watch_mutex_);
			if (!looks) watch_wakes_.wait(lock, [this] { return begins_.has_value(); });
			if (begins_) watched_.frame = *std::exchange(begins_, std::nullopt); // (the next start can come between two looks)
		}
		looks = Look();
	}
}
// False: there is nothing to look at before the next start.
bool Upscaler::Look() {
	using Upscale::Phase;
	const auto run = session_.Now();
	if (run.generation != watched_.run) {
		if (run.kind != watched_.kind) watched_.back = watched_.late = Memory::ReturnRule(Memory::ReturnRule::kUpscaler);
		watched_.run      = run.generation;
		watched_.kind     = run.kind;
		watched_.pressure = {};
		watched_.lost     = false;
	}
	const bool guards = title_.Switches().helper.room_guard;
	switch (run.phase) {
		case Phase::Off:
		case Phase::Failed: return false;
		case Phase::Draining:
		case Phase::Stopping: return true;
		case Phase::Waiting: return choices_.Upscales() && LookForItsReturn(run);
		case Phase::Starting:
		case Phase::Running:
		case Phase::Building: break;
	}
	(void)tier_.Look(MonoSec()); // which shader set it has taken: that is in a file too
	if (run.phase == Phase::Running) watched_.back.Runs(), watched_.late.Runs();
	if (guards) LookAtTheRun(run);
	return true; // (also without the guard: it may be late, and is to come back then)
}
// Too little is left for it: it gives its memory back. The game's own upscaler takes over, or plain scaling where that has no memory.
void Upscaler::LookAtTheRun(const Upscale::Machine& run) {
	const auto now = Memory::ReadSystemMemory(true);
	session_.NoteMemory(now);
	if (run.phase == Upscale::Phase::Starting) return; // (it is not interrupted)
	const bool frames = guides_.Stage().Holds();
	if (!watched_.pressure.TooMuch(now, frames) || !session_.GiveWay(run.generation)) return;
	LogJson("{\"event\":\"upscaler_gives_way\",\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gpu_mib\":%ld,\"framegen_holds\":%d}", now.available,
	        now.swappable, now.stall, now.gpu, frames ? 1 : 0);
}
// It was refused its memory, or has lost it. There is to be room for what it took when it last ran, with what a start gives back; then the next frame starts it,
// and that start looks once more (MakeRoom). One that was only late waits for its time to pass, by a count of its own, whatever memory there is or is waited for:
// that was not its fault, and whether there is room its start sees.
bool Upscaler::LookForItsReturn(const Upscale::Machine& run) {
	constexpr double kToldSec = 60.0;
	constexpr int    kSoon    = 40; // checks: 10 s. What frame generation could take now it would soon have to give back
	using Wait                = Memory::ReturnRule::Wait;
	const auto [render_h, output_h] = LinesFor(watched_.frame); // (by the choices of now: the player may have taken a smaller picture)
	const long need = run.no_room ? std::max(0L, NeedMiB(run.kind, render_h, output_h)) : 0, back = game_memory_.MiB() + guides_.Stage().HeldMiB();
	auto&      rule = run.no_room ? watched_.back : watched_.late;
	if (!std::exchange(watched_.lost, true)) {
		rule.Lost(need);
		watched_.told = 0;
	}
	const auto now  = Memory::ReadSystemMemory(true);
	const auto wait = rule.StillWaits(run.no_room ? now : Memory::SystemMemory {}, need, back); // (nothing known: nothing in the way)
	const auto log  = [&](const char* event) {
		LogJson("{\"event\":\"%s\",\"upscaler\":\"%s\",\"why\":\"%s\",\"calm_s\":%.0f,\"need_mib\":%ld,\"given_back_mib\":%ld,\"available_mib\":%ld,"
		        "\"stall\":%.1f,\"gpu_mib\":%ld,\"gpu_limit_mib\":%ld}",
		        event, UpscalerName(run.kind), Memory::Name(wait), rule.CalmSec(), need, back, now.available, now.stall, now.gpu, now.gpu_limit);
	};
	if (wait != Wait::None) {
		soon_.store(wait == Wait::Settling && rule.ChecksLeft() <= kSoon ? run.generation : 0, std::memory_order_release);
		if (watched_.told == 0 || MonoSec() - watched_.told >= kToldSec) {
			watched_.told = MonoSec();
			log("upscaler_waits");
		}
		return true;
	}
	if (session_.RoomAgain(run.generation)) log("upscaler_room_again");
	return false;
}
// After an upscaler has given way in play the game's own does not get back what is lent where that would bring the lack back: plain scaling needs none.
// After a start that was refused, or failed, it does: the game had that memory before, and the system ran with it.
bool Upscaler::GameMemoryFits() const {
	const auto run = session_.Now();
	if (!title_.Switches().helper.room_guard || !run.no_room || run.failed != Upscale::FailedAt::Frame) return true;
	return Memory::Judge(Memory::ReadSystemMemory(true), game_memory_.WholeMiB(), 0) == Memory::Room::Fits;
}
// (An upscaler of Kyty's chosen again meanwhile: the memory would come back beside the helper that starts now. Frames::Decide asks again should that start
// fail.)
void Upscaler::GiveGameMemoryBack() {
	game_memory_.TakeSoon([this] {
		// A helper being stopped goes first (5 s at most): its ~0.5 GB is free before FSR3's memory comes back.
		for (int i = 0; i < 100 && Upscale::StopAhead(session_.Now()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
		if (!Upscale::GameUpscales(session_.Now(), choices_.Upscales())) return Memory::LentMemory::Wish::Unused;
		session_.ForgetServed();
		return GameMemoryFits() ? Memory::LentMemory::Wish::Back : Memory::LentMemory::Wish::NoRoom;
	});
}

void Upscaler::Served(const CapturedFrame& frame, Size picture, float gpu_ms) {
	last_ms_    = gpu_ms;
	made_lines_ = static_cast<int>(picture.h);
	if (session_.ServedInARow() >= 180 && frame.stage != kPssrStage) game_memory_.GiveSoon(); // FSR3's working memory has been idle for ~3 s
}

} // namespace Picture::Run
