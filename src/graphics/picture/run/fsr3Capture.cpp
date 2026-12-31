// A game's own FSR 3: its four jobs, read from guest memory by the game's thread that submits them.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/fsr3Description.h"
#include "graphics/picture/adapters/fsr3Job.h"
#include "graphics/picture/adapters/fsr3Memory.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/drsWatch.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/titleCheck.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)
using Gpu::Read;
} // namespace

// On the game thread, at a dispatch from the profile's verified return address (CaptureHost).
void Frames::CheckCode() {
	const bool ours = Titles::IsProfiledTitle(title_.Profile());
	if (ours) {
		choices_.Load();
		if (const auto& at = title_.Switches().diagnostics.floats_at) Titles::ProbeFloats(*at);
	}
	title_.RunsCode(ours ? Title::Code::Profiled : Title::Code::Other);
}

// The controller has shown the best its mode allows: a row that is a share of it takes its level now. Under an upscaler of Kyty's only where the player has asked: held
// at that lower level the game would never show that a later mode allows more again, and nothing looks (Changes::FindBestAgain); it goes below the level by itself.
// The level in use from here on.
int Frames::BestSizeFound(const Titles::ResolutionTable::Best& best) {
	auto facts       = choices_.Facts();
	facts.best_level = best.level;
	bool             applied = false;
	Control::Choices now;
	// An upscaler that runs is laid out for the level before, unless it takes any: it starts again (as in Changes::ApplyNow, asked for before the level is stored and after).
	const auto stop_old = [&](const Control::Choices& c, bool other_level) {
		if (Upscale::StopNeeded(upscaler_.Session().Now(), other_level && c.upscaler != Control::UpscalerKind::Game && !upscaler_.TakesAnyRenderSize())) upscaler_.AskStop();
	};
	const auto before = choices_.Now();
	const auto next_of = [&](const Control::Choices& c) {
		return best.asked || c.upscaler == Control::UpscalerKind::Game ? Control::AtBestLevel(c, facts) : std::nullopt;
	};
	stop_old(before, next_of(before).has_value());
	choices_.Change([&](Control::Choices& c) { // (decided on what is chosen when it is stored: the menu may change it just now)
		const auto next = next_of(c);
		applied         = next.has_value();
		if (next) {
			c.level  = next->level;
			c.preset = next->preset;
		}
		now = c;
	});
	if (applied) upscaler_.BeginHistory();
	stop_old(now, applied);
	const auto size = Titles::LevelSize(now.level);
	LogJson("{\"event\":\"render_resolution\",\"mode_best\":{\"height\":%u,\"index\":%d,\"level\":%d,\"steady\":%d},\"choice\":\"%s\","
	        "\"level\":%d,\"size\":[%u,%u],\"applied\":%d}",
	        best.lines, best.entry, best.level, best.steady ? 1 : 0, RenderResolution::Key(now.Row()).c_str(), now.level, size.w, size.h, applied ? 1 : 0);
	return now.level;
}

// Game thread, once a frame of the title's own FSR 3, before it picks its render size.
void Frames::FollowGameSize() {
	const auto& title = title_.Profile();
	drs_.Before(title);
	if (const auto& at = title.render_sizes) {
		title_.Table().Frame({.sizes = reinterpret_cast<volatile uint32_t*>(at->sizes),
		                      .held  = reinterpret_cast<volatile int32_t*>(at->held),
		                      .now   = reinterpret_cast<const volatile uint32_t*>(at->now),
		                      .entry = reinterpret_cast<const volatile int32_t*>(at->entry)},
		                     choices_.Now().level, choices_.LastOutput(), [this](const auto& best) { return BestSizeFound(best); });
	}
	drs_.After(title);
}

namespace {
bool IsOfFrame(const std::string& name) { // one of a captured frame's images
	return std::find(std::begin(kNames), std::end(kNames), name) != std::end(kNames);
}
bool Binds(const Fsr3::Bound& b, const Resource& r) { // the image that the dispatch description names
	return b.known && std::memcmp(b.words.data(), r.t.fields, sizeof(r.t.fields)) == 0;
}
// KYTY_NATIVE_UPSCALER_FSR3_RESOURCES: where FSR 3's working memory lies, and how large it is.
void LogImage(uint32_t pass, const Fsr3::Bound& b) {
	const auto  t = b.Image();
	const auto& w = b.words;
	std::string rest;
	for (size_t i = std::size(t.fields); i < w.size(); i++) rest += (rest.empty() ? "" : ",") + std::to_string(w[i]);
	LogJson("{\"event\":\"fsr3_resource\",\"pass\":%u,\"kind\":\"%s\",\"name\":\"%s\",\"handle\":%d,\"base\":\"0x%llx\","
	        "\"size\":[%u,%u],\"format\":%u,\"tile\":%u,\"type\":%u,\"last_level\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u],\"rest\":[%s]}",
	        pass, b.written ? "uav" : "srv", b.name.c_str(), b.index, static_cast<unsigned long long>(t.Base40()), t.Width5() + 1u, t.Height5() + 1u,
	        static_cast<unsigned>(t.Format()), static_cast<unsigned>(t.TileMode()), (w[3] >> 28u) & 0xfu, (w[3] >> 16u) & 0xfu,
	        w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], rest.c_str());
}

