// titles/profileReader: a title's facts from the text of its file, why a file cannot be used, and which of its fields have no effect.
#include "graphics/picture/titles/profileReader.h"

#include "graphics/picture/base/base.h"
#include "picture/check.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <unistd.h>

using namespace Picture;
using namespace Picture::Titles;
using Json = nlohmann::json;
using Names = std::vector<std::string>;

namespace {
Json Parse(const char* text) {
	return Json::parse(text, nullptr, false);
}
Facts::TitleProfile Read(const Json& runtime, Names* without_effect = nullptr) {
	const Json file = {{"game", {{"title_id", "PPSA00000"}, {"version", "01.000"}, {"sha256", "ab"}}}, {"runtime", runtime}};
	return ParseProfile(file.dump(), without_effect);
}
Names WithoutEffect(const Json& runtime) {
	Names names;
	(void)Read(runtime, &names);
	std::sort(names.begin(), names.end());
	return names;
}
bool Is(const Gpu::Path& path, uint32_t ud, const std::vector<uint32_t>& offsets) {
	return path.ud == ud && path.offs == offsets && path.inline_ud == offsets.empty();
}

Json Fsr3() {
	return Parse(R"({"adapter": "ffx_agc_fsr3upscaler_v1", "module_base": 4096, "executor_return_rvas": [16, 32], "executor_job_slot": -176,
	  "executor_backend_slot": -184, "dispatcher_description_slot": -39728, "dispatcher_range": [64, 128], "dispatcher_return_rva": 80,
	  "shader_header_range": [256, 512], "header_magic": 7, "fingerprint": [{"rva": 1, "u64_module_rva": 2}, {"rva": 3, "u32": 4}],
	  "resolution_controller": {"kind": "level_table_override", "levels": 16, "table_rva": 1, "renderer_rva": 1000, "override_offset": 2,
	    "index_offset": 3, "table_pointer_offset": 4, "render_size_rva": 5, "scale_pair_rva": 6}})");
}
Json Studied() { // the least a TAA whose facts are all known has to say
	return Parse(R"({"adapter": "taa_paths_v1", "taa": {"shader_hash": "a1", "color": [0, 8], "depth": [0, 16], "motion": [0, 24], "output": [0, 32],
	  "jitter": {"path": [0, 40]}, "motion_vectors": "uv_current_minus_previous"}})");
}
Json Found() { // and one the scanner has found
	return Parse(R"({"adapter": "taa_static_v1", "taa": {"shader_hash": "a1", "color": [0], "motion": [2, 24], "output": [2, 32]}})");
}
Json TableAtLastPass() {
	return Parse(R"({"kind": "table_bicubic_v1", "shader_hash": "c1", "table_ud": 2, "table_bytes": 40, "scene_offset": 0, "constants_pointer": 32,
	  "constants_bytes": 208, "scene_format": 50, "display_referred": true, "draw_counts": [3], "keep_taa_shader_hashes": ["d1"],
	  "hdr": {"shader_hash": "c2", "scene_format": 36, "keep_taa_shader_hashes": ["d2"]}})");
}
} // namespace

PICTURE_TEST(ProfileOfFsr3) {
	const auto p = Read(Fsr3());
	CHECK(p.usable && p.why.empty() && p.title == "PPSA00000 01.000" && p.sha256 == "ab" && !p.taa && !p.last_pass && !p.calibration);
	const auto& f = *p.fsr3;
	CHECK(p.base == 4096 && f.IsExecutorReturn(4096 + 16) && f.IsExecutorReturn(4096 + 32) && !f.IsExecutorReturn(4096));
	CHECK(f.job_slot == -176 && f.backend_slot == -184 && f.description_slot == -39728 && f.header_magic == 7);
	CHECK(f.IsDispatcherReturn(4096 + 80) && !f.IsDispatcherReturn(4096 + 81) && f.header_first == 4096 + 256 && f.header_last == 4096 + 512);
	CHECK(p.fingerprint.size() == 2 && p.fingerprint[0].va == 4097 && p.fingerprint[0].value == 4098 && p.fingerprint[0].bytes == 8);
	CHECK(p.fingerprint[1].va == 4099 && p.fingerprint[1].value == 4 && p.fingerprint[1].bytes == 4);
	const auto& s = *p.render_sizes;
	CHECK(s.sizes == 4097 && s.held == 4096 + 1002 && s.entry == 4096 + 1003 && s.sizes_at == 4096 + 1004 && s.now == 4096 + 5 && s.scale == 4096 + 6);

	auto anywhere = Fsr3();
	anywhere.erase("dispatcher_return_rva");
	const auto calls = *Read(anywhere).fsr3;
	CHECK(calls.IsDispatcherReturn(4096 + 64) && calls.IsDispatcherReturn(4096 + 127) && !calls.IsDispatcherReturn(4096 + 128));
	auto other_table                       = Fsr3();
	other_table["resolution_controller"]["levels"] = 12;
	CHECK(Read(other_table).usable && !Read(other_table).render_sizes); // the game keeps its own sizes
}

