// What is known of one executable of one game: where it asks for its upscaling and how its passes read their images. Found by
// tools/upscaler-scan and written to a file a title; read by upscaler/titleProfile.h. Nothing here is a setting, and nothing decides.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "graphics/picture/gpu/motionReconstruct.h"
#include "graphics/picture/gpu/guestRead.h"

namespace NativeUpscaler::Profiles {

// What the table of a TAA holds for the upscaler beside the four images, where both have been checked on a game. With it, the frames of the
// composite route have to be exact: these image formats, a jitter read and within half a pixel.
struct TemporalInputs {
	Picture::Gpu::Path mask; // the T# of an R8 reactive mask: what moves without motion vectors, as particles and leaves do
	uint32_t           color_format = 0, depth_format = 0, motion_format = 0, output_format = 0;
};

// Every address comes from the executable itself (the FidelityFX job executor's return addresses and stack slots, the FSR 3 dispatcher, the
// shader headers). The running executable is checked against `fingerprint` before any of it is used, and nothing is written to the game's
// memory unless the profile maps its resolution controller.
struct TitleProfile {
	bool                    usable  = false; // a runtime block for the adapter this build implements
	bool                    builtin = false;
	std::string             path, why, sha256, title;
	uint64_t                base = 0x900000000ull; // Kyty maps the main executable here
	std::array<uint64_t, 8> returns {};
	unsigned                return_count = 0;
	int64_t                 job_slot = 0, backend_slot = 0, desc_slot = 0;
	uint64_t                disp_ret = 0, disp_lo = 0, disp_hi = 0;
	uint64_t                shader_lo = 0, shader_hi = 0;
	uint32_t                magic     = 0;
	struct Check {
		uint64_t va = 0, value = 0;
		unsigned bytes = 0;
	};
	std::vector<Check> fingerprint;
	// The title's own render-resolution controller (fixed presets), when known for this executable.
	bool     drs = false;
	uint64_t drs_table = 0, drs_override = 0, drs_index = 0, drs_table_ptr = 0, drs_render_size = 0, drs_scale = 0;
	bool     IsExecutorReturn(uint64_t pc) const {
        for (unsigned i = 0; i < return_count; i++) {
            if (returns[i] == pc) return true;
        }
        return false;
	}
	bool DispatcherReturn(uint64_t r) const { return disp_ret != 0 ? r == disp_ret : (r >= disp_lo && r < disp_hi); }