// A frame as the dispatch description at `at` begins it. Nothing: it cannot be read.
std::optional<CapturedFrame> ReadDescription(uint64_t at) {
	Fsr3Description::Bytes description;
	if (!Read(at, description.data(), description.size())) return std::nullopt;
	CapturedFrame s;
	s.params = at;
	s.n      = Fsr3Description::Numbers(description);
	for (unsigned i = 0; i < kSourceCount; i++) {
		auto& r = s.res[i];
		std::memcpy(&r.handle, description.data() + Fsr3Description::kImages[i], sizeof(r.handle));
		r.present = r.handle != 0 && Read(r.handle, r.t.fields, sizeof(r.t.fields));
	}
	return s;
}
} // namespace

// What a job says, read from the game's memory before the frames' lock is taken: such a read may wait for one whose holder waits for the work that RECORD owes, and
// RECORD waits for the frames' lock.
struct Frames::ReadJob {
	uint32_t                                pass   = 0;
	uint64_t                                packet = 0, description = 0, shader = 0;
	std::optional<Frame>                    begun; // by a frame's first job
	std::optional<std::vector<Fsr3::Bound>> images;
	bool                                    every = false; // the images of any name have been read, not only the frame's
};
// The images that its working memory can be told from: noted for a second, some frames after the check has passed, then the memory can be lent.
bool Frames::NotesWorkingMemory() const {
	return title_.Switches().game_fsr3.lend_memory && sequence_ >= 60 && sequence_ < 120 && !upscaler_.GameMemory().Located();
}
void Frames::NoteWorkingMemory(const std::vector<Fsr3::Bound>& images, bool every) {
	if (NotesWorkingMemory()) {
		if (!every) return; // (read just before the time came)
		for (const auto& b: images) {
			if (b.known) fsr3_images_.Bound(b.name, b.Image());
		}
	} else if (sequence_ >= 120 && !fsr3_images_.Empty() && !images.empty() && !upscaler_.GameMemory().Located()) {
		upscaler_.GameMemory().SetRanges(fsr3_images_.Lendable());
	}
}
void Frames::LogImagesOnce(uint32_t pass, const std::vector<Fsr3::Bound>& images) {
	const uint32_t bit = 1u << (pass & 31u);
	if (!title_.Switches().diagnostics.fsr3_resources || (logged_jobs_ & bit) != 0 || sequence_ < 120) return;
	for (const auto& b: images) {
		if (b.known) LogImage(pass, b);
		if (b.written) logged_jobs_ |= bit;
	}
}
// Whether the job is the frame's next, and binds the images that the dispatch description names. Empty: so it is; else what is different.
std::string Frames::Differs(const ReadJob& job, Frame& s) const {
	if (s.stage >= std::size(Fsr3::kPasses) || job.pass != Fsr3::kPasses[s.stage]) {
		char why[96];
		std::snprintf(why, sizeof(why), "FSR3 pass %u where pass %u was expected (another FSR3 pass sequence)", job.pass,
		              s.stage < std::size(Fsr3::kPasses) ? Fsr3::kPasses[s.stage] : 99u);
		return why;
	}
	if (!job.images) return "binding count out of range";
	for (const auto& b: *job.images) {
		for (const unsigned i: {kDilatedMotion, kDilatedDepth}) {
			if (job.pass == Fsr3::kPasses[0] && b.written && b.known && b.name == kNames[i]) s.res[i] = {.handle = static_cast<uint64_t>(b.index), .t = b.Image(), .present = true};
		}
		for (unsigned i = 0; i < kSourceCount; i++) {
			const auto& r = s.res[i];
			if (r.present && b.name == kNames[i] && !Binds(b, r)) {
				return "binding " + b.name + " differs from the dispatch description";
			}
		}
	}
	return {};
}