PICTURE_TEST(ProfileWithoutWhatFsr3Needs) {
	for (const char* key: {"executor_return_rvas", "executor_job_slot", "executor_backend_slot", "dispatcher_description_slot", "dispatcher_range",
	                       "shader_header_range", "fingerprint"}) {
		auto r = Fsr3();
		r.erase(key);
		const auto p = Read(r);
		CHECK(!p.usable && !p.fsr3 && !p.render_sizes && p.why == "profile runtime block incomplete" && p.title == "PPSA00000 01.000");
	}
	auto negative                    = Fsr3(); // an address, not a number to wrap around
	negative["shader_header_range"]  = {-1, 5};
	CHECK(!Read(negative).usable);
	auto words                    = Fsr3();
	words["executor_return_rvas"] = "x";
	words["executor_job_slot"]    = "-176";
	CHECK(!Read(words).usable);
	auto above                 = Fsr3();
	above["executor_job_slot"] = 176; // above the frame pointer is nothing of the function's own
	CHECK(!Read(above).usable);
}

PICTURE_TEST(ProfileOfAStudiedTaa) {
	auto        r   = Studied();
	auto&       taa = r["taa"];
	const auto  bare = Read(r);
	CHECK(bare.usable && !bare.calibration && !bare.fsr3 && !bare.TaaIsDraw() && !bare.taa->converter && !bare.framegen.without_hud && !bare.last_pass);
	CHECK(bare.taa->shader == 0xa1 && Is(bare.taa->images.color, 0, {8}) && Is(bare.taa->images.depth, 0, {16}) && Is(bare.taa->images.motion, 0, {24}));
	CHECK(Is(bare.taa->images.output, 0, {32}) && Is(bare.taa->numbers.jitter, 0, {40}) && bare.taa->numbers.jitter_in_uv && bare.taa->numbers.motion_sign == -1.0f);
	CHECK(bare.camera.near_plane == 0.1f && bare.camera.far_plane == 10000.0f && bare.camera.fov_y == 1.0f && bare.framegen.guide_lines == 720);

	taa.update(Parse(R"({"upsampling_shader_hashes": ["a2"], "consumer_shader_hash": "b1", "consumer_shader_hashes": ["b2", "b1"], "depth": null,
	  "depth_source": "depth_target", "size_units": "uint32", "render_size": [28, 16], "output_size": [28, 24], "motion_vectors": "uv_previous_minus_current",
	  "jitter": {"path": [28, 0], "units": "pixels", "sign": [1, -0.5]}, "output_scale": {"path": [0, 48], "buffer_offset": 4},
	  "formats": {"color": 71, "output": 36}, "camera": {"near": 2, "far": 3, "fov": 0.5}, "hlx_flags": 65, "keep_taa_flag": [2, 664, 72],
	  "display_mirror_x": true, "framegen_cadence": "dynamic_only", "startup_render_presets": {"patch": "x-<preset>.json"}})"));
	Names       none;
	const auto  p = Read(r, &none);
	const auto &t = *p.taa;
	CHECK(p.usable && none.empty() && t.Is(0xa2) && t.IsUpscaling(0xa2) && !t.IsUpscaling(0xa1) && !t.Is(0));
	CHECK(p.TaaIsDraw() && t.readers == (std::vector<uint64_t> {0xb1, 0xb2}) && t.images.depth_from_target);
	CHECK(t.numbers.whole_sizes && Is(t.numbers.render_size, 28, {16}) && Is(t.numbers.output_size, 28, {24}) && t.numbers.motion_sign == 1.0f);
	CHECK(!t.numbers.jitter_in_uv && t.numbers.jitter_sign[0] == 1.0f && t.numbers.jitter_sign[1] == -0.5f);
	CHECK(Is(t.numbers.output_scale, 0, {48}) && t.numbers.output_scale_at == 4 && Is(t.keep_flag, 2, {664, 72}) && t.creation_flags == 65);
	CHECK(t.images.formats[0] == 71 && t.images.formats[1] == 0 && t.images.formats[2] == 0 && t.images.formats[3] == 36);
	CHECK(p.camera.near_plane == 2.0f && p.camera.far_plane == 3.0f && p.camera.fov_y == 0.5f && p.framegen.mirrored && p.framegen.dynamic_only && p.start_sizes);

	CHECK(t.draw_history.first_register == 8 && t.draw_history.format == 71); // a file that does not say: as the first title's
	taa["draw_history"] = Parse(R"({"view": [16], "format": 36})");
	CHECK(Read(r).taa->draw_history.first_register == 16 && Read(r).taa->draw_history.format == 36 && WithoutEffect(r).empty());
	for (const char* nowhere: {"[25]", "[8, 0]"}) {
		taa["draw_history"]["view"] = Parse(nowhere);
		CHECK(Read(r).taa->draw_history.first_register == 8 && (WithoutEffect(r) == Names {"taa.draw_history.view"}));
	}
	taa.erase("draw_history");
	taa["depth_linear"] = true; // the programs convert a distance with this near plane
	CHECK(Read(r).ViewDepth() && Read(r).camera.near_plane == 0.1f && Read(r).camera.far_plane == 3.0f);
}

PICTURE_TEST(ProfileWithoutWhatATaaNeeds) {
	for (const char* key: {"shader_hash", "color", "depth", "motion", "output", "jitter", "motion_vectors"}) {
		auto r = Studied();
		r["taa"].erase(key);
		CHECK(!Read(r).usable && !Read(r).taa && Read(r).why == "profile taa block incomplete");
	}
	for (const char* key: {"shader_hash", "color", "motion", "output"}) {
		auto r = Found();
		r["taa"].erase(key);
		CHECK(!Read(r).usable);
	}
	auto draw_only               = Studied(); // another draw of the title may show its depth, but only when the file says so
	draw_only["taa"]["depth"]    = nullptr;
	CHECK(!Read(draw_only).usable);
}

