#include "graphics/picture/titles/profileReader.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

#include "graphics/picture/base/base.h"
#include "graphics/picture/titles/profileFields.h"

namespace Picture::Titles {
namespace {
using Facts::Json;
using Facts::TitleProfile;

constexpr uint64_t kAny32 = ~0u;
constexpr uint64_t kOffset = ~0u;            // the most a place in the executable is behind its start, or behind another place
constexpr uint64_t kBase   = 0x7f0000000000; // the highest that Kyty would map one: three such offsets further is still an address
constexpr uint32_t kLastRegister = 24; // of 32, for a descriptor in the registers themselves: it takes eight

// ---- adapter ffx_agc_fsr3upscaler_v1: the game has FSR 3 of its own ----

void ReadFingerprint(Fields& runtime, TitleProfile* p) {
	runtime.Each("fingerprint", [p](Fields& f) {
		uint64_t at = 0, value = 0;
		if (!f.Number("rva", 0, kOffset, &at)) return;
		if (f.Number("u64_module_rva", 0, kOffset, &value)) {
			p->fingerprint.push_back({p->base + at, p->base + value, 8});
		} else if (f.Number("u32", 0, kAny32, &value)) {
			p->fingerprint.push_back({p->base + at, value, 4});
		}
	});
}

std::optional<Facts::RenderSizeTable> ReadRenderSizes(Fields& runtime, uint64_t base) {
	Fields   f = runtime.In("resolution_controller");
	uint64_t sizes = 0, renderer = 0, held = 0, entry = 0, sizes_at = 0, now = 0, scale = 0, levels = 0;
	// (Kyty knows one kind, of 16 levels: titles/resolutionTable.h)
	const bool known = f.Word("kind", {"level_table_override"}) == 0 && f.Number("levels", 16, 16, &levels);
	const bool read  = known && f.Number("table_rva", 0, kOffset, &sizes) && f.Number("renderer_rva", 0, kOffset, &renderer) &&
	                  f.Number("override_offset", 0, kOffset, &held) && f.Number("index_offset", 0, kOffset, &entry) &&
	                  f.Number("table_pointer_offset", 0, kOffset, &sizes_at) && f.Number("render_size_rva", 0, kOffset, &now) &&
	                  f.Number("scale_pair_rva", 0, kOffset, &scale);
	if (!read) return std::nullopt;
	return Facts::RenderSizeTable {.sizes    = base + sizes,
	                               .held     = base + renderer + held,
	                               .entry    = base + renderer + entry,
	                               .sizes_at = base + renderer + sizes_at,
	                               .now      = base + now,
	                               .scale    = base + scale};
}

bool ReadFsr3(Fields& runtime, TitleProfile* p) {
	constexpr size_t kMostReturns = 8;
	runtime.Number("module_base", 0, kBase, &p->base);
	Facts::Fsr3Calls f;
	f.executor_returns = runtime.Numbers<uint64_t>("executor_return_rvas", 0, kOffset);
	if (f.executor_returns.size() > kMostReturns) {
		runtime.Note("executor_return_rvas");
		f.executor_returns.resize(kMostReturns);
	}
	for (auto& at: f.executor_returns) at += p->base;
	uint64_t   first = 0, end = 0, header = 0, last_header = 0, back = 0;
	const bool read = runtime.Offset("executor_job_slot", &f.job_slot) && runtime.Offset("executor_backend_slot", &f.backend_slot) &&
	                  runtime.Offset("dispatcher_description_slot", &f.description_slot) && runtime.Pair("dispatcher_range", &first, &end) &&
	                  runtime.Pair("shader_header_range", &header, &last_header);
	f.dispatcher_first = p->base + first;
	f.dispatcher_end   = p->base + end;
	f.header_first     = p->base + header;
	f.header_last      = p->base + last_header;
	if (runtime.Number("dispatcher_return_rva", 0, kOffset, &back) && back != 0) f.dispatcher_return = p->base + back;
	f.header_magic = 0x34333231u; // what FidelityFX's shaders of this kind begin with
	runtime.Number("header_magic", 0, kAny32, &f.header_magic);
	ReadFingerprint(runtime, p);
	p->render_sizes = ReadRenderSizes(runtime, p->base);
	const bool right = read && !f.executor_returns.empty() && f.job_slot < 0 && f.backend_slot < 0 && f.description_slot < 0 &&
	                   f.header_first <= f.header_last && f.dispatcher_first < f.dispatcher_end && !p->fingerprint.empty();
	p->fsr3 = std::move(f);
	return right;
}

// ---- adapters taa_paths_v1 and taa_static_v1: the game has a TAA of its own ----

void ReadFormats(Fields& taa, uint32_t (&formats)[4]) {
	Fields                f        = taa.In("formats");
	constexpr const char* kNames[] = {"color", "depth", "motion", "output"};
	for (int i = 0; i < 4; i++) f.Number(kNames[i], 0, kAny32, &formats[i]);
}

bool ReadImages(Fields& taa, bool found_only, Facts::TaaImages* i) {
	const bool from_target = taa.Word("depth_source", {"depth_target"}) == 0 || found_only;
	i->depth_from_target   = from_target && taa.Get("depth") == nullptr;
	const bool read = taa.Path("color", &i->color) && (i->depth_from_target || taa.Path("depth", &i->depth)) && taa.Path("motion", &i->motion) &&
	                  taa.Path("output", &i->output);
	ReadFormats(taa, i->formats);
	if (!found_only) return read;
	i->outputs = taa.Paths("outputs");
	if (i->outputs.size() == 2) {
		i->history = taa.Paths("history");
	} else if (!i->outputs.empty()) {
		taa.Note("outputs");
		i->outputs.clear();
	}
	return read;
}

// The last thing it answers: whether the jitter's place is named.
bool ReadNumbers(Fields& taa, Facts::TaaNumbers* n) {
	taa.Path("render_size", &n->render_size);
	taa.Path("output_size", &n->output_size);
	n->whole_sizes = taa.Word("size_units", {"uint32"}) == 0;
	{
		Fields scale = taa.In("output_scale");
		if (scale.Path("path", &n->output_scale)) scale.Number("buffer_offset", 0, kAny32, &n->output_scale_at);
	}
	Fields jitter   = taa.In("jitter");
	n->jitter_in_uv = jitter.Word("units", {"uv", "pixels"}) != 1;
	jitter.Pair("sign", n->jitter_sign);
	return jitter.Path("path", &n->jitter);
}

std::optional<Facts::RebuiltMotion> ReadRebuiltMotion(Fields& taa) {
	Fields               f = taa.In("motion_reconstruction");
	Facts::RebuiltMotion m;
	const bool           read = f.Path("view", &m.view) && !m.view.inline_ud && f.Number("clip_to_prev_clip", 0, 0xffff, &m.encoding.matrix_off);
	f.Real("velocity_scale", &m.encoding.velocity_scale);
	f.Real("velocity_bias", &m.encoding.velocity_bias);
	return read && m.encoding.Valid() ? std::optional(m) : std::nullopt;
}

// What the motion image holds. False: that is not said, or not in full.
bool ReadMotion(Fields& taa, Facts::Taa* t) {
	enum { kNotSaid = -1, kCurrentMinusPrevious, kPreviousMinusCurrent, kUe4 };
	const int kind = taa.Word("motion_vectors", {"uv_current_minus_previous", "uv_previous_minus_current", "ue4_velocity_depth_v1"});
	t->numbers.motion_sign = kind == kPreviousMinusCurrent ? 1.0f : -1.0f;
	if (kind == kUe4) t->rebuilt_motion = ReadRebuiltMotion(taa); // (what Kyty makes of it is current minus previous)
	return kind != kNotSaid && (kind != kUe4 || t->rebuilt_motion);
}

void ReadPassesAfter(Fields& taa, Facts::Taa* t) {
	{
		Fields           f = taa.In("output_consumer");
		Facts::Converter c;
		if (f.Hash("shader_hash", &c.shader) && f.Path("output", &c.output)) t->converter = std::move(c);
	}
	uint64_t reader = 0;
	if (!taa.Hash("consumer_shader_hash", &reader)) return; // (this one says that the TAA is a draw)
	t->readers = {reader};
	for (const uint64_t hash: taa.Hashes("consumer_shader_hashes")) {
		if (hash != reader) t->readers.push_back(hash);
	}
	Fields    history = taa.In("draw_history");
	Gpu::Path view;
	if (history.Path("view", &view)) {
		if (view.inline_ud && view.ud <= kLastRegister) t->draw_history.first_register = view.ud;
		else history.Note("view");
	}
	history.Number("format", 1, 127, &t->draw_history.format);
}

std::optional<Facts::ExactInputs> ReadExactInputs(Fields& taa, const uint32_t (&formats)[4]) {
	Fields             f = taa.In("exact_inputs");
	Facts::ExactInputs e {.mask = {}, .color_format = formats[0], .depth_format = formats[1], .motion_format = formats[2], .output_format = formats[3]};
	if (!f.Path("reactive_mask", &e.mask)) return std::nullopt;
	if (std::find(std::begin(formats), std::end(formats), 0u) == std::end(formats)) return e;
	taa.Note("exact_inputs"); // (each of the four formats has to be known)
	return std::nullopt;
}

Facts::CalibrationInputs ReadCalibration(Fields& taa) {
	Facts::CalibrationInputs c;
	Fields                   f = taa.In("constants");
	f.Number("buffer_bytes", 256, 16384, &c.buffer_bytes, 64);
	c.buffers = f.Paths("buffers");
	if (std::erase_if(c.buffers, [](const Gpu::Path& path) { return path.inline_ud; }) != 0) f.Note("buffers");
	c.tables = f.Paths("tables");
	for (auto& path: c.tables) { // the file has the way to a table's address; its first word is one load further
		path.offs.push_back(0);
		path.inline_ud = false;
	}
	taa.Flag("jitter_from_image", &c.jitter_from_image);
	return c;
}

// All of it or nothing: half an order is none.
std::optional<Facts::JitterOrder> ReadJitterOrder(Fields& taa) {
	Fields f = taa.In("jitter_order");
	if (!f.Present()) return std::nullopt;
	constexpr size_t   kJump = 5; // bytes that a jump takes
	constexpr uint8_t  kRcx = 1, kRdx = 2; // the numbers of these registers
	Facts::JitterOrder o;
	auto&              code  = o.code;
	const bool         at    = f.Number("at", 0, kOffset, &code.rva);
	const bool         steps = f.Number("game", 1, o.kLongest, &o.own);
	code.len                 = Loader::PatchBytes(f.Text("from"), code.from);
	if (at && steps && code.len >= kJump && std::equal(std::begin(o.kDivision), std::end(o.kDivision), code.from + code.len - sizeof(o.kDivision))) {
		Fields p = f.In("places");
		if (!p.Present()) return o;
		auto&      places = o.places.emplace();
		const bool found  = p.Number("at", 0, kOffset, &places.code.rva);
		const bool kinds  = p.Number("own", 0, 127, &places.own) && p.Number("halton", 0, 127, &places.halton) && p.Number("first", 0, 1, &places.first) && places.own != places.halton;
		const bool object = p.Number("object", 0, 15, &places.object) && places.object != kRdx && p.Number("kind_at", 0, kOffset, &places.kind_at);
		places.code.len   = Loader::PatchBytes(p.Text("from"), places.code.from);
		// mov ecx, [...], and not by the place of the instruction: Kyty runs these bytes at another one.
		const bool reads = places.code.len >= kJump && places.code.from[0] == 0x8b && (places.code.from[1] >> 3 & 7) == kRcx && (places.code.from[1] & 0xc7) != 0x05;
		if (found && kinds && object && reads) return o;
	}
	taa.Note("jitter_order");
	return std::nullopt;
}

// All of it or nothing, too.
std::optional<Facts::FadePattern> ReadFadePattern(Fields& taa) {
	constexpr size_t kJump = 5; // bytes that a jump takes
	Fields           f     = taa.In("fade_pattern");
	if (!f.Present()) return std::nullopt;
	Facts::FadePattern p;
	const auto         two = [&f](const char* key, uint32_t (&to)[2]) {
		const auto both = f.Numbers<uint32_t>(key, 0, kOffset);
		if (both.size() == 2) std::copy(both.begin(), both.end(), to);
		return both.size() == 2;
	};
	const bool table = f.Number("table", 0, kOffset, &p.table) && f.Hash("table_hash", &p.table_hash);
	p.reads          = f.Numbers<uint32_t>("reads", 0, kOffset);
	p.after_read.len = Loader::PatchBytes(f.Text("after_read"), p.after_read.from);
	p.frame.len      = Loader::PatchBytes(f.Text("frame_code"), p.frame.from);
	const bool frame = f.Number("frame_at", 0, kOffset, &p.frame.rva) && two("records", p.records) && two("indexes", p.indexes);
	int64_t    flags = 0;
	const bool thread = f.Offset("thread_flags", &flags) && f.Number("thread_mask", 1, 0xff, &p.thread_mask) && flags == static_cast<int32_t>(flags);
	p.thread_flags    = static_cast<int32_t>(flags);
	if (table && frame && thread && !p.reads.empty() && p.reads.size() <= p.kMostReads && p.after_read.len != 0 && p.frame.len >= kJump) return p;
	taa.Note("fade_pattern");
	return std::nullopt;
}

std::optional<Facts::NoiseStep> ReadNoiseStep(Fields& taa) {
	constexpr size_t kJump = 5; // bytes that a jump takes
	Fields           f     = taa.In("noise_step");
	if (!f.Present()) return std::nullopt;
	Facts::NoiseStep n;
	const bool       at = f.Number("at", 0, kOffset, &n.at.rva);
	n.at.len            = Loader::PatchBytes(f.Text("from"), n.at.from);
	if (at && n.at.len >= kJump) return n;
	taa.Note("noise_step");
	return std::nullopt;
}

void ReadCamera(Fields& taa, TitleProfile* p) {
	constexpr float kNearOfViewDepth = 0.1f; // the near plane that copy1_rz.s and fg_guides.s convert a distance with
	Fields          f = taa.In("camera");
	f.Real("near", &p->camera.near_plane);
	f.Real("far", &p->camera.far_plane);
	f.Real("fov", &p->camera.fov_y);
	taa.Flag("depth_linear", &p->taa->view_depth);
	if (p->taa->view_depth) p->camera.near_plane = kNearOfViewDepth;
}

// ---- The last pass (runtime.taa.upscale_composite) ----

constexpr uint32_t kDescriptorBytes = 32, kPointerBytes = 8, kSizeBytes = 8; // (kSizeBytes: width and height; their inverses are as many more)

bool ReadTable(Fields& f, Facts::LastPass* pass) {
	Facts::LastPassInputs t;
	const bool            read = f.Number("table_ud", 0, 14, &t.user_data) && f.Number("table_bytes", 40, t.kMostTable, &t.bytes, 4) &&
	                  f.Number("scene_offset", 0, 32, &t.scene, 4) && f.Number("constants_pointer", 0, 56, &t.constants, 8) &&
	                  f.Number("constants_bytes", 32, t.kMostConstants, &t.constants_bytes, 4);
	if (!read || t.scene + kDescriptorBytes > t.bytes || t.constants + kPointerBytes > t.bytes) return false;
	pass->inputs = t;
	return true;
}
// The kind whose constants have the scene: the path to it says where the constants are, too.
bool ReadRoot(Fields& f, Facts::LastPass* pass) {
	Facts::LastPassInputs t {.scene_in_constants = true};
	Gpu::Path             scene;
	const bool            read = f.Path("scene", &scene) && f.Number("table_bytes", kPointerBytes, t.kMostTable, &t.bytes, 4) &&
	                  f.Number("constants_bytes", kSizeBytes + kDescriptorBytes, t.kMostConstants, &t.constants_bytes, 4);
	f.Flag("inverse_size", &t.inverse_size);
	if (!read || scene.offs.size() != 2 || scene.ud > 14) return false;
	t.user_data = scene.ud;
	t.constants = scene.offs[0];
	t.scene     = scene.offs[1];
	const uint32_t before = t.inverse_size ? 2 * kSizeBytes : kSizeBytes; // (what Kyty writes there)
	if (t.constants % kPointerBytes != 0 || t.constants > t.bytes - kPointerBytes) return false;
	if (t.scene % 4 != 0 || t.scene < before || t.scene > t.constants_bytes - kDescriptorBytes) return false;
	pass->inputs = t;
	return true;
}

void ReadHdrPass(Fields& composite, Facts::LastPass* pass) {
	Fields                f = composite.In("hdr");
	Facts::LastPassShader v;
	if (!f.Hash("shader_hash", &v.shader) || !f.Number("scene_format", 1, 127, &v.scene_format)) return;
	f.Flag("display_referred", &v.display_colours);
	pass->hdr          = v;
	pass->keep_taa_hdr = f.Hashes("keep_taa_shader_hashes");
}

Facts::EffectsPass ReadEffectsPass(Fields& composite) {
	Fields             f = composite.In("effects_pass");
	Facts::EffectsPass pass;
	Gpu::Path          scene;
	bool               read = f.Hash("shader_hash", &pass.shader) && f.Number("table_bytes", kDescriptorBytes, pass.kMostTable, &pass.bytes, 4);
	if (f.Path("scene", &scene)) { // by way of a table of pointers; Kyty's copy has both, one behind the other
		read = read && f.Number("root_bytes", kPointerBytes, pass.kMostRoot, &pass.root_bytes, 4) && scene.offs.size() == 2 && scene.ud <= 14 &&
		       scene.offs[0] % kPointerBytes == 0 && scene.offs[0] + kPointerBytes <= pass.root_bytes && scene.offs[1] % 4 == 0 && pass.bytes <= pass.kMostTable - pass.kMostRoot;
		if (!read) return {};
		pass.user_data = scene.ud;
		pass.pointer   = scene.offs[0];
		pass.scene     = scene.offs[1];
	} else {
		read = read && f.Number("table_ud", 0, 14, &pass.user_data) && f.Number("scene_offset", 0, pass.kMostTable - kDescriptorBytes, &pass.scene, 4);
	}
	return read && pass.scene + kDescriptorBytes <= pass.bytes ? pass : Facts::EffectsPass {};
}

std::optional<Facts::LastPass> ReadLastPass(Fields& taa) {
	Fields          f     = taa.In("upscale_composite");
	const int       kind  = f.Word("kind", {"scene_ui_bicubic_v1", "table_bicubic_v1"});
	Facts::LastPass pass;
	if (kind < 0 || !f.Hash("shader_hash", &pass.sdr.shader)) return std::nullopt;
	if (kind == 0 ? !ReadRoot(f, &pass) : !ReadTable(f, &pass)) return std::nullopt;
	pass.effects = ReadEffectsPass(f);
	f.Number("scene_format", 1, 127, &pass.sdr.scene_format);
	f.Flag("display_referred", &pass.sdr.display_colours);
	if (auto counts = f.Numbers<uint32_t>("draw_counts", 3, 6); !counts.empty()) pass.vertex_counts = std::move(counts);
	ReadHdrPass(f, &pass);
	if (kind == 1) pass.keep_taa = f.Hashes("keep_taa_shader_hashes"); // (KeepTaa is for that kind)
	return pass;
}

// ---- PSSR and frame generation ----

Facts::PssrFacts ReadPssr(Fields& runtime) {
	Fields           f = runtime.In("pssr");
	Facts::PssrFacts p;
	f.Flag("pro_packets", &p.pro_packets);
	Fields           scene = f.In("scene_pass");
	Facts::ScenePass pass;
	const bool       read = scene.Number("constants_pointer", 0, 0xffff, &pass.constants, 8) && scene.Number("projection", 0, 0xffff, &pass.projection, 4) &&
	                  scene.Hash("shader_hash", &pass.shader_hash);
	if (read) p.scene_pass = pass;
	return p;
}

std::optional<Facts::ToneTable> ReadToneTable(Fields& runtime) {
	Fields f = runtime.In("tone_table");
	if (!f.Present()) return std::nullopt;
	Facts::ToneTable t;
	const bool       read = f.Word("kind", {"aces_settings_v1"}) == 0 && f.Hash("shader_hash", &t.shader) && f.Number("table_ud", 0, 14, &t.user_data) &&
	                  f.Number("table_bytes", kDescriptorBytes, t.kMostTable, &t.bytes, 4) &&
	                  f.Number("settings_offset", 0, t.kMostTable - 16, &t.settings, 4) && f.Number("constants_pointer", 0, t.kMostTable - kPointerBytes, &t.constants, 8) &&
	                  f.Number("constants_bytes", 4, t.kMostConstants, &t.constants_bytes, 4);
	const bool inside = t.settings + 16 <= t.bytes && t.constants + kPointerBytes <= t.bytes && (t.constants >= t.settings + 16 || t.constants + kPointerBytes <= t.settings);
	return read && inside ? std::optional(t) : std::nullopt;
}

std::optional<Facts::DepthConvention> ReadDepthConvention(Fields& runtime) {
	Fields f = runtime.In("framegen_depth");
	if (!f.Present()) return std::nullopt;
	Facts::DepthConvention d;
	f.Flag("inverted", &d.inverted);
	f.Flag("infinite_far", &d.infinite_far);
	return d;
}

// Where the HUD is, for the way that draws the pass once more with an empty one: registers, as the scene.
bool ReadHudRegister(Fields& hudless, Facts::WithoutHud* w) {
	Gpu::Path          hud {.ud = w->hud_register, .offs = {}, .inline_ud = true};
	hudless.Path("ui", &hud);
	w->hud_register = hud.ud;
	return hud.inline_ud && w->scene.inline_ud && hud.ud <= kLastRegister && w->scene.ud <= kLastRegister;
}

void ReadHdrHudTable(Fields& hudless, Facts::HdrHudTable* to) {
	constexpr uint32_t kDescriptor = 32; // bytes
	Fields             f = hudless.In("hdr_ui_table");
	Facts::HdrHudTable t;
	const bool         read = f.Number("bytes", kDescriptor, t.kMostBytes, &t.bytes, 4) && f.Number("ui_offset", 0, t.kMostBytes - kDescriptor, &t.hud, 4);
	if (read && t.hud + kDescriptor <= t.bytes) *to = t;
}

std::optional<Facts::WithoutHud> ReadWithoutHud(Fields& taa) {
	using Way           = Facts::WithoutHud::Way;
	Fields            f = taa.In("hudless");
	const int         kind = f.Word("encoding", {"srgb_a2b10g10r10", "replay_a2b10g10r10", "rgba8_composite"});
	Facts::WithoutHud w;
	if (kind < 0 || !f.Path("scene", &w.scene) || !f.Hash("composite_shader_hash", &w.composite)) return std::nullopt;
	w.way = kind == 1 ? Way::Replay : kind == 2 ? Way::Display : Way::Scene;
	if (w.way == Way::Replay) return ReadHudRegister(f, &w) ? std::optional(w) : std::nullopt;
	if (w.way == Way::Scene) return w;
	w.other_composites = f.Hashes("composite_shader_hashes");
	w.hdr_composites   = f.Hashes("hdr_composite_shader_hashes");
	if (!w.hdr_composites.empty()) w.hdr_hud_passes = f.Hashes("hdr_ui_blend_shader_hashes");
	if (!w.hdr_hud_passes.empty()) ReadHdrHudTable(f, &w.hdr_table);
	return w;
}

void ReadFrameGeneration(Fields& taa, bool found_only, Facts::FrameGeneration* g) {
	taa.Flag("display_mirror_x", &g->mirrored);
	g->dynamic_only = taa.Word("framegen_cadence", {"dynamic_only"}) == 0;
	if (found_only) taa.Number("guide_lines", 360, 2160, &g->guide_lines);
	g->without_hud = ReadWithoutHud(taa);
}

// `found_only`: the scanner has found the pass in the game's files, and what a run of the game has to show is measured (taa_static_v1).
bool ReadTaa(Fields& runtime, bool found_only, TitleProfile* p) {
	constexpr size_t kMostUpscaling = 8;
	Fields           taa            = runtime.In("taa");
	p->taa.emplace();
	auto&      t      = *p->taa;
	const bool shader = taa.Hash("shader_hash", &t.shader);
	t.upscaling_shaders = taa.Hashes("upsampling_shader_hashes");
	if (t.upscaling_shaders.size() > kMostUpscaling) {
		taa.Note("upsampling_shader_hashes");
		t.upscaling_shaders.resize(kMostUpscaling);
	}
	const bool images = ReadImages(taa, found_only, &t.images);
	const bool jitter = ReadNumbers(taa, &t.numbers);
	const bool motion = ReadMotion(taa, &t);
	ReadPassesAfter(taa, &t);
	t.exact = ReadExactInputs(taa, t.images.formats);
	taa.Path("keep_taa_flag", &t.keep_flag);
	taa.Number("hlx_flags", 0, kAny32, &t.creation_flags);
	t.jitter_order = ReadJitterOrder(taa);
	t.fade_pattern = ReadFadePattern(taa);
	t.noise_step   = ReadNoiseStep(taa);
	ReadCamera(taa, p);
	if (found_only) p->calibration = ReadCalibration(taa);
	p->last_pass = ReadLastPass(taa);
	ReadFrameGeneration(taa, found_only, &p->framegen);
	Fields plans   = taa.In("startup_render_presets");
	p->start_sizes = plans.Present();
	plans.ForScripts({"patch", "game_lines", "generator", "kind", "presets", "render_pair", "setup"});
	return shader && images && ((jitter && motion) || found_only);
}

TitleProfile Unusable(const TitleProfile& p, std::string why) {
	TitleProfile none;
	none.title  = p.title;
	none.sha256 = p.sha256;
	none.why    = std::move(why);
	return none;
}

// A profile for the title in the folder of tools/upscaler-scan.
std::string Unchosen(const std::string& folder, const std::string& title_id) {
	if (title_id.empty()) return {};
	std::error_code ignored;
	for (std::filesystem::directory_iterator it(folder, ignored), end; it != end && !ignored; it.increment(ignored)) {
		const std::string name = it->path().filename().string();
		if (name.starts_with(title_id + "-") && name.ends_with(".json") && !name.ends_with(".runtime.json") && !name.ends_with(".calibration.json")) {
			return folder + "/" + name;
		}
	}
	return {};
}
} // namespace

TitleProfile ParseProfile(const std::string& text, std::vector<std::string>* without_effect) {
	std::vector<std::string> unused;
	if (without_effect == nullptr) without_effect = &unused;
	TitleProfile p;
	const Json   file = Json::parse(text, nullptr, false);
	if (!file.is_object()) return Unusable(p, "profile is not valid JSON");
	const Json* game = Facts::JGet(&file, "game");
	p.sha256         = Facts::JStr(Facts::JGet(game, "sha256"));
	p.title          = Facts::JStr(Facts::JGet(game, "title_id")) + " " + Facts::JStr(Facts::JGet(game, "version"));

	Fields runtime(Facts::JGet(&file, "runtime"), "", without_effect);
	if (!runtime.Present()) { // (the scanner's own words)
		const std::string why = Facts::JStr(Facts::JGet(Facts::JGet(Facts::JGet(&file, "capabilities"), "upscaler"), "reason"));
		return Unusable(p, why.empty() ? "no supported upscaler interface" : why);
	}
	const std::string adapter = runtime.Text("adapter");
	const bool        found_only = adapter == "taa_static_v1";
	if (found_only || adapter == "taa_paths_v1") {
		const bool there = runtime.Get("taa") != nullptr && runtime.Get("taa")->is_object();
		if (!there) return Unusable(p, "profile taa block missing");
		if (!ReadTaa(runtime, found_only, &p)) return Unusable(p, "profile taa block incomplete");
	} else if (adapter == "ffx_agc_fsr3upscaler_v1") {
		if (!ReadFsr3(runtime, &p)) return Unusable(p, "profile runtime block incomplete");
	} else {
		return Unusable(p, "profile adapter " + adapter + " is not implemented in this build");
	}
	p.pssr           = ReadPssr(runtime);
	p.tone           = ReadToneTable(runtime);
	p.framegen.depth = ReadDepthConvention(runtime);
	uint64_t version = 0;
	p.outdated       = !Facts::JU64(Facts::JGet(&file, "schema_version"), &version) || version < kProfileVersion;
	p.usable         = true;
	return p;
}

TitleProfile LoadProfile(const std::string& path, std::vector<std::string>* without_effect) {
	std::ifstream in(path);
	TitleProfile  p;
	if (in) {
		p = ParseProfile({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()}, without_effect);
	} else {
		p.why = "profile unreadable";
	}
	p.path = path;
	return p;
}

TitleProfile ProfileOf(const std::string& file, const std::string& folder, const std::string& title_id) {
	TitleProfile p;
	if (file.empty()) {
		if (const auto there = Unchosen(folder, title_id); !there.empty()) {
			LogJson("{\"event\":\"profile_available\",\"title\":\"%s\",\"path\":\"%s\",\"set\":\"KYTY_UPSCALER_PROFILE\"}", title_id.c_str(), there.c_str());
		}
		p.title = title_id + " (no profile)";
		p.why   = "no upscaler profile for this title";
	} else {
		std::vector<std::string> without_effect;
		p = LoadProfile(file, &without_effect);
		std::string list;
		for (const auto& field: without_effect) list += (list.empty() ? "" : ", ") + field;
		if (!list.empty()) LogJson("{\"event\":\"profile_fields\",\"without_effect\":%s}", Json(list).dump().c_str());
		if (p.outdated) LogJson("{\"event\":\"profile_outdated\",\"wanted_schema_version\":%llu}", static_cast<unsigned long long>(kProfileVersion));
	}
	LogJson("{\"event\":\"profile\",\"source\":\"%s\",\"title\":\"%s\",\"usable\":%d,\"returns\":%zu,\"drs\":%d,\"why\":\"%s\"}", p.path.c_str(), p.title.c_str(),
	        p.usable ? 1 : 0, p.fsr3 ? p.fsr3->executor_returns.size() : 0, p.render_sizes ? 1 : 0, p.why.c_str());
	return p;
}

} // namespace Picture::Titles