	// ---- adapter taa_paths_v1: a title's own TAA pass, found by tools/upscaler-scan (taa_detect, isa_paths) ----
	// The pass is the compute shader whose code hash is taa_hash. Each input is reached from its user data the way the
	// shader's own instructions reach it: ud pair -> 64-bit pointer loads at offs[0..n-2] -> descriptor at offs[n-1].
	using Path = Picture::Gpu::Path;
	// Manual raster TAA route: collect the pixel shader's inputs, then replace its output immediately before
	// a verified compute or raster consumer. When replaced, both TAA MRTs are updated for fallback.
	bool     taa_raster = false, taa_sizes_integer = false;
	bool     taa_dynamic_framegen_only = false;
	uint64_t taa_consumer_hash = 0;
	// taa.output_consumer {"shader_hash", "output": path}: a compute TAA whose result a later pass converts into the scene
	// image (Marvel's Wolverine: the resolve stores an encoded 10:10:10:2 image, a copy pass decodes it into the 11:11:10
	// scene that transparents and the composite then use). HLX takes the TAA's inputs at its dispatch, which still runs,
	// and replaces that later pass, writing the scene image (its `output`) itself.
	uint64_t taa_out_consumer_hash = 0;
	std::vector<uint64_t> taa_consumer_hashes; // explicitly verified alternative consumers
	bool     taa      = false;
	uint64_t taa_hash = 0;
	// taa.upsampling_shader_hashes: the same pass's shaders while the engine's TAA upsampling is on (Unreal Engine 4's
	// r.TemporalAA.Upsampling: other permutations, other code hashes; the engine picks one by the render size's share of
	// the output: below 50 %, 50 to 71 %, 71 to 100 %). Their descriptors are on the same paths; only the output image
	// is larger than the inputs. A profile that names them lets Kyty turn the upsampling on with a Kyty upscaler
	// (loader/renderDrsBounds WantUpsampling), so the upscaler writes at the output size. At most 8 are read.
	std::vector<uint64_t> taa_upsampling_hashes;
	[[nodiscard]] bool IsTaaUpsampling(uint64_t h) const {
		return h != 0 && std::find(taa_upsampling_hashes.begin(), taa_upsampling_hashes.end(), h) != taa_upsampling_hashes.end();
	}
	[[nodiscard]] bool IsTaa(uint64_t h) const { return h != 0 && (h == taa_hash || IsTaaUpsampling(h)); }
	Path     taa_color, taa_depth, taa_motion, taa_output, taa_keep_flag, taa_jitter; // taa_jitter: last offset = two floats
	// A resolve that writes two images (static routes: taa.outputs): the displayed one and the next frame's history,
	// told apart at run time (which one the next invocation reads back); taa.history: the history read's path(s).
	std::vector<Path> taa_outputs, taa_history;
	Path              taa_out_consumer_output;
	Path     taa_render_size, taa_output_size; // two floats each (the TAA's own constants), optional
	Path     taa_scale;                        // a V#: the float at its base + taa_scale_off scales the output (exposure)
	uint32_t taa_scale_off = 0;
	uint32_t taa_format[4] {};      // expected formats: color, depth, motion, output (0: any)
	bool     taa_jitter_uv = true;  // jitter values in UV units (pixels = value * render size)
	float    taa_jitter_sign[2] {1.0f, 1.0f};
	float    taa_mv_sign = -1.0f;   // motion vectors in UV units, current minus previous: FSR's scale is -render size
	bool     taa_display_mirror_x = false; // final composite reverses X; FG's colour, guides and jitter use display coordinates
	bool     taa_startup_presets = false; // the launcher applied the profile's render constants before title initialization
	bool     taa_has_startup_presets = false; // the profile has render presets (applied at start when HLX runs)
	// KYTY_RENDER_PRESET_SCALED=1: the output height the startup plan's render size was chosen for (its
	// render_preset_reference_height, StartupPresetReferenceHeight). 2160 otherwise: the shipped plans' 4K output.
	int      taa_preset_reference_height = 2160;
	uint64_t taa_composite_hash = 0; // optional lower-resolution scene/UI composite to replace with HLX's output
	Path     taa_composite_scene;
	// upscale_composite kind "table_bicubic_v1" (the open-world title): the composite reads its scene T# from a table
	// at user data pair taa_composite_ud, and its sizes through a pointer in that table (source w, h as floats at +0, +4).
	// Kyty replaces the user data pair with a private copy of the table: HLX's output as the scene, a copy of the
	// constants with the source size set to the output size (the bicubic lookup becomes 1:1).
	bool     taa_composite_table = false;
	uint32_t taa_composite_ud = 0;           // user data pair replaced (DeS: 0, the globals root)
	uint32_t taa_composite_table_bytes = 0;  // copied table size
	uint32_t taa_composite_scene_off = 0;    // scene T# in the table
	uint32_t taa_composite_consts_ptr = 0;   // pointer to the constants in the table
	uint32_t taa_composite_consts_bytes = 0; // copied constants size
	uint32_t taa_composite_scene_format = 71; // the scene's texture format (the open-world title: 50, 2_10_10_10 UNORM)
	bool     taa_composite_ldr = false;      // the scene is display-referred (after tone mapping): no HDR, no auto exposure
	std::vector<uint32_t> taa_composite_counts {4}; // the composite draw's vertex count(s) (DeS 4, the open-world title 3)
	// upscale_composite "keep_taa_shader_hashes": code hashes of post passes (full-screen draws or compute dispatches) that
	// only run in a title state whose post chain cannot work on the unresolved jittered scene the composite route leaves
	// (the open-world title's focus view runs a depth-of-field chain on it, its pause and loading screens a blur pyramid).
	// While one of them runs, the title's TAA keeps running and the composite upscales its resolved result (as
	// KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1 does for every frame). (adapters/taa/keepTaa.h).
	std::vector<uint64_t> taa_keep_taa_hashes;
	// upscale_composite "hdr": the title's final pass when it outputs HDR, a shader of its own over another scene
	// (the open-world title: 72d4117c259f8461 over an 11_11_10 FLOAT scene, scene-referred). Same table layout as the SDR one.
	uint64_t taa_composite_hash_hdr         = 0;
	uint32_t taa_composite_scene_format_hdr = 0;
	bool     taa_composite_ldr_hdr          = false;
	// upscale_composite.hdr "keep_taa_shader_hashes": post passes as in taa_keep_taa_hashes that the title runs only with
	// its HDR output (permutations of their own, another code hash). Matched in addition to taa_keep_taa_hashes, and only
	// while the HDR final pass is the one in use (CompositeHdr). Read only with a valid "hdr" object (shader_hash and
	// scene_format), as the other HDR fields.
	std::vector<uint64_t> taa_keep_taa_hashes_hdr;
	float    taa_near = 0.1f, taa_far = 10000.0f, taa_fov = 1.0f;
	bool     taa_depth_linear = false; // "depth_linear": the depth input is view depth (converted to reversed Z at near 0.1)
	// "motion_vectors": "ue4_velocity_depth_v1" with "motion_reconstruction": {"view": [ud, off...] (the path to the view
	// constant buffer's V#), "clip_to_prev_clip": its matrix's byte offset there, "velocity_scale", "velocity_bias"}: the
	// motion input is a UE4 velocity image (moving objects only, encoded); mv_ue4.s writes the full UV motion field into
	// the upscaler's motion region instead of a copy (gpu/motionReconstruct.h). Off unless a profile names it.
	bool                      taa_mv_reconstruct = false;
	Path                      taa_mv_view;
	Picture::Gpu::MotionReconstruct::Params taa_mv_params;
	uint32_t taa_hlx_flags = 0;     // 0: Kyty's default
	// Frame generation's HUD-less frame: the title's final composite (pixel shader hash) draws its UI over this scene
	// (a T# path from the composite's user data); Kyty saves sRGB(scene) there (fg_hudless.s). 0: none.
	bool     taa_hl_replay = false; // replay the title's own composite with a transparent UI texture
	bool     taa_hl_rgba8  = false; // "rgba8_composite": the upscale composite saves HLX's output as an 8_8_8_8 HUD-less frame
	uint64_t taa_hl_hash = 0;
	// "composite_shader_hashes" (rgba8_composite only): further composites that draw the scene into the display before
	// the UI, in output modes the main one does not run in (the open-world title at output 1080 composites without upscaling).
	std::vector<uint64_t> taa_hl_hashes;
	// "hdr_composite_shader_hashes" (rgba8_composite only): the pass that writes the scene into a 2_10_10_10 (HDR10) display
	// before the UI, matched only while the title's HDR final pass is in use (CompositeHdr()). Empty: no HDR HUD-less frame.
	std::vector<uint64_t> taa_hl_hashes_hdr;
	// taa.hudless.hdr_ui_blend_shader_hashes: the passes that blend the UI into the scene before the HDR composite (the
	// open-world title's b5196ef7 into its scene-referred intermediate). With HDR composites listed, frame generation
	// takes the HDR HUD-less frame by replaying the composite over a copy of that target made before the blend
	// (FgHdrUiSnapshot / FgHdrReplayDraw), as a copy after the composite holds the UI.
	std::vector<uint64_t> taa_hl_hashes_hdr_ui;
	Path     taa_hl_scene;
	// adapter taa_static_v1 (tools/upscaler-scan static discovery, no launch): the paths come from the shaders; what only
	// data can tell (jitter, vector convention, exposure, depth convention) is calibrated at run time (adapters/calibration)
	// from the constants the TAA reads: its buffers (V# paths) and tables (their base addresses).
	bool              taa_calibrate = false;
	// taa.depth null (a static route whose resolve reads no depth): the frame's depth target (DB registers), read
	// through a descriptor the title itself builds for it (another pass samples it)
	bool              taa_depth_target = false;
	std::vector<Path> taa_cal_buffers, taa_cal_tables;
	uint32_t          taa_cal_buffer_bytes = 2048; // how much of each constant buffer the calibration reads (constants.buffer_bytes)
	bool              taa_jitter_from_image = false; // the jitter is the constant pair whose change the image shows (the open-world title: its TAA reads none)
	uint32_t          taa_guide_lines = 720;         // guide / calibration planes are at most this many lines (factor = ceil(h / lines))
	float             taa_mv_scale_x = 0.0f, taa_mv_scale_y = 0.0f; // calibrated: FSR scale per render pixel axis (0: unset)
};

} // namespace NativeUpscaler::Profiles