PICTURE_TEST(ProfileOfAFoundTaa) {
	auto r = Found();
	r["taa"].update(Parse(R"({"outputs": [[2, 32], [2, 64]], "history": [[2, 96]], "constants": {"buffers": [[0, 64], [8]], "tables": [[2, 664], [12]],
	  "buffer_bytes": 8192}, "jitter_from_image": true, "guide_lines": 1080})"));
	Names      none;
	const auto p = Read(r, &none);
	CHECK(p.usable && p.taa->images.depth_from_target && p.taa->images.outputs.size() == 2 && Is(p.taa->images.outputs[1], 2, {64}));
	CHECK(p.taa->images.color.inline_ud && Is(p.taa->images.history.at(0), 2, {96}) && p.framegen.guide_lines == 1080);
	const auto& c = *p.calibration;
	CHECK(c.buffer_bytes == 8192 && c.jitter_from_image && c.buffers.size() == 1 && Is(c.buffers[0], 0, {64}));
	CHECK(c.tables.size() == 2 && Is(c.tables[0], 2, {664, 0}) && Is(c.tables[1], 12, {0}));
	CHECK(none == Names {"taa.constants.buffers"}); // registers hold no descriptor of a constant buffer here

	r["taa"]["outputs"]                   = Parse("[[2, 32]]");
	r["taa"]["constants"]["buffer_bytes"] = 100;
	r["taa"]["guide_lines"]               = 100;
	CHECK(Read(r).taa->images.outputs.empty() && Read(r).taa->images.history.empty() && Read(r).calibration->buffer_bytes == 2048 && Read(r).framegen.guide_lines == 720);
	auto studied                  = Studied(); // what only the measured kind uses
	studied["taa"]["guide_lines"] = 1080;
	CHECK(Read(studied).framegen.guide_lines == 720 && (WithoutEffect(studied) == Names {"taa.guide_lines"}));
}

PICTURE_TEST(ProfileOfRebuiltMotion) {
	auto  r   = Studied();
	auto& taa = r["taa"];
	taa["motion_vectors"]        = "ue4_velocity_depth_v1";
	CHECK(!Read(r).usable);
	taa["motion_reconstruction"] = Parse(R"({"view": [12, 240], "clip_to_prev_clip": 1952, "velocity_scale": 4.0, "velocity_bias": -2.0})");
	const auto p                 = Read(r);
	CHECK(p.usable && p.RebuildsMotion() && Is(p.taa->rebuilt_motion->view, 12, {240}) && p.taa->rebuilt_motion->encoding.matrix_off == 1952);
	CHECK(p.taa->rebuilt_motion->encoding.velocity_scale == 4.0f && p.taa->rebuilt_motion->encoding.velocity_bias == -2.0f && p.taa->numbers.motion_sign == -1.0f);
	// Raw velocities must not pass for motion: an unusable block refuses the whole profile.
	for (const auto& [key, value]: std::vector<std::pair<const char*, Json>> {{"clip_to_prev_clip", 70000}, {"velocity_scale", 0}, {"view", "12/240"}, {"view", {12}}}) {
		auto bad                                = r;
		bad["taa"]["motion_reconstruction"][key] = value;
		CHECK(!Read(bad).usable && !Read(bad).taa);
	}
}