void Frames::CaptureHost(uint64_t pc, uint64_t host_frame, uint64_t packet) {
	const auto& calls = title_.Profile().fsr3;
	if (!calls || !calls->IsExecutorReturn(pc)) return;
	if (title_.Running() == Title::Code::NotChecked) std::call_once(code_checked_, [this] { CheckCode(); });
	if (!choices_.Offered()) return;

	const Fsr3::Job job(host_frame, *calls);
	if (job.OfUpscaler() && job.Pass() == Fsr3::kPasses[0]) FollowGameSize(); // once per invocation
	if (!job.Known()) return;
	ReadJob read {.pass = job.Pass(), .packet = packet, .description = job.Description(), .shader = job.Shader(), .begun = {}, .images = {}};
	read.every = title_.Switches().diagnostics.fsr3_resources || Locked([this] { return NotesWorkingMemory(); });
	if (read.pass == Fsr3::kPasses[0]) {
		idle_.Asked();
		read.begun = ReadDescription(read.description);
	}
	read.images = job.Images(read.every ? [](const std::string&) { return true; } : IsOfFrame);
	TakeJob(read);
}
// ---- Jobs that are not what the profile says ----
// Before the check has passed such a frame is let go, and the game's FSR 3 runs. Afterwards the game's FSR 3 may have no memory when RECORD gets there
// (Memory::LentMemory), and its passes must not run then: the frame is kept, as one that nobody takes, and its passes are dropped like any other's. The
// scene is stretched into its output (Frames::InsertStandIn) where both are known.
void Frames::TakeRefusedJob(const ReadJob& job, Frame& s) {
	s.refused = true;
	if (!job.images) s.res[kOutput].present = false;
	for (const auto& b: job.images.value_or(std::vector<Fsr3::Bound> {})) {
		for (unsigned i = 0; i < kSourceCount; i++) {
			auto& r = s.res[i];
			if (b.name == kNames[i] && !Binds(b, r)) r.present = false;
		}
	}
	if (!Fsr3::MakesPicture(job.pass)) {
		if (s.stage + 1 >= s.job_packets.size()) return NoteStray(job.packet); // (more jobs than a frame that is known)
		s.job_packets[s.stage++] = job.packet;
		return;
	}
	s.stage  = static_cast<uint32_t>(std::size(Fsr3::kPasses));
	s.id     = ++sequence_;
	s.packet = job.packet;
	s.shader = job.shader;
	Queue(std::make_shared<Frame>(s));
	calls_.fetch_add(1, std::memory_order_release);
	building_.erase(job.description); // (what follows, a sharpening pass, is a stray)
}
void Frames::NoteStray(uint64_t packet) {
	if (!DropsPasses() && !upscaler_.GameMemory().Away()) return; // (nobody would ask: SkipDispatch)
	if (strays_.size() >= 32) strays_.pop_front();
	strays_.push_back({packet, sequence_});
	FramesWait();
}
// The game writes its commands to the same places again: one that never came is not mistaken for another packet there.
void Frames::ForgetOldStrays() {
	std::erase_if(strays_, [this](const Stray& s) { return sequence_ - s.frame > 8; });
}
bool Frames::IsStray(uint64_t packet, WrittenNow written) {
	ForgetOldStrays();
	const auto it    = std::find_if(strays_.begin(), strays_.end(), [&](const Stray& s) { return s.packet == packet; });
	const bool found = it != strays_.end();
	if (found) {
		if (written) written->strays.push_back(*it);
		strays_.erase(it);
	}
	FramesWait();
	return found;
}

// The job of one of a frame's passes. With the last one the frame is complete.
void Frames::TakeJob(const ReadJob& job) {
	const QuietLock lock(mutex_);
	if (job.pass == Fsr3::kPasses[0]) {
		if (building_.size() >= 32) building_.clear();
		if (!job.begun && !title_.Verified()) return;
		Frame unread; // (nothing is known of it but that it is there)
		unread.params              = job.description;
		unread.refused             = true;
		building_[job.description] = job.begun.value_or(unread);
	}
	const auto it = building_.find(job.description);
	if (it == building_.end()) { // (its first job has not been seen)
		if (title_.Verified()) NoteStray(job.packet);
		return;
	}
	Frame& s = it->second;
	if (s.refused) return TakeRefusedJob(job, s);
	if (job.images) {
		NoteWorkingMemory(*job.images, job.every);
		LogImagesOnce(job.pass, *job.images);
	}
	if (std::string why = Differs(job, s); !why.empty()) {
		title_.Mismatched(std::move(why));
		if (title_.Verified()) return TakeRefusedJob(job, s);
		building_.erase(it);
		return;
	}
	s.job_packets[s.stage++] = job.packet;
	if (s.stage < std::size(Fsr3::kPasses)) return;
	choices_.OutputIs(s.n.output);
	scene_lines_.Seen(s.n.render.h, GameSec());
	s.id     = ++sequence_;
	s.packet = job.packet;
	s.shader = job.shader;
	title_.Complete(s);
	Queue(std::make_shared<Frame>(s));
	calls_.fetch_add(1, std::memory_order_release);
	building_.erase(it);
}

} // namespace Picture::Run
