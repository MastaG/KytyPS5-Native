#include "graphics/picture/adapters/taa/adapter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include "graphics/picture/adapters/taa/readAhead.h"
#include "graphics/picture/adapters/temporalChecks.h"

namespace Picture::Adapters::Taa {
namespace {
constexpr uint32_t kTaaStage    = 4;               // CapturedFrame::stage
constexpr unsigned kImages[4]   = {kColor, kDepth, kMotion, kOutput};
constexpr double   kImagesLast  = 0.5;             // seconds the last run's images may stand in
constexpr double   kLogEvery    = 5.0;             // seconds between two lines of the counters

const Facts::Taa   kNoTaa;

using Gpu::SizeOf;

unsigned long long Llu(uint64_t v) {
	return static_cast<unsigned long long>(v);
}
} // namespace

Adapter::Adapter(const Facts::TitleProfile& title, const Options& options, Calibration::Calibrator& calibrator)
    : title_(title), taa_(title.taa ? *title.taa : kNoTaa), options_(options), calibrator_(calibrator), diagnostics_(options.diagnostics) {}

// ---- Which pass is it ----
Adapter::Role Adapter::Classify(uint64_t shader, uint64_t hash) const {
	const auto log = [&](const char* event) {
		LogJson("{\"event\":\"%s\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\"}", event, Llu(shader), Llu(hash));
	};
	if (options_.log_shaders) log("taa_candidate");
	if (hash == 0) return Role::Other;
	if (taa_.Is(hash)) {
		log("taa_shader");
		return Role::Taa;
	}
	const auto& readers = taa_.readers;
	if (std::find(readers.begin(), readers.end(), hash) != readers.end()) return Role::Reader;
	if (!taa_.IsDraw() && taa_.converter && hash == taa_.converter->shader) {
		LogJson("{\"event\":\"taa_output_consumer\",\"address\":\"0x%llx\"}", Llu(shader));
		return Role::Converter;
	}
	return Role::Other;
}
Adapter::Role Adapter::RoleOf(uint64_t shader) {
	if (shader == 0) return Role::Other;
	return roles_.Of(shader, [this](uint64_t address, uint64_t hash) { return Classify(address, hash); }).value_or(Role::Other);
}

// The role is looked up once: a look at code that cannot be read now can cost the thread 1.5 ms.
Adapter::Found Adapter::Recognise(const Pass& pass) {
	if (taa_.images.depth_from_target) depth_.Dispatched(pass.shader, pass.ud, pass.have);
	if (taa_.IsDraw() && pass.compute_ring) return {}; // (no draw is read there)
	Found      found;
	const Role role = RoleOf(pass.shader);
	if (taa_.IsDraw()) {
		if (role == Role::Reader) found.run = RunOfDraw(pass);
	} else if (role == Role::Taa) {
		if (options_.began != nullptr) options_.began(pass.packet);
		found.run = Run {.packet = pass.packet, .shader = pass.shader, .ud = UserData(pass.ud, pass.have), .compute_ring = pass.compute_ring};
	} else if (role == Role::Converter) {
		found.converted = Converted(pass);
	} else {
		diagnostics_.OtherPass(pass);
	}
	if (!found.run) return found;
	Count(pass.compute_ring ? Counter::DirectCompute : Counter::DirectGraphics);
	LogCounters();
	found.run->number = Runs();
	return found;
}

std::optional<Run> Adapter::RunOfDraw(const Pass& reader) {
	if ((reader.have & 0xffu) != 0xffu) return std::nullopt;
	Gpu::Texture result; // (the reader's first image)
	std::copy_n(reader.ud, std::size(result.fields), result.fields);
	const auto draw = raster_.AtReader(reader.shader, result);
	if (!draw) return std::nullopt;
	return Run {.packet = reader.packet, .shader = reader.shader, .ud = UserData(draw->ud.data(), draw->have), .result = result, .history = draw->history};
}

std::optional<Resource> Adapter::Converted(const Pass& pass) {
	Resource       out;
	const UserData ud(pass.ud, pass.have);
	if (!ud.Read(taa_.converter->output, out.t.fields, sizeof(out.t.fields), &out.handle) || !Gpu::Plain2D(out.t)) return std::nullopt;
	out.present = true;
	std::lock_guard lock(mutex_);
	converted_ = out;
	return out;
}

bool Adapter::Indirect(uint64_t shader, bool compute_ring) {
	if (RoleOf(shader) != Role::Taa) return false;
	if (options_.began != nullptr && !taa_.IsDraw()) options_.began(0);
	Count(compute_ring ? Counter::IndirectCompute : Counter::IndirectGraphics);
	LogCounters();
	return true;
}

uint64_t Adapter::Runs() const {
	return Counted(Counter::DirectGraphics) + Counted(Counter::DirectCompute);
}

void Adapter::LogCounters() {
	const double now = MonoSec();
	double       last = counters_logged_.load(std::memory_order_relaxed);
	if (now - last < kLogEvery || !counters_logged_.compare_exchange_strong(last, now)) return;
	const auto n = [this](Counter c) { return Llu(Counted(c)); };
	LogJson("{\"event\":\"taa_dispatches\",\"direct_graphics\":%llu,\"direct_compute\":%llu,\"indirect_graphics\":%llu,"
	        "\"indirect_compute\":%llu,\"captured\":%llu,\"read_failed\":%llu,\"inputs_reused\":%llu,\"jitter_predicted\":%llu,\"composite_reused\":%llu}",
	        n(Counter::DirectGraphics), n(Counter::DirectCompute), n(Counter::IndirectGraphics), n(Counter::IndirectCompute), n(Counter::Captured),
	        n(Counter::Unread), n(Counter::InputsReused), n(Counter::JitterPredicted), n(Counter::CompositeReused));
}

// ---- Its images ----
const Gpu::Path& Adapter::OutputPath() const {
	return taa_.images.outputs.size() == 2 ? taa_.images.outputs[outputs_.Shown()] : taa_.images.output;
}

void Adapter::ObserveOutputs(const UserData& ud) {
	if (OutputKnown() || taa_.images.history.empty()) return;
	Gpu::Texture outputs[2], history;
	const auto   read = [&ud](const Gpu::Path& path, Gpu::Texture* t) { return ud.Read(path, t->fields, sizeof(t->fields)); };
	if (!read(taa_.images.outputs[0], &outputs[0]) || !read(taa_.images.outputs[1], &outputs[1]) || !read(taa_.images.history[0], &history)) return;
	outputs_.Observe({outputs[0].Base40(), outputs[1].Base40()}, history.Base40());
}

bool Adapter::ReadImage(const Run& run, unsigned which, CapturedFrame* s) {
	Resource image;
	if (which == kOutput && run.result) {
		image.t = *run.result;
	} else if (which == kDepth && taa_.images.depth_from_target) {
		const auto depth = depth_.For(SizeOf(s->res[kColor].t));
		if (!depth) return false;
		image.t = *depth;
	} else {
		const Gpu::Path& path = which == kColor ? taa_.images.color : which == kDepth ? taa_.images.depth : which == kMotion ? taa_.images.motion : OutputPath();
		if (!run.ud.Read(path, image.t.fields, sizeof(image.t.fields), &image.handle)) return false;
	}
	image.present = true;
	s->res[which] = image;
	return true;
}

bool Adapter::ReadImages(const Run& run, CapturedFrame* s, std::string* refused) {
	bool reused = false;
	for (unsigned i = 0; i < 4 && !reused; i++) {
		if (!ReadImage(run, kImages[i], s)) {
			reused = title_.LastPassHasTable() && TakeLastImages(s);
			Count(reused ? Counter::InputsReused : Counter::Unread);
			if (!reused) {
				*refused = std::string("TAA ") + kNames[kImages[i]] + " could not be read";
				return false;
			}
			continue;
		}
		const auto     format = static_cast<uint32_t>(s->res[kImages[i]].t.Format());
		const uint32_t wanted = taa_.images.formats[i];
		if (wanted != 0 && format != wanted) {
			char why[128];
			std::snprintf(why, sizeof(why), "TAA %s format %u, profile says %u", kNames[kImages[i]], format, wanted);
			*refused = why;
			return false;
		}
	}
	if (title_.LastPassHasTable() && !reused) KeepImages(*s); // (only a real read renews their time, so that a row of failed ones ends)
	return true;
}

// Without this a frame whose tables could not be read would keep the game's TAA, and the picture alternate between it and the upscaler's: a
// quarter of the frames of a game that streams.
bool Adapter::TakeLastImages(CapturedFrame* s) {
	std::lock_guard lock(mutex_);
	if (!last_images_ || MonoSec() - last_images_time_ >= kImagesLast) return false;
	for (unsigned i = 0; i < 4; i++) s->res[kImages[i]] = (*last_images_)[i];
	return true;
}
void Adapter::KeepImages(const CapturedFrame& s) {
	std::lock_guard lock(mutex_);
	last_images_      = {s.res[kColor], s.res[kDepth], s.res[kMotion], s.res[kOutput]};
	last_images_time_ = MonoSec();
}

bool Adapter::TakeConverted(CapturedFrame* s) {
	std::lock_guard lock(mutex_);
	if (!converted_) return false;
	s->res[kOutput] = *converted_;
	return true;
}

// Only this frame's own mask: without one the upscaler gets an empty mask.
void Adapter::ReadMask(const Run& run, const ExactInputs& exact, CapturedFrame* s) const {
	Resource    mask;
	const auto& color = s->res[kColor].t;
	mask.present      = run.ud.Read(exact.mask, mask.t.fields, sizeof(mask.t.fields), &mask.handle) &&
	               ReactiveMaskView(mask.t, color, s->res[kDepth].t, s->res[kMotion].t, s->res[kOutput].t, SizeOf(color));
	if (mask.present) s->res[kReactive] = mask;
}

// ---- Its numbers ----
// In render pixels. `read`: as the constants hold it. When it could not be read, the title's sequence may tell: calculated where it is Kyty's, else as it was a round ago.
std::optional<Jitter> Adapter::KnownJitter(const Run& run, std::optional<Jitter> read, const auto& in_pixels) {
	if (read) {
		jitter_.Add(run.number, *read);
		const Jitter pixels = in_pixels(*read);
		calculated_.Add(run.number, pixels);
		return pixels;
	}
	auto known = calculated_.At(run.number);
	if (!known) {
		if (const auto before = jitter_.Predict(run.number)) known = in_pixels(*before);
	}
	if (known) Count(Counter::JitterPredicted);
	return known;
}
// The title is about to get these steps (loader/taaJitterOrder.h).
void Adapter::JitterRoundBegins(Facts::JitterSteps steps) {
	jitter_.Forget();
	const bool halton = taa_.jitter_order && taa_.jitter_order->places && steps.spread;
	calculated_.Begins(halton ? std::optional(steps) : std::nullopt, halton ? taa_.jitter_order->places->first : 0);
}

// False: the jitter is not known. The upscaler would put this frame's samples in the wrong places.
bool Adapter::ReadNumbers(const Run& run, const Calibration::Findings* found, CapturedFrame* s) {
	const Size color = SizeOf(s->res[kColor].t);
	diagnostics_.Sizes(run, color);
	auto& n  = s->n;
	n.output = ReadSize(taa_.numbers, run.ud, taa_.numbers.output_size, SizeOf(s->res[kOutput].t));
	FillTiming(s);
	n.motion_scale[0] = taa_.numbers.motion_sign * static_cast<float>(n.render.w);
	n.motion_scale[1] = taa_.numbers.motion_sign * static_cast<float>(n.render.h);
	Jitter jitter;
	if (found != nullptr) {
		const auto known = KnownJitter(run, ReadJitter(*found, run.ud), [&](Jitter j) { return InPixels(*found, j, n.render, options_.jitter_measured_at); });
		if (!known) return false;
		jitter            = *known;
		n.motion_scale[0] = static_cast<float>(found->motion.ScaleX(n.render.w));
		n.motion_scale[1] = static_cast<float>(found->motion.ScaleY(n.render.h));
		n.output_scale    = ReadOutputScale(*found, run.ud);
	} else if (!title_.calibration) {
		const auto known = KnownJitter(run, ReadJitter(taa_.numbers, run.ud), [&](Jitter j) { return InPixels(taa_.numbers, j, n.render); });
		if (!known) return false;
		jitter         = *known;
		n.output_scale = ReadOutputScale(taa_.numbers, run.ud);
	} // (else it is still being measured: neither is known, and nothing is replaced)
	n.jitter[0] = jitter.x;
	n.jitter[1] = jitter.y;
	return true;
}

void Adapter::FillTiming(CapturedFrame* s) {
	const double now = MonoSec();
	double       since = 0;
	{
		std::lock_guard lock(mutex_);
		since     = last_run_ == 0 ? 0 : now - last_run_;
		last_run_ = now;
	}
	s->n.frame_ms = since > 0.001 && since < 0.1 ? static_cast<float>(since * 1e3) : 16.6667f;
	s->n.reset    = since == 0 || since > 0.5 ? 1 : 0; // the first one, or after a pause
}

void Adapter::FillCamera(const Run& run, const Route& route, const Calibration::Findings* found, CapturedFrame* s) const {
	s->n.near_plane      = title_.camera.near_plane;
	s->n.far_plane       = title_.camera.far_plane;
	s->n.fov_y           = title_.camera.fov_y;
	s->n.metres_per_unit = 1.0f;
	if (route.exact == nullptr || found == nullptr) return;
	const auto camera = ReadCamera(*found, run.ud, s->n.render);
	if (!camera) return;
	s->camera      = *camera;
	s->live_camera = true;
	const uint32_t flags = route.creation_flags != 0 ? route.creation_flags : Calibration::CreationFlags(*found, taa_.view_depth);
	Upscale::ApplyCameraPlanes(*camera, flags, &s->n.near_plane, &s->n.far_plane, &s->n.fov_y);
}

bool Adapter::IsExact(const Run& run, const ExactInputs& exact, const Calibration::Findings* found, const CapturedFrame& s) {
	const TaaFormats formats {.color = exact.color_format, .depth = exact.depth_format, .motion = exact.motion_format, .output = exact.output_format};
	if (found != nullptr && ValidOffsets(s.n.jitter[0], s.n.jitter[1], s.n.motion_scale[0], s.n.motion_scale[1]) &&
	    ExactViews(formats, s.res[kColor].t, s.res[kDepth].t, s.res[kMotion].t, s.res[kOutput].t, s.n.render)) {
		return true;
	}
	if (inexact_told_.fetch_add(1) < 3) LogJson("{\"event\":\"temporal_reject\",\"source\":%llu,\"why\":\"inputs\"}", Llu(run.number));
	return false;
}

// ---- One run ----
Adapter::Captured Adapter::Capture(const Run& run, const Route& route) {
	const Calibration::Findings* const found = calibrator_.Found(); // (once: it can appear at any moment)
	Gpu::Prefetch                      ahead;
	if (title_.LastPassHasTable()) ReadAhead(&ahead, run.ud, taa_.images, OutputPath(), found, route.exact != nullptr);
	diagnostics_.TaaRun(run);
	ObserveOutputs(run.ud);

	Captured      out;
	CapturedFrame s;
	s.stage     = kTaaStage;
	s.packet    = run.packet;
	s.shader    = run.shader;
	s.source_id = run.number;
	uint32_t keep = 0;
	s.keep_taa    = run.ud.Read(taa_.keep_flag, &keep, sizeof(keep)) && keep != 0;
	if (!run.history.IsNull()) s.raster_history = {.t = run.history, .present = true};

	const bool  read  = ReadImages(run, &s, &out.refused);
	const auto& color = s.res[kColor];
	if (color.present) out.render = s.n.render = ReadSize(taa_.numbers, run.ud, taa_.numbers.render_size, SizeOf(color.t));
	if (!read) return out;
	if (taa_.converter && !TakeConverted(&s)) {
		out.refused = "the pass that converts the TAA's result has not run yet";
		return out;
	}
	if (route.exact != nullptr) ReadMask(run, *route.exact, &s);
	if (taa_.rebuilt_motion && !run.ud.Read(taa_.rebuilt_motion->view, s.mv_view.data(), sizeof(s.mv_view))) {
		out.refused = "TAA motion reconstruction: the view constant buffer could not be read";
		return out;
	}
	if (!ReadNumbers(run, found, &s)) {
		out.refused = "the TAA's jitter could not be read";
		return out;
	}
	if (auto why = jitter_guard_.Refuses({s.n.jitter[0], s.n.jitter[1]})) {
		out.refused = std::move(*why);
		return out;
	}
	if (route.exact != nullptr && !IsExact(run, *route.exact, found, s)) {
		out.refused = "the TAA's images or its jitter are not what the profile's exact inputs say";
		return out;
	}
	FillCamera(run, route, found, &s);
	s.n.pre_exposure = 1.0f;
	out.frame        = std::move(s);
	return out;
}

void Adapter::Taken(const Run& run, const CapturedFrame& s) {
	Count(Counter::Captured);
	diagnostics_.Taken(s, run.compute_ring, Counted(Counter::Unread), title_.base);
}

} // namespace Picture::Adapters::Taa