PICTURE_TEST(ProfileOfTheLastPass) {
	auto  r    = Studied();
	auto& pass = r["taa"]["upscale_composite"];
	const auto root_kind = [] { return Parse(R"({"kind": "scene_ui_bicubic_v1", "shader_hash": "c1", "scene": [4, 8, 96], "table_bytes": 24, "constants_bytes": 160})"); };
	pass                 = root_kind();
	Names      fields;
	const auto root = Read(r, &fields);
	CHECK(fields.empty() && root.last_pass && !root.LastPassHasTable() && !root.last_pass->hdr && root.last_pass->sdr.shader == 0xc1);
	const auto& in = root.last_pass->inputs; // (all of it from the file: the path to the scene goes by way of the constants)
	CHECK(in.user_data == 4 && in.bytes == 24 && in.constants == 8 && in.constants_bytes == 160 && in.scene_in_constants && in.scene == 96 && !in.inverse_size);
	pass["inverse_size"] = true;
	CHECK(Read(r).last_pass->inputs.inverse_size);
	for (const auto& [key, value]: std::vector<std::pair<const char*, Json>> {{"table_bytes", 12}, {"table_bytes", 68}, {"constants_bytes", 124}, {"constants_bytes", 260}, {"scene", {15, 8, 96}},
	                                                                          {"scene", {4, 4, 96}}, {"scene", {4, 24, 96}}, {"scene", {4, 8, 4}}, {"scene", {4, 8, 98}}, {"scene", {4, 96}}}) {
		pass      = root_kind();
		pass[key] = value;
		CHECK(Read(r).usable && !Read(r).last_pass);
	}
	pass                 = root_kind();
	pass["scene"]        = {4, 8, 8};
	CHECK(Read(r).last_pass);
	pass["inverse_size"] = true; // (it would lie where the inverses go)
	CHECK(!Read(r).last_pass);
	CHECK(root.last_pass->sdr.scene_format == 71 && !root.last_pass->sdr.display_colours && root.last_pass->vertex_counts == std::vector<uint32_t> {4});

	pass         = TableAtLastPass();
	Names      none;
	const auto p = Read(r, &none);
	CHECK(none.empty() && p.LastPassHasTable() && p.LastPassHasHdr());
	const auto& t = p.last_pass->inputs;
	CHECK(t.user_data == 2 && t.bytes == 40 && t.scene == 0 && t.constants == 32 && t.constants_bytes == 208 && !t.scene_in_constants && !t.inverse_size);
	CHECK(p.last_pass->sdr.scene_format == 50 && p.last_pass->sdr.display_colours && p.last_pass->hdr->shader == 0xc2 && p.last_pass->hdr->scene_format == 36);
	CHECK(!p.last_pass->hdr->display_colours && p.last_pass->vertex_counts == std::vector<uint32_t> {3});
	CHECK(p.last_pass->keep_taa == std::vector<uint64_t> {0xd1} && p.last_pass->keep_taa_hdr == std::vector<uint64_t> {0xd2});

	// Kyty copies the table and the constants into places of a fixed size: what would not fit, or not lie in the table, is no last pass.
	for (const auto& [key, value]: std::vector<std::pair<const char*, int>> {{"table_ud", 15}, {"table_bytes", 68}, {"table_bytes", 42}, {"scene_offset", 12},
	                                                                         {"constants_pointer", 36}, {"constants_pointer", 40}, {"constants_bytes", 260}}) {
		pass      = TableAtLastPass();
		pass[key] = value;
		CHECK(Read(r).usable && !Read(r).last_pass);
	}
	pass                 = TableAtLastPass(); // the pass before it that adds the effects: all four of its fields, or it is not known
	CHECK(Read(r).last_pass->effects.shader == 0);
	const Json effects   = Parse(R"({"shader_hash": "e1", "table_ud": 4, "table_bytes": 1240, "scene_offset": 1152})");
	pass["effects_pass"] = effects;
	Names      read;
	const auto e = Read(r, &read).last_pass->effects;
	CHECK(read.empty() && e.shader == 0xe1 && e.user_data == 4 && e.bytes == 1240 && e.scene == 1152);
	for (const auto& [key, value]: std::vector<std::pair<const char*, int>> {{"table_ud", 15}, {"table_bytes", 1284}, {"table_bytes", 1180}, {"scene_offset", 1210}, {"scene_offset", 1153}}) {
		pass["effects_pass"]      = effects;
		pass["effects_pass"][key] = value;
		CHECK(Read(r).last_pass && Read(r).last_pass->effects.shader == 0);
	}
	const Json by_pointer = Parse(R"({"shader_hash": "e2", "scene": [0, 8, 192], "root_bytes": 24, "table_bytes": 416})");
	pass["effects_pass"]  = by_pointer; // by way of a table of pointers
	const auto e2         = Read(r).last_pass->effects;
	CHECK(e2.shader == 0xe2 && e2.user_data == 0 && e2.pointer == 8 && e2.root_bytes == 24 && e2.scene == 192 && e2.bytes == 416);
	for (const auto& [key, value]: std::vector<std::pair<const char*, Json>> {{"root_bytes", 12}, {"root_bytes", 68}, {"table_bytes", 1220}, {"table_bytes", 220},
	                                                                          {"scene", Parse("[0, 4, 192]")}, {"scene", Parse("[0, 192]")}, {"scene", Parse("[15, 8, 192]")}}) {
		pass["effects_pass"]      = by_pointer;
		pass["effects_pass"][key] = value;
		CHECK(Read(r).last_pass && Read(r).last_pass->effects.shader == 0);
	}
	pass                 = root_kind(); // the other kind of last pass has them too: the pass for HDR and this one
	pass["hdr"]          = Parse(R"({"shader_hash": "c3", "scene_format": 71})");
	pass["effects_pass"] = by_pointer;
	CHECK(Read(r).last_pass->hdr && Read(r).last_pass->hdr->shader == 0xc3 && Read(r).last_pass->effects.shader == 0xe2);
	pass = TableAtLastPass();
	pass["hdr"].erase("scene_format");
	CHECK(Read(r).last_pass && !Read(r).last_pass->hdr && Read(r).last_pass->keep_taa_hdr.empty());
	pass["kind"] = "another";
	CHECK(!Read(r).last_pass);
	pass          = TableAtLastPass(); // the lists belong to the kind with a table, and the HDR one to its pass
	pass["keep_taa_shader_hashes_hdr"] = {"d3"};
	pass["hdr"].erase("shader_hash");
	CHECK(Read(r).last_pass->keep_taa == std::vector<uint64_t> {0xd1} && !Read(r).last_pass->hdr && Read(r).last_pass->keep_taa_hdr.empty());
	pass["kind"]        = "scene_ui_bicubic_v1";
	pass["scene"]       = Parse("[0, 0, 64]");
	CHECK(Read(r).last_pass && Read(r).last_pass->keep_taa.empty());
}

