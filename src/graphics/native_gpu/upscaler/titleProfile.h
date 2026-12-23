// Reads title profiles (graphics/picture/facts/titleProfile.h) from the files tools/upscaler-scan writes. KYTY_UPSCALER_PROFILE names the file;
// the run script picks it. Without one: the built-in profile of PPSA26344 02.002.000, where the boundary was first verified.
#pragma once
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "graphics/picture/facts/codeHash.h"
#include "graphics/picture/facts/titleProfile.h"

#include <nlohmann/json.hpp>

namespace NativeUpscaler::Profiles {

inline TitleProfile BuiltinYotei() {
	TitleProfile p;
	p.usable  = true;
	p.builtin = true;
	p.title   = "PPSA26344 02.002.000 (built-in)";
	p.sha256  = "0c5377bb5fa74e80d57d4d9589430550721cac658ee4f259b837e371b2c99ca6";
	p.returns = {p.base + 0x5eef, p.base + 0x5fcd};
	p.return_count = 2;
	p.job_slot = -0xb0;
	p.backend_slot = -0xb8;
	p.desc_slot = -0x9b30;
	p.disp_ret  = p.base + 0x16284;
	p.disp_lo   = p.base + 0x14fd0;
	p.disp_hi   = p.base + 0x162ec;
	p.shader_lo = p.base + 0x1e84c40;
	p.shader_hi = p.base + 0x1e85838;
	p.magic     = 0x34333231u;
	p.fingerprint = {{p.base + 0x1c98880, p.base + 0x1e84c40, 8}, {p.base + 0x1e84c40, 0x34333231u, 4}};
	p.drs             = true;
	p.drs_table       = p.base + 0x1af8190;
	p.drs_override    = p.base + 0x5093580 + 0x32ee10;
	p.drs_index       = p.base + 0x5093580 + 0x32ee08;
	p.drs_table_ptr   = p.base + 0x5093580 + 0x32edc0;
	p.drs_render_size = p.base + 0x53c20f0;
	p.drs_scale       = p.base + 0x53c20b4;
	return p;
}

// Exception-free JSON access (Kyty builds with -fno-exceptions: a throwing nlohmann call would abort).
using Json = nlohmann::json;
inline const Json* JGet(const Json* o, const char* key) {
	if (o == nullptr || !o->is_object()) return nullptr;
	const auto it = o->find(key);
	return it == o->end() ? nullptr : &*it;
}
inline bool JU64(const Json* v, uint64_t* out) {
	if (v == nullptr || !v->is_number_integer() || (v->is_number_integer() && !v->is_number_unsigned() && v->get<int64_t>() < 0)) return false;
	*out = v->get<uint64_t>();
	return true;
}
inline bool JI64(const Json* v, int64_t* out) {
	if (v == nullptr || !v->is_number_integer()) return false;
	*out = v->get<int64_t>();
	return true;
}
inline std::string JStr(const Json* v) {
	return v != nullptr && v->is_string() ? v->get<std::string>() : std::string();
}
inline bool JPair(const Json* v, uint64_t* a, uint64_t* b) {
	return v != nullptr && v->is_array() && v->size() == 2 && JU64(&(*v)[0], a) && JU64(&(*v)[1], b);
}

inline bool JPath(const Json* v, TitleProfile::Path* out) {
	if (v == nullptr || !v->is_array() || v->size() < 1 || v->size() > 6) return false;
	uint64_t x = 0;
	if (!JU64(&(*v)[0], &x) || x > 30) return false;
	out->ud = static_cast<uint32_t>(x);
	out->offs.clear();
	out->inline_ud = v->size() == 1; // (static discovery: ['udinline', u] -> [u])
	for (size_t i = 1; i < v->size(); i++) {
		if (!JU64(&(*v)[i], &x) || x > 0x100000) return false;
		out->offs.push_back(static_cast<uint32_t>(x));
	}
	return true;
}

inline float JFloat(const Json* v, float def) {
	return v != nullptr && v->is_number() ? v->get<float>() : def;
}

// The output height a startup render-preset plan (KYTY_RENDER_PRESET_PATCH) was made for: its
// "render_preset_reference_height" (1080, 1440, 1800 or 2160), else the " -> HLX <w>x<h>" ending of its first mod's name
// (beta/title-profiles/ppsa38500-render-preset.py writes both; the shipped PPSA38500-render-*.json name 3840x2160), else 2160.
// After dmorazasanchez's StartupPresetReferenceHeight (his fork, 7cd7f8f1e). A plan that cannot be read: 2160.
inline int StartupPresetReferenceHeight(const char* path) {
	std::ifstream in(path);
	if (!in) return 2160;
	const Json plan = Json::parse(in, nullptr, false);
	if (!plan.is_object()) return 2160;
	uint64_t explicit_h = 0;
	if (JU64(JGet(&plan, "render_preset_reference_height"), &explicit_h) &&
	    (explicit_h == 1080 || explicit_h == 1440 || explicit_h == 1800 || explicit_h == 2160)) {
		return static_cast<int>(explicit_h);
	}
	const Json* mods = JGet(&plan, "mods");
	if (mods != nullptr && mods->is_array() && !mods->empty()) {
		const std::string name = JStr(JGet(&(*mods)[0], "name"));
		for (const int h: {1080, 1440, 1800, 2160}) {
			if (name.ends_with(" -> HLX " + std::to_string(h * 16 / 9) + "x" + std::to_string(h))) return h;
		}
	}
	return 2160;
}
// KYTY_RENDER_PRESET_SCALED=1 (off by default; kytyps5-run.sh sets it with a plan it generated for HLX's output height):
// the startup plan's own reference height counts (PresetLevelFor, the composite route's HLX output). Off: 2160, as before.
inline bool RenderPresetScaledOn() {
	const char* v = std::getenv("KYTY_RENDER_PRESET_SCALED");
	return v != nullptr && v[0] == '1';
}

// runtime.taa: {"shader_hash": "0x..", "color": [ud, off...], "depth": [...], "motion": [...], "output": [...],
//               "jitter": {"path": [...], "units": "uv"|"pixels", "sign": [x, y]}, "motion_vectors": "uv_current_minus_previous",
//               "formats": {"color": 71, ...}, "camera": {"near":, "far":, "fov":}, "hlx_flags": n}
inline TitleProfile LoadTaaBlock(TitleProfile p, const Json* r, bool static_route = false) {
	const Json* t = JGet(r, "taa");
	if (t == nullptr || !t->is_object()) {
		p.why = "profile taa block missing";
		return p;
	}
	const std::string hash = JStr(JGet(t, "shader_hash"));
	p.taa_hash             = hash.empty() ? 0 : std::strtoull(hash.c_str(), nullptr, 16);
	if (const Json* uh = JGet(t, "upsampling_shader_hashes"); uh != nullptr && uh->is_array()) {
		for (const auto& e: *uh) {
			const uint64_t h = e.is_string() ? std::strtoull(JStr(&e).c_str(), nullptr, 16) : 0;
			if (h != 0 && p.taa_upsampling_hashes.size() < 8) p.taa_upsampling_hashes.push_back(h);
		}
	}
	const Json* j          = JGet(t, "jitter");
	const Json* dj         = JGet(t, "depth");
	p.taa_depth_target     = (static_route || JStr(JGet(t, "depth_source")) == "depth_target") && (dj == nullptr || dj->is_null());
	bool        ok         = p.taa_hash != 0 && JPath(JGet(t, "color"), &p.taa_color) && (p.taa_depth_target || JPath(dj, &p.taa_depth)) &&
	          JPath(JGet(t, "motion"), &p.taa_motion) && JPath(JGet(t, "output"), &p.taa_output) &&
	          (JPath(JGet(j, "path"), &p.taa_jitter) || static_route);
	(void)JPath(JGet(t, "keep_taa_flag"), &p.taa_keep_flag);
	if (static_route) {
		p.taa_calibrate = true;
		for (const char* key: {"outputs", "history"}) {
			if (const Json* a = JGet(t, key); a != nullptr && a->is_array()) {
				for (const auto& e: *a) {
					TitleProfile::Path q;
					if (JPath(&e, &q)) (key[0] == 'o' ? p.taa_outputs : p.taa_history).push_back(q);
				}
			}
		}
		if (p.taa_outputs.size() != 2) p.taa_outputs.clear();
		const Json* c   = JGet(t, "constants");
		if (uint64_t bb = 0; JU64(JGet(c, "buffer_bytes"), &bb) && bb >= 256 && bb <= 16384 && bb % 64 == 0) p.taa_cal_buffer_bytes = static_cast<uint32_t>(bb);
		if (const Json* fi = JGet(t, "jitter_from_image"); fi != nullptr && fi->is_boolean()) p.taa_jitter_from_image = fi->get<bool>();
		if (uint64_t gl = 0; JU64(JGet(t, "guide_lines"), &gl) && gl >= 360 && gl <= 2160) p.taa_guide_lines = static_cast<uint32_t>(gl);
		if (const Json* b = JGet(c, "buffers"); b != nullptr && b->is_array()) {
			for (const auto& e: *b) {
				TitleProfile::Path q;
				if (JPath(&e, &q) && !q.inline_ud) p.taa_cal_buffers.push_back(q);
			}
		}
		if (const Json* tb = JGet(c, "tables"); tb != nullptr && tb->is_array()) {
			for (const auto& e: *tb) {
				TitleProfile::Path q; // a table is listed by its pointer chain: its base is that chain + 0
				if (JPath(&e, &q)) {
					q.offs.push_back(0);
					q.inline_ud = false;
					p.taa_cal_tables.push_back(q);
				}
			}
		}
	}
	if (const Json* oc = JGet(t, "output_consumer"); oc != nullptr && oc->is_object()) {
		const std::string h = JStr(JGet(oc, "shader_hash"));
		if (!h.empty() && JPath(JGet(oc, "output"), &p.taa_out_consumer_output)) p.taa_out_consumer_hash = std::strtoull(h.c_str(), nullptr, 16);
	}
	const std::string consumer = JStr(JGet(t, "consumer_shader_hash"));
	p.taa_consumer_hash = consumer.empty() ? 0 : std::strtoull(consumer.c_str(), nullptr, 16);
	p.taa_raster = p.taa_consumer_hash != 0;
	if (const Json* hashes=JGet(t,"consumer_shader_hashes"); hashes && hashes->is_array()) {
		for (const auto& entry:*hashes) {
			const auto hash=JStr(&entry);
			if (!hash.empty() && hash.size()<=16) {
				const auto value=std::strtoull(hash.c_str(),nullptr,16);
				if (value) p.taa_consumer_hashes.push_back(value);
			}
		}
	}
	p.taa_dynamic_framegen_only = JStr(JGet(t, "framegen_cadence")) == "dynamic_only";
	p.taa_sizes_integer = JStr(JGet(t, "size_units")) == "uint32";
	p.taa_jitter_uv = JStr(JGet(j, "units")) != "pixels";
	JPath(JGet(t, "render_size"), &p.taa_render_size);
	JPath(JGet(t, "output_size"), &p.taa_output_size);
	if (const Json* sc = JGet(t, "output_scale"); sc != nullptr && JPath(JGet(sc, "path"), &p.taa_scale)) {
		uint64_t off = 0;
		JU64(JGet(sc, "buffer_offset"), &off);
		p.taa_scale_off = static_cast<uint32_t>(off);
	}
	if (const Json* sg = JGet(j, "sign"); sg != nullptr && sg->is_array() && sg->size() == 2) {
		p.taa_jitter_sign[0] = JFloat(&(*sg)[0], 1.0f);
		p.taa_jitter_sign[1] = JFloat(&(*sg)[1], 1.0f);
	}
	const std::string mv = JStr(JGet(t, "motion_vectors"));
	if (mv == "ue4_velocity_depth_v1") { // (motionReconstruct.h; the field it writes is UV current minus previous)
		const Json* mr  = JGet(t, "motion_reconstruction");
		uint64_t    off = 0;
		p.taa_mv_reconstruct = mr != nullptr && JPath(JGet(mr, "view"), &p.taa_mv_view) && !p.taa_mv_view.inline_ud &&
		                       JU64(JGet(mr, "clip_to_prev_clip"), &off) && off < 0x10000u;
		p.taa_mv_params.matrix_off     = static_cast<uint32_t>(off);
		p.taa_mv_params.velocity_scale = JFloat(JGet(mr, "velocity_scale"), 0.0f);
		p.taa_mv_params.velocity_bias  = JFloat(JGet(mr, "velocity_bias"), 0.0f);
		p.taa_mv_reconstruct           = p.taa_mv_reconstruct && p.taa_mv_params.Valid();
	}
	ok                   = ok && (mv == "uv_current_minus_previous" || mv == "uv_previous_minus_current" ||
	                              (mv == "ue4_velocity_depth_v1" && p.taa_mv_reconstruct) || static_route);
	p.taa_mv_sign        = mv == "uv_previous_minus_current" ? 1.0f : -1.0f;
	if (const Json* mirror = JGet(t, "display_mirror_x"); mirror != nullptr && mirror->is_boolean()) {
		p.taa_display_mirror_x = mirror->get<bool>();
	}
	p.taa_has_startup_presets = JGet(t, "startup_render_presets") != nullptr;
	const char* preset_plan = std::getenv("KYTY_RENDER_PRESET_PATCH");
	p.taa_startup_presets = preset_plan != nullptr && *preset_plan != '\0' &&
	                        JGet(t, "startup_render_presets") != nullptr;
	if (p.taa_startup_presets && RenderPresetScaledOn()) p.taa_preset_reference_height = StartupPresetReferenceHeight(preset_plan);
	if (const Json* composite = JGet(t, "upscale_composite"); composite != nullptr && JStr(JGet(composite, "kind")) == "scene_ui_bicubic_v1") {
		const std::string hash = JStr(JGet(composite, "shader_hash"));
		if (!hash.empty() && JPath(JGet(composite, "scene"), &p.taa_composite_scene)) {
			p.taa_composite_hash = std::strtoull(hash.c_str(), nullptr, 16);
		}
	}
	// {"kind": "table_bicubic_v1", "shader_hash": "..", "table_ud": 2, "table_bytes": 64, "scene_offset": 0,
	//  "constants_pointer": 32, "constants_bytes": 208, "scene_format": 50, "display_referred": true, "draw_counts": [3]}
	if (const Json* composite = JGet(t, "upscale_composite"); composite != nullptr && JStr(JGet(composite, "kind")) == "table_bicubic_v1") {
		const std::string hash = JStr(JGet(composite, "shader_hash"));
		uint64_t ud = 0, tb = 0, so = 0, cp = 0, cb = 0, sf = 0;
		if (!hash.empty() && JU64(JGet(composite, "table_ud"), &ud) && ud + 1 < 16 && JU64(JGet(composite, "table_bytes"), &tb) &&
		    JU64(JGet(composite, "scene_offset"), &so) && JU64(JGet(composite, "constants_pointer"), &cp) &&
		    JU64(JGet(composite, "constants_bytes"), &cb) && tb >= 40 && tb <= 64 && so + 32 <= tb && cp + 8 <= tb && cb >= 32 &&
		    cb <= 256 && (tb % 4) == 0 && (cb % 4) == 0 && (so % 4) == 0 && (cp % 8) == 0) {
			p.taa_composite_table       = true;
			p.taa_composite_ud          = static_cast<uint32_t>(ud);
			p.taa_composite_table_bytes = static_cast<uint32_t>(tb);
			p.taa_composite_scene_off   = static_cast<uint32_t>(so);
			p.taa_composite_consts_ptr  = static_cast<uint32_t>(cp);
			p.taa_composite_consts_bytes = static_cast<uint32_t>(cb);
			p.taa_composite_scene.ud    = static_cast<uint32_t>(ud);
			p.taa_composite_scene.offs  = {static_cast<uint32_t>(so)};
			p.taa_composite_scene.inline_ud = false;
			if (JU64(JGet(composite, "scene_format"), &sf) && sf != 0 && sf < 128) p.taa_composite_scene_format = static_cast<uint32_t>(sf);
			if (const Json* d = JGet(composite, "display_referred"); d != nullptr && d->is_boolean()) p.taa_composite_ldr = d->get<bool>();
			if (const Json* n = JGet(composite, "draw_counts"); n != nullptr && n->is_array() && !n->empty()) {
				p.taa_composite_counts.clear();
				for (const auto& e: *n) {
					uint64_t c = 0;
					if (JU64(&e, &c) && c >= 3 && c <= 6) p.taa_composite_counts.push_back(static_cast<uint32_t>(c));
				}
				if (p.taa_composite_counts.empty()) p.taa_composite_counts = {3};
			}
			// ["f04bb0d015b87db4", ...]: hex strings; anything else (numbers, "", "zz", null) is skipped, not an array is ignored
			auto read_hashes = [](const Json* list, std::vector<uint64_t>* out) {
				if (list == nullptr || !list->is_array()) return;
				for (const auto& e: *list) {
					const std::string a = JStr(&e);
					const uint64_t    v = a.empty() ? 0 : std::strtoull(a.c_str(), nullptr, 16);
					if (v != 0) out->push_back(v);
				}
			};
			if (const Json* hdr = JGet(composite, "hdr"); hdr != nullptr && hdr->is_object()) {
				const std::string hh = JStr(JGet(hdr, "shader_hash"));
				uint64_t          hf = 0;
				if (!hh.empty() && JU64(JGet(hdr, "scene_format"), &hf) && hf != 0 && hf < 128) {
					p.taa_composite_hash_hdr         = std::strtoull(hh.c_str(), nullptr, 16);
					p.taa_composite_scene_format_hdr = static_cast<uint32_t>(hf);
					if (const Json* d = JGet(hdr, "display_referred"); d != nullptr && d->is_boolean()) p.taa_composite_ldr_hdr = d->get<bool>();
					read_hashes(JGet(hdr, "keep_taa_shader_hashes"), &p.taa_keep_taa_hashes_hdr);
				}
			}
			read_hashes(JGet(composite, "keep_taa_shader_hashes"), &p.taa_keep_taa_hashes);
			p.taa_composite_hash = std::strtoull(hash.c_str(), nullptr, 16);
		}
	}
	const Json* f        = JGet(t, "formats");
	const char* names[4] = {"color", "depth", "motion", "output"};
	for (int i = 0; i < 4; i++) {
		uint64_t v = 0;
		if (JU64(JGet(f, names[i]), &v)) p.taa_format[i] = static_cast<uint32_t>(v);
	}
	const Json* c = JGet(t, "camera");
	p.taa_near    = JFloat(JGet(c, "near"), p.taa_near);
	if (const Json* lin = JGet(t, "depth_linear"); lin != nullptr && lin->is_boolean() && lin->get<bool>()) {
		p.taa_depth_linear = true;
		p.taa_near         = 0.1f; // the near plane copy1_rz.s and fg_guides.s convert with
	}
	p.taa_far     = JFloat(JGet(c, "far"), p.taa_far);
	p.taa_fov     = JFloat(JGet(c, "fov"), p.taa_fov);
	uint64_t flags = 0;
	if (JU64(JGet(t, "hlx_flags"), &flags)) p.taa_hlx_flags = static_cast<uint32_t>(flags);
	// "hudless": {"composite_shader_hash": "0x..", "scene": [ud, off...], "encoding": "srgb_a2b10g10r10"} (optional)
	if (const Json* hl = JGet(t, "hudless"); hl != nullptr &&
	    (JStr(JGet(hl, "encoding")) == "srgb_a2b10g10r10" || JStr(JGet(hl, "encoding")) == "replay_a2b10g10r10" ||
	     JStr(JGet(hl, "encoding")) == "rgba8_composite")) {
		p.taa_hl_replay = JStr(JGet(hl, "encoding")) == "replay_a2b10g10r10";
		p.taa_hl_rgba8  = JStr(JGet(hl, "encoding")) == "rgba8_composite";
		const std::string hh = JStr(JGet(hl, "composite_shader_hash"));
		if (!hh.empty() && JPath(JGet(hl, "scene"), &p.taa_hl_scene)) p.taa_hl_hash = std::strtoull(hh.c_str(), nullptr, 16);
		if (const Json* more = JGet(hl, "composite_shader_hashes"); p.taa_hl_rgba8 && p.taa_hl_hash != 0 && more != nullptr && more->is_array()) {
			for (const auto& entry: *more) {
				uint64_t value = 0;
				if (Picture::Facts::ParseCodeHash(JStr(&entry).c_str(), &value)) p.taa_hl_hashes.push_back(value);
			}
		}
		if (const Json* hdr = JGet(hl, "hdr_composite_shader_hashes"); p.taa_hl_rgba8 && p.taa_hl_hash != 0 && hdr != nullptr && hdr->is_array()) {
			for (const auto& entry: *hdr) {
				uint64_t value = 0;
				if (Picture::Facts::ParseCodeHash(JStr(&entry).c_str(), &value)) p.taa_hl_hashes_hdr.push_back(value);
			}
		}
		if (const Json* ui = JGet(hl, "hdr_ui_blend_shader_hashes"); !p.taa_hl_hashes_hdr.empty() && ui != nullptr && ui->is_array()) {
			for (const auto& entry: *ui) {
				uint64_t value = 0;
				if (Picture::Facts::ParseCodeHash(JStr(&entry).c_str(), &value)) p.taa_hl_hashes_hdr_ui.push_back(value);
			}
		}
	}
	p.taa    = ok;
	p.usable = ok;
	if (!ok) p.why = "profile taa block incomplete";
	return p;
}

inline TitleProfile LoadProfileFile(const char* path) {
	TitleProfile p;
	p.path = path;
	std::ifstream in(path);
	if (!in) {
		p.why = "profile unreadable";
		return p;
	}
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const Json        j = Json::parse(text, nullptr, false);
	if (j.is_discarded() || !j.is_object()) {
		p.why = "profile is not valid JSON";
		return p;
	}
	const Json* g = JGet(&j, "game");
	p.sha256      = JStr(JGet(g, "sha256"));
	p.title       = JStr(JGet(g, "title_id")) + " " + JStr(JGet(g, "version"));
	const Json* r = JGet(&j, "runtime");
	if (r == nullptr || !r->is_object()) {
		const std::string why = JStr(JGet(JGet(JGet(&j, "capabilities"), "upscaler"), "reason"));
		p.why = why.empty() ? "no supported upscaler interface" : why;
		return p;
	}
	if (JStr(JGet(r, "adapter")) == "taa_paths_v1") {
		return LoadTaaBlock(std::move(p), r);
	}
	if (JStr(JGet(r, "adapter")) == "taa_static_v1") {
		return LoadTaaBlock(std::move(p), r, true);
	}
	if (JStr(JGet(r, "adapter")) != "ffx_agc_fsr3upscaler_v1") {
		p.why = "profile adapter " + JStr(JGet(r, "adapter")) + " is not implemented in this build";
		return p;
	}
	uint64_t base = 0, lo = 0, hi = 0, ret = 0, magic = 0x34333231u;
	if (JU64(JGet(r, "module_base"), &base)) p.base = base;
	if (const Json* rets = JGet(r, "executor_return_rvas"); rets != nullptr && rets->is_array()) {
		for (const auto& v: *rets) {
			uint64_t x = 0;
			if (JU64(&v, &x) && p.return_count < p.returns.size()) p.returns[p.return_count++] = p.base + x;
		}
	}
	bool ok = JI64(JGet(r, "executor_job_slot"), &p.job_slot) && JI64(JGet(r, "executor_backend_slot"), &p.backend_slot) &&
	          JI64(JGet(r, "dispatcher_description_slot"), &p.desc_slot);
	ok = ok && JPair(JGet(r, "dispatcher_range"), &lo, &hi);
	p.disp_lo = p.base + lo;
	p.disp_hi = p.base + hi;
	if (JU64(JGet(r, "dispatcher_return_rva"), &ret) && ret != 0) p.disp_ret = p.base + ret;
	ok = ok && JPair(JGet(r, "shader_header_range"), &lo, &hi);
	p.shader_lo = p.base + lo;
	p.shader_hi = p.base + hi;
	JU64(JGet(r, "header_magic"), &magic);
	p.magic = static_cast<uint32_t>(magic);
	if (const Json* fp = JGet(r, "fingerprint"); fp != nullptr && fp->is_array()) {
		for (const auto& f: *fp) {
			TitleProfile::Check c;
			uint64_t            rva = 0, v = 0;
			if (!JU64(JGet(&f, "rva"), &rva)) continue;
			c.va = p.base + rva;
			if (JU64(JGet(&f, "u64_module_rva"), &v)) {
				c.value = p.base + v;
				c.bytes = 8;
			} else if (JU64(JGet(&f, "u32"), &v)) {
				c.value = v;
				c.bytes = 4;
			} else {
				continue;
			}
			p.fingerprint.push_back(c);
		}
	}
	if (const Json* d = JGet(r, "resolution_controller"); d != nullptr && d->is_object()) {
		uint64_t table = 0, renderer = 0, over = 0, index = 0, tptr = 0, rs = 0, scale = 0, levels = 0;
		const bool all = JU64(JGet(d, "table_rva"), &table) && JU64(JGet(d, "renderer_rva"), &renderer) &&
		                 JU64(JGet(d, "override_offset"), &over) && JU64(JGet(d, "index_offset"), &index) &&
		                 JU64(JGet(d, "table_pointer_offset"), &tptr) && JU64(JGet(d, "render_size_rva"), &rs) &&
		                 JU64(JGet(d, "scale_pair_rva"), &scale) && JU64(JGet(d, "levels"), &levels);
		if (all && levels == 16 && JStr(JGet(d, "kind")) == "level_table_override") {
			p.drs             = true;
			p.drs_table       = p.base + table;
			p.drs_override    = p.base + renderer + over;
			p.drs_index       = p.base + renderer + index;
			p.drs_table_ptr   = p.base + renderer + tptr;
			p.drs_render_size = p.base + rs;
			p.drs_scale       = p.base + scale;
		}
	}
	p.usable = ok && p.return_count != 0 && p.job_slot < 0 && p.backend_slot < 0 && p.desc_slot < 0 && p.shader_lo <= p.shader_hi &&
	           p.disp_lo < p.disp_hi && !p.fingerprint.empty();
	if (!p.usable) p.why = "profile runtime block incomplete";
	return p;
}


} // namespace NativeUpscaler::Profiles