PICTURE_TEST(ProfileOfThePictureWithoutHud) {
	using Way = Facts::WithoutHud::Way;
	auto  r   = Studied();
	auto& hud = r["taa"]["hudless"];
	hud       = Parse(R"({"encoding": "rgba8_composite", "composite_shader_hash": "e1", "scene": [2, 0], "composite_shader_hashes": ["e2"],
	  "hdr_composite_shader_hashes": ["e3"], "hdr_ui_blend_shader_hashes": ["e4"]})");
	const auto w = *Read(r).framegen.without_hud;
	CHECK(w.way == Way::Display && w.composite == 0xe1 && Is(w.scene, 2, {0}) && w.other_composites == std::vector<uint64_t> {0xe2});
	CHECK(w.hdr_composites == std::vector<uint64_t> {0xe3} && w.hdr_hud_passes == std::vector<uint64_t> {0xe4});
	CHECK(w.hdr_table.bytes == 0x60 && w.hdr_table.hud == 0x20); // a file that does not say: as the first title's
	const auto table = [&](int bytes, int hud_at) {
		hud["hdr_ui_table"] = {{"bytes", bytes}, {"ui_offset", hud_at}};
		const auto t        = Read(r).framegen.without_hud->hdr_table;
		return std::pair {t.bytes, t.hud};
	};
	CHECK((table(64, 16) == std::pair {64u, 16u}) && (table(100, 16) == std::pair {96u, 32u}) && (table(64, 48) == std::pair {96u, 32u})); // not beyond it
	hud.erase("hdr_composite_shader_hashes");
	CHECK(Read(r).framegen.without_hud->hdr_hud_passes.empty());
	CHECK((WithoutEffect(r) == Names {"taa.hudless.hdr_ui_blend_shader_hashes", "taa.hudless.hdr_ui_table"}));
	hud["encoding"] = "srgb_a2b10g10r10";
	CHECK(Read(r).framegen.without_hud->way == Way::Scene);
	hud["encoding"] = "replay_a2b10g10r10";
	CHECK(!Read(r).framegen.without_hud); // this pass has the scene in registers
	hud["scene"]      = Parse("[0]");
	const auto replay = *Read(r).framegen.without_hud;
	CHECK(replay.way == Way::Replay && replay.other_composites.empty() && replay.scene.inline_ud && replay.scene.ud == 0 && replay.hud_register == 8);
	hud["ui"] = Parse("[16]");
	CHECK(Read(r).framegen.without_hud->hud_register == 16);
	for (const char* nowhere: {"[25]", "[8, 0]"}) {
		hud["ui"] = Parse(nowhere);
		CHECK(!Read(r).framegen.without_hud);
	}
	hud["encoding"] = "another";
	CHECK(!Read(r).framegen.without_hud);
}

PICTURE_TEST(ProfileOfExactInputs) {
	auto  r   = Studied();
	auto& taa = r["taa"];
	CHECK(!Read(r).taa->exact);
	taa["exact_inputs"] = Parse(R"({"reactive_mask": [2, 336]})");
	CHECK(!Read(r).taa->exact && (WithoutEffect(r) == Names {"taa.exact_inputs"})); // of which formats?
	taa["formats"] = Parse(R"({"color": 71, "depth": 22, "motion": 29, "output": 36})");
	const auto e   = *Read(r).taa->exact;
	CHECK(Is(e.mask, 2, {336}) && e.color_format == 71 && e.depth_format == 22 && e.motion_format == 29 && e.output_format == 36 && WithoutEffect(r).empty());
	taa["exact_inputs"] = Json::object();
	CHECK(!Read(r).taa->exact);
}

PICTURE_TEST(ProfileOfTheOrderOfJitters) {
	for (auto r: {Studied(), Found()}) {
		auto& taa = r["taa"];
		CHECK(!Read(r).taa->jitter_order);
		const Json good = Parse(R"({"at": 4099, "from": "49ffc048f7f7", "game": 8})");
		taa["jitter_order"] = good;
		const auto order    = Read(r).taa->jitter_order;
		CHECK(order && order->code.rva == 4099 && order->code.len == 6 && order->code.from[0] == 0x49 && order->code.from[5] == 0xf7 && order->own == 8 && WithoutEffect(r).empty());
		// One field that cannot be used, and there is no order: not the half of it. The rest of the profile stays.
		const auto none = [&](const Json& entry) {
			taa["jitter_order"] = entry;
			const auto names    = WithoutEffect(r);
			CHECK(Read(r).usable && !Read(r).taa->jitter_order && std::find(names.begin(), names.end(), "taa.jitter_order") != names.end());
		};
		for (const auto& [key, value]: {std::pair {"at", Json("0x1003")}, {"at", Json(-1)}, {"at", Json(nullptr)}, {"from", Json("9")}, {"from", Json("9G")}, {"from", Json("")}, {"from", Json(90)},
		                                {"from", Json("909090909048f7f7f7")}, {"from", Json("48f7f7")}, {"from", Json("9048f7f7")}, {"from", Json("49ffc048f7f6")}, // too long, too short twice, no div rdi
		                                {"game", Json(0)}, {"game", Json(73)}, {"game", Json("8")}, {"game", Json(nullptr)}}) {
			Json bad = good;
			bad[key] = value;
			none(bad);
		}
		for (const auto& other: {Json::array(), Json::object(), Json::array({good}), Json("c4")}) none(other);
		Json two      = good; // with Halton's places
		two["places"] = Parse(R"({"at": 70, "from": "8b8c87b4010000", "own": 3, "halton": 2, "first": 1, "object": 14, "kind_at": 432})");
		taa["jitter_order"] = two;
		const auto places   = Read(r).taa->jitter_order->places;
		CHECK(places && places->code.rva == 70 && places->code.len == 7 && places->code.from[1] == 0x8c && places->own == 3 && places->halton == 2 && places->first == 1 && places->object == 14 &&
		      places->kind_at == 432 && WithoutEffect(r).empty());
		for (const auto& [key, value]: {std::pair {"at", Json("70")}, {"from", Json("8b0c87")}, {"from", Json("8b97b0010000")}, {"from", Json("8b0db4010000")}, {"from", Json(nullptr)}, // (too short; another register; by its own place)
		                                {"own", Json(2)}, {"own", Json(-1)}, {"halton", Json(3)}, {"halton", Json(128)}, {"first", Json(2)}, {"first", Json(nullptr)}, {"object", Json(2)}, {"object", Json(16)},
		                                {"object", Json(nullptr)}, {"kind_at", Json(-1)}, {"kind_at", Json(nullptr)}}) {
			Json bad          = two;
			bad["places"][key] = value;
			none(bad);
		}
		Json former       = good; // of a file from some days of December 2026: a length for Kyty's upscalers, which is calculated since
		former["upscaler"]  = 19;
		taa["jitter_order"] = former;
		CHECK(Read(r).taa->jitter_order && (WithoutEffect(r) == Names {"taa.jitter_order.upscaler"}));
	}
}

PICTURE_TEST(ProfileOfTheNoiseStep) {
	for (auto r: {Studied(), Found()}) {
		auto& taa = r["taa"];
		CHECK(!Read(r).taa->noise_step);
		const Json good   = Parse(R"({"at": 4096, "from": "8b840820010000"})");
		taa["noise_step"] = good;
		const auto step   = Read(r).taa->noise_step;
		CHECK(step && WithoutEffect(r).empty() && step->at.rva == 4096 && step->at.len == 7 && step->at.from[0] == 0x8b);
		for (const char* bad: {R"({"at": 4096})", R"({"from": "8b840820010000"})", R"({"at": 4096, "from": "8b840820"})", R"({"at": -1, "from": "8b840820010000"})"}) {
			taa["noise_step"] = Parse(bad);
			CHECK(Read(r).usable && !Read(r).taa->noise_step && !WithoutEffect(r).empty());
		}
	}
}

PICTURE_TEST(ProfileOfTheFadePattern) {
	for (auto r: {Studied(), Found()}) {
		auto& taa = r["taa"];
		CHECK(!Read(r).taa->fade_pattern);
		const Json good = Parse(R"({"table": 8192, "table_hash": "1abe397360aa56e9", "reads": [4096, 4200], "after_read": "f7df66333c70", "frame_at": 4300, "frame_code": "c5f81106895648",
			"records": [9000, 9076], "indexes": [9200, 9204], "thread_flags": -240, "thread_mask": 38})");
		taa["fade_pattern"] = good;
		const auto pattern  = Read(r).taa->fade_pattern;
		CHECK(pattern && WithoutEffect(r).empty() && pattern->table == 8192 && pattern->table_hash == 0x1abe397360aa56e9 && pattern->reads == std::vector<uint32_t>({4096, 4200}));
		CHECK(pattern->after_read.len == 6 && pattern->after_read.from[0] == 0xf7 && pattern->frame.rva == 4300 && pattern->frame.len == 7 && pattern->frame.from[6] == 0x48);
		CHECK(pattern->records[0] == 9000 && pattern->records[1] == 9076 && pattern->indexes[0] == 9200 && pattern->indexes[1] == 9204);
		CHECK(pattern->thread_flags == -240 && pattern->thread_mask == 38);
		// One field that is missing or cannot be used, and there is no entry. The rest of the profile stays.
		const auto none = [&](const Json& entry) {
			taa["fade_pattern"] = entry;
			const auto names    = WithoutEffect(r);
			CHECK(Read(r).usable && !Read(r).taa->fade_pattern && std::find(names.begin(), names.end(), "taa.fade_pattern") != names.end());
		};
		for (const auto& [key, value]: good.items()) {
			Json without = good, other = good;
			without.erase(key);
			other[key] = "0x";
			none(without), none(other);
		}
		for (const auto& [key, value]: {std::pair {"reads", Json::array()}, {"reads", Json({1, 2, 3, 4, 5})}, {"after_read", Json("f7df66333c70909090")}, {"frame_code", Json("90909090")},
		                                {"frame_code", Json("909090909090909090")}, {"records", Json({9000})}, {"records", Json({9000, 9076, 9152})}, {"indexes", Json({9200, -1})},
		                                {"thread_flags", Json(int64_t {1} << 40)}, {"thread_mask", Json(0)}, {"thread_mask", Json(256)}}) {
			Json bad = good;
			bad[key] = value;
			none(bad);
		}
		for (const auto& other: {Json::array(), Json::object(), Json::array({good}), Json("c5")}) none(other);
	}
}

// A copy from before the entry (schema_version 3) loses that alone: it is used with what it has, and said to be older.
PICTURE_TEST(ProfileFromBeforeTheOrderOfJitters) {
	for (const char* name: {"/PPSA38500-01.002.001-4a8b2d1dc72d.json", "/PPSA38500-01.003.001-a8a89fac5b24.json"}) {
		std::ifstream in(std::string(KYTY_TITLE_PROFILES) + name);
		Json          file = Json::parse(in);
		const auto    now  = Titles::ParseProfile(file.dump());
		CHECK(now.usable && !now.outdated && now.taa->jitter_order && now.taa->exact && now.last_pass);
		file["schema_version"] = 3;
		file["runtime"]["taa"].erase("jitter_order");
		const auto before = Titles::ParseProfile(file.dump());
		CHECK(before.usable && before.outdated && !before.taa->jitter_order);
		CHECK(before.taa->shader == now.taa->shader && before.taa->exact && before.last_pass && before.start_sizes == now.start_sizes);
	}
}

PICTURE_TEST(ProfileOfPssrAndDepth) {
	auto       r    = Studied();
	const auto bare = Read(r);
	CHECK(!bare.pssr.pro_packets && bare.pssr.scene_pass.shader_hash == 0 && !bare.framegen.depth);
	r["pssr"] = Parse(R"({"pro_packets": true, "scene_pass": {"shader_hash": "f1", "constants_pointer": 208, "projection": 64}})");
	const auto p = Read(r);
	CHECK(p.pssr.pro_packets && p.pssr.scene_pass.shader_hash == 0xf1 && p.pssr.scene_pass.constants == 208 && p.pssr.scene_pass.projection == 64);
	r["pssr"]["scene_pass"].erase("projection");
	CHECK(Read(r).pssr.pro_packets && Read(r).pssr.scene_pass.shader_hash == 0);
	auto fsr3              = Fsr3();
	fsr3["framegen_depth"] = Parse(R"({"inverted": false, "infinite_far": true})");
	CHECK(!Read(fsr3).framegen.depth->inverted && Read(fsr3).framegen.depth->infinite_far && WithoutEffect(fsr3).empty());
}

PICTURE_TEST(ProfileOfAToneTable) {
	auto r = Studied();
	CHECK(!Read(r).tone);
	const auto whole = Parse(R"({"kind": "aces_settings_v1", "shader_hash": "f2", "table_ud": 2, "table_bytes": 56, "settings_offset": 0,
	                             "constants_pointer": 48, "constants_bytes": 44})");
	r["tone_table"]  = whole;
	const auto t     = Read(r).tone;
	CHECK(t && t->shader == 0xf2 && t->user_data == 2 && t->bytes == 56 && t->settings == 0 && t->constants == 48 && t->constants_bytes == 44);
	CHECK(WithoutEffect(r).empty());
	for (const char* key: {"kind", "shader_hash", "table_ud", "table_bytes", "constants_bytes"}) {
		r["tone_table"] = whole;
		r["tone_table"].erase(key);
		CHECK(!Read(r).tone);
	}
	for (const auto& [key, value]: {std::pair {"table_bytes", 68}, {"table_bytes", 52}, {"constants_pointer", 8}, {"table_ud", 15}, {"constants_bytes", 68}}) {
		r["tone_table"]      = whole;
		r["tone_table"][key] = value; // outside the table, or one part in another
		CHECK(!Read(r).tone);
	}
}

PICTURE_TEST(ProfileFieldsWithoutEffect) {
	CHECK(WithoutEffect(Fsr3()).empty() && WithoutEffect(Studied()).empty() && WithoutEffect(Found()).empty());
	auto  r   = Studied();
	auto& taa = r["taa"];
	r["note"] = taa["evidence"] = taa["upscale_composite_note"] = taa["jitter"]["meaning"] = "for people";
	CHECK(WithoutEffect(r).empty());
	taa["framegen_cadence"] = "fixed_2x";          // a word nobody knows
	taa["colour"]           = Parse("[0, 8]");     // a name nobody knows
	taa["jitter"]["sign"]   = "down";              // another kind of value
	taa["formats"]          = Parse(R"({"depth": -1})");
	taa["consumer_shader_hashes"] = Parse(R"(["b2"])"); // only beside consumer_shader_hash
	taa["render_size"]      = nullptr;             // the same as no field
	CHECK((WithoutEffect(r) == Names {"taa.colour", "taa.consumer_shader_hashes", "taa.formats.depth", "taa.framegen_cadence", "taa.jitter.sign"}));
	CHECK(Read(r).usable && !Read(r).framegen.dynamic_only && Read(r).taa->numbers.jitter_sign[1] == 1.0f);
	taa["upsampling_shader_hashes"] = Parse(R"(["1", "2", "3", "4", "5", "6", "7", "8", "9"])"); // more than are looked for
	const auto names                = WithoutEffect(r);
	CHECK(Read(r).taa->upscaling_shaders.size() == 8 && std::find(names.begin(), names.end(), "taa.upsampling_shader_hashes") != names.end());
	auto many                    = Fsr3();
	many["executor_return_rvas"] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
	CHECK(Read(many).fsr3->executor_returns.size() == 8 && (WithoutEffect(many) == Names {"executor_return_rvas"}));
	taa["consumer_shader_hash"]   = "b1";
	taa["consumer_shader_hashes"] = Parse(R"(["b2", "", "0x", 5, "12zz"])"); // the mistyped ones are left out
	CHECK(Read(r).taa->readers == (std::vector<uint64_t> {0xb1, 0xb2}));
}

// Numbers that would lead somewhere else than into the executable, and registers that a pass does not have.
PICTURE_TEST(ProfileNumbersOutOfRange) {
	const auto reads = [](Json r) { // with every place there is
		const auto p = Read(r);
		return p.usable && p.render_sizes.has_value() && p.fingerprint.size() == 2;
	};
	CHECK(reads(Fsr3()));
	constexpr uint64_t kTooFar = 0x100000000, kFarthest = ~uint64_t {0};
	for (const char* place: {"table_rva", "renderer_rva", "override_offset", "index_offset", "table_pointer_offset", "render_size_rva", "scale_pair_rva"}) {
		for (const uint64_t far: {kTooFar, kFarthest}) {
			auto r                             = Fsr3();
			r["resolution_controller"][place] = far;
			CHECK(!Read(r).render_sizes && (WithoutEffect(r).size() >= 1));
		}
		auto r                             = Fsr3();
		r["resolution_controller"][place] = kTooFar - 1;
		CHECK(reads(r));
	}
	for (const char* place: {"rva", "u64_module_rva"}) {
		auto r                       = Fsr3();
		r["fingerprint"][0][place] = kTooFar;
		CHECK(Read(r).fingerprint.size() == 1);
	}
	auto high           = Fsr3();
	high["module_base"] = kFarthest; // (then it is where every executable is)
	CHECK(Read(high).base == 0x900000000);
	high["module_base"]          = 0x900000000;
	high["executor_return_rvas"] = {16, kTooFar};
	CHECK(Read(high).fsr3->executor_returns == std::vector<uint64_t> {0x900000010});

	auto  hud     = Studied();
	auto& without = hud["taa"]["hudless"] = Parse(R"({"encoding": "replay_a2b10g10r10", "scene": [24], "ui": [24], "composite_shader_hash": "e1"})");
	CHECK(Read(hud).framegen.without_hud); // the last register that has seven behind it
	without["scene"] = Parse("[25]");
	CHECK(!Read(hud).framegen.without_hud);
}

PICTURE_TEST(ProfileListsHaveAnEnd) {
	auto r = Studied();
	auto list = Json::array();
	for (int i = 1; i <= 70; i++) list.push_back(std::to_string(i));
	r["taa"]["consumer_shader_hash"]   = "b1";
	r["taa"]["consumer_shader_hashes"] = list;
	CHECK(Read(r).taa->readers.size() == 65 && (WithoutEffect(r) == Names {"taa.consumer_shader_hashes"}));
	auto many  = Fsr3();
	auto check = many["fingerprint"][1];
	for (int i = 0; i < 70; i++) many["fingerprint"].push_back(check);
	CHECK(Read(many).fingerprint.size() == 64 && (WithoutEffect(many) == Names {"fingerprint"}));
}

PICTURE_TEST(ProfileThatCannotBeUsed) {
	const auto why = [](const char* text) {
		const auto p = ParseProfile(text);
		return p.usable || p.taa || p.fsr3 ? std::string("usable") : p.why;
	};
	CHECK(why("{\"runtime\": [1, 2") == "profile is not valid JSON" && why("[]") == "profile is not valid JSON");
	CHECK(why("{}") == "no supported upscaler interface" && why(R"({"runtime": null})") == "no supported upscaler interface");
	CHECK(why(R"({"runtime": null, "capabilities": {"upscaler": {"reason": "PSSR only"}}})") == "PSSR only");
	CHECK(why(R"({"runtime": {"adapter": "taa_paths_v1"}})") == "profile taa block missing");
	CHECK(why(R"({"runtime": {"adapter": "psml_legacy_r2"}})") == "profile adapter psml_legacy_r2 is not implemented in this build");
	const auto gone = LoadProfile("/nonexistent/profile.json");
	CHECK(!gone.usable && gone.why == "profile unreadable" && gone.path == "/nonexistent/profile.json");
}

PICTURE_TEST(ProfileFromAnOlderKyty) {
	const auto outdated = [](const Json& version) {
		Json file = {{"runtime", Studied()}};
		if (!version.is_null()) file["schema_version"] = version;
		const auto p = ParseProfile(file.dump());
		CHECK(p.usable); // with what it has
		return p.outdated;
	};
	CHECK(outdated(nullptr) && outdated(kProfileVersion - 1) && outdated("3") && !outdated(kProfileVersion) && !outdated(kProfileVersion + 1));
}

PICTURE_TEST(ProfileOfTheRunningTitle) {
	static Names lines;
	LogSetSink([](const char* line) { lines.emplace_back(line); });
	const std::string folder = "/tmp/picture-profiles-" + std::to_string(getpid());
	std::filesystem::create_directories(folder);
	const auto put  = [&](const char* name, const std::string& text) { std::ofstream(folder + "/" + name) << text; };
	const auto said = [](const char* part) { return !lines.empty() && lines.back().find(part) != std::string::npos; };

	for (const char* name: {"PPSA00001-01.json", "PPSA0000-01.json", "PPSA00000.json", "PPSA00000-01.runtime.json", "PPSA00000-01.calibration.json"}) put(name, "{}");
	const auto none = ProfileOf("", folder, "PPSA00000");
	CHECK(!none.usable && none.path.empty() && none.title == "PPSA00000 (no profile)" && none.why == "no upscaler profile for this title");
	CHECK(lines.size() == 1 && said("\"why\":\"no upscaler profile for this title\""));
	put("PPSA00000-01.json", "{}"); // the scanner's, not chosen
	CHECK(!ProfileOf("", folder, "PPSA00000").usable && lines.size() == 3 && lines[1].find(folder + "/PPSA00000-01.json") != std::string::npos);
	CHECK(!ProfileOf("", folder, "").usable && !ProfileOf("", folder + "/none", "PPSA00000").usable && lines.size() == 5);

	auto runtime      = Fsr3();
	runtime["colour"] = 1;
	put("chosen.json", Json {{"schema_version", kProfileVersion}, {"runtime", runtime}}.dump());
	lines.clear();
	const auto chosen = ProfileOf(folder + "/chosen.json", folder, "PPSA00000");
	CHECK(chosen.usable && chosen.path == folder + "/chosen.json" && lines.size() == 2 && lines[0].find("\"without_effect\":\"colour\"") != std::string::npos);
	CHECK(said("\"usable\":1,\"returns\":2,\"drs\":1"));
	put("chosen.json", Json {{"schema_version", kProfileVersion - 1}, {"runtime", Fsr3()}}.dump());
	lines.clear();
	CHECK(ProfileOf(folder + "/chosen.json", folder, "PPSA00000").outdated && lines.size() == 2);
	CHECK(lines[0] == "{\"event\":\"profile_outdated\",\"wanted_schema_version\":4}");
	std::filesystem::remove_all(folder);
	LogSetSink(nullptr);
}
