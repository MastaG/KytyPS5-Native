// What is known of one executable of one game: how it asks for its upscaling, and how its passes read their images. One file an executable
// (beta/title-profiles; its README there names every field), read by titles/profileReader.h. Nothing here is a setting, and nothing decides.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/motionReconstruct.h"
#include "loader/bytePatch.h"

namespace Picture::Facts {
using Gpu::Path;

// ---- The game has FSR 3 of its own ----
// Where the code sits that hands FSR 3's jobs to the GPU, and what is on its stack then. All addresses are the running game's.
struct Fsr3Calls {
	std::vector<uint64_t> executor_returns; // where the job executor's calls of the dispatch function return to
	int64_t               job_slot = 0, backend_slot = 0;  // in the executor's frame
	int64_t               description_slot = 0;            // in the frame of its caller, FSR 3's dispatcher
	uint64_t              dispatcher_return = 0;           // where the executor returns to in the dispatcher; 0: anywhere in it
	uint64_t              dispatcher_first = 0, dispatcher_end = 0;
	uint64_t              header_first = 0, header_last = 0; // the headers of FSR 3's shaders
	uint32_t              header_magic = 0;                  // what each of them begins with

	[[nodiscard]] bool IsExecutorReturn(uint64_t pc) const {
		return std::find(executor_returns.begin(), executor_returns.end(), pc) != executor_returns.end();
	}
	[[nodiscard]] bool IsDispatcherReturn(uint64_t pc) const {
		return dispatcher_return != 0 ? pc == dispatcher_return : pc >= dispatcher_first && pc < dispatcher_end;
	}
};
// The sizes that game can render at, and where it keeps the one it has chosen: Kyty can fix one of them while the game runs.
struct RenderSizeTable {
	uint64_t sizes    = 0; // 16 pairs of width and height
	uint64_t held     = 0; // int32: the entry that is fixed; -1: the game chooses
	uint64_t entry    = 0; // int32: the one in use
	uint64_t sizes_at = 0; // the game's pointer to its table
	uint64_t now      = 0; // the width and height it renders at
	uint64_t scale    = 0; // two floats: its bounds
};

// ---- The game has a TAA of its own ----
// A pass is known by the hash of its shader's code, and each thing it reads by the way its own instructions go to it from the user data.
struct TaaImages {
	Path color, depth, motion, output;
	// Its depth is not among what it reads: the depth image drawn last is taken, through the descriptor another pass samples it with.
	bool     depth_from_target = false;
	uint32_t formats[4] {}; // expected, in the order above; 0: any
	// A TAA that writes two: the picture and its history, which change places. Which is which shows at the first runs, by what `history` reads.
	std::vector<Path> outputs, history; // `outputs`: two or none
};
struct TaaNumbers {
	Path     jitter; // two floats
	bool     jitter_in_uv = true; // else in render pixels
	float    jitter_sign[2] {1.0f, 1.0f};
	float    motion_sign = -1.0f; // of FSR's motion scale: -1 when the vectors are current minus previous
	Path     render_size, output_size; // two numbers each
	bool     whole_sizes = false;      // uint32, else floats
	Path     output_scale;             // the descriptor of a buffer: the float at output_scale_at in it scales what the TAA writes (exposure)
	uint32_t output_scale_at = 0;
};
struct RebuiltMotion { // the motion image holds moving objects only (gpu/motionReconstruct.h)
	Path                           view; // the descriptor of the view's constants
	Gpu::MotionReconstruct::Params encoding;
};
// What the TAA reads that the upscaler can use beside the four images, checked on the game. Where it is known, the upscaler at the last pass
// takes only frames that are exact: images of these formats, a jitter that was read and is within half a pixel.
struct ExactInputs {
	Path     mask; // the descriptor of an R8 reactive mask: what moves without motion vectors, as particles and leaves do
	uint32_t color_format = 0, depth_format = 0, motion_format = 0, output_format = 0; // as TaaImages::formats, none of them "any"
};
struct Converter { // a later pass that turns the TAA's result into the picture the game goes on with; the upscaler takes its place
	uint64_t shader = 0;
	Path     output;
};
struct DrawHistory { // of a TAA that is a draw: it writes its result and a copy, and reads the copy of the frame before
	uint32_t first_register = 8; // where the descriptor of what it reads begins
	uint32_t format         = 71;
};
// The steps of a title's jitters: how many there are, and whether they come in Kyty's order, at Kyty's places where it has some (loader/taaJitterOrder.h), or as the title has
// them.
struct JitterSteps {
	uint32_t frames = 0;
	bool     spread = false;
	bool     operator==(const JitterSteps&) const = default;

	// The step that frame `n` gets.
	[[nodiscard]] constexpr uint32_t Of(uint64_t n) const {
		const auto step = static_cast<uint32_t>(n % frames);
		return spread ? (step % 2 == 0 ? step : step + frames) / 2 : step;
	}
};
// Where a title's code takes a frame's step, for another number of them and another order while an upscaler works (loader/taaJitterOrder.h).
struct JitterOrder {
	// Steps: what three times the size asks for (adapters/taa/jitterRound.h). A longer round would bring little: at five times the size the farthest sample of 200 places
	// is 0.05 render pixels away, and that of 72 is 0.07.
	static constexpr uint32_t kLongest = 72;
	// div rdi, which the bytes end with: rax the frames counted, rdi the title's number of steps, which nothing needs behind it, and rdx 0 and then the step.
	static constexpr uint8_t kDivision[3] = {0x48, 0xf7, 0xf7};

	// A title's code can have more than one sequence of places and Halton's (2, 3) among them: then an upscaler gets those in the place of the title's own. The code takes
	// the number of the sequence into edx, from its TAA's object, and then a frame's step into ecx; behind that it asks for the flags only after setting them.
	struct Places {
		Loader::BytePatch code;        // `from`: mov ecx, [the frame's step]. It runs at any place
		uint8_t           own    = 0;  // the sequence that Halton's can stand in for: with another one, or with none, the title keeps its steps and its places
		uint8_t           halton = 0;
		uint8_t           first  = 0;  // the first step to use: 1, where the title's code gives a corner of the pixel for 0
		uint8_t           object = 0;  // the register, by its number, that has the TAA's object at the division
		uint32_t          kind_at = 0; // in the object: the number of the sequence, 32 bits
	};

	Loader::BytePatch     code; // (`to` is not used)
	uint32_t              own = 0; // the steps that the title sets its TAA up with on this route. It divides by what it has, not by this
	std::optional<Places> places;
};
// The table of which pixels of a 2x2 block a fading see-through object has, and what moves it with the frame (loader/fadePattern.h). Places are offsets from the
// executable's start.
struct FadePattern {
	static constexpr uint32_t kLevels    = 32; // words of 16 bits, four a pixel
	static constexpr size_t   kMostReads = 4;

	uint32_t              table      = 0;
	uint64_t              table_hash = 0; // FNV-1a 64 of its bytes
	std::vector<uint32_t> reads;          // where the code takes its address: lea rax, [rip + table]
	Loader::BytePatch     after_read;     // `from`: what follows each time; it sets the flags before it asks for them
	Loader::BytePatch     frame;          // `from`: where the code writes a frame's record, whose address is in rsi, with its number in edx. It runs at any place
	uint32_t              records[2] {};  // the two records, by their number
	uint32_t              indexes[2] {};  // int32, the number of a thread's record: for most threads the first one,
	int32_t               thread_flags = 0; // for those with one of the bits `thread_mask` in the byte here, from the thread's block, the second
	uint8_t               thread_mask  = 0;
};
// Where the code has the number of a frame in edx, before it writes it into the frame's record (loader/noiseOrder.h).
struct NoiseStep {
	Loader::BytePatch at; // `from`: one or more whole instructions that run at any place and leave edx alone. Behind them edx goes nowhere but into the record
};
struct Taa {
	uint64_t              shader = 0;
	std::vector<uint64_t> upscaling_shaders; // the same pass where the engine's own TAA upscaling is on: the output alone is larger
	std::vector<uint64_t> readers;           // the passes that read the result of a TAA that is a draw; none: it is a dispatch
	DrawHistory           draw_history;
	TaaImages             images;
	TaaNumbers            numbers;
	std::optional<RebuiltMotion> rebuilt_motion;
	std::optional<Converter>     converter;
	std::optional<ExactInputs>   exact;
	Path                         keep_flag;          // a word that is not 0 where the game needs its own TAA
	bool                         view_depth = false; // its depth is a distance; Kyty makes reversed Z of it, with the camera's near plane
	uint32_t                     creation_flags = 0; // FidelityFX's, for an upscaler fed by this pass; 0: not known
	std::optional<JitterOrder>   jitter_order;
	std::optional<FadePattern>   fade_pattern;
	std::optional<NoiseStep>     noise_step;

	[[nodiscard]] bool IsDraw() const { return !readers.empty(); }
	[[nodiscard]] bool IsUpscaling(uint64_t hash) const {
		return hash != 0 && std::find(upscaling_shaders.begin(), upscaling_shaders.end(), hash) != upscaling_shaders.end();
	}
	[[nodiscard]] bool Is(uint64_t hash) const { return hash != 0 && (hash == shader || IsUpscaling(hash)); }
};
// A TAA that was only found in the files, not studied: these constants are watched while the game runs, until jitter, motion and exposure
// have been found among them (adapters/calibration).
struct CalibrationInputs {
	std::vector<Path> buffers;                    // descriptors of constant buffers
	std::vector<Path> tables;                     // addresses of tables
	uint32_t          buffer_bytes      = 2048;   // how much of each is watched
	bool              jitter_from_image = false;  // the TAA does not read its jitter: the picture shows which constants it is
};

// ---- The game's last pass: a draw that shows its picture, scaled to the output ----
// Kyty's upscaler can work here: the pass gets the upscaler's picture in place of the scene.
struct LastPassShader {
	uint64_t shader          = 0;
	uint32_t scene_format    = 71;
	bool     display_colours = false; // the scene is encoded for a display already
};
struct LastPassInputs { // the pass reads a table, and constants that the table points to; offsets and sizes in bytes
	static constexpr uint32_t kMostTable = 64, kMostConstants = 256;
	uint32_t user_data = 0; // the pair of registers with the table's address
	uint32_t bytes     = 0;
	uint32_t constants = 0, constants_bytes = 0; // the pointer to them in the table; they begin with the scene's size as two floats
	bool     inverse_size       = false; // and go on with 1 / width and 1 / height
	bool     scene_in_constants = false; // the scene's descriptor is there, not in the table
	uint32_t scene              = 0;     // where
};
// A full-screen draw before it that puts the scene and the effects made from it together (adapters/composite/effectsPass.h). It reads its images through a table.
struct EffectsPass {
	static constexpr uint32_t kMostTable = 1280;
	uint64_t shader    = 0; // 0: none is known
	uint32_t user_data = 0; // the pair of registers with the table's address
	uint32_t bytes     = 0; // of the table
	uint32_t scene     = 0; // the offset of the scene's descriptor in it: the TAA's result
	// Where the registers have the address of a small table of pointers instead, one of them to this one: its size, and the pointer's offset in it. 0: they do not.
	static constexpr uint32_t kMostRoot = 64;
	uint32_t root_bytes = 0, pointer = 0;
};
struct LastPass {
	LastPassShader                sdr;
	std::optional<LastPassShader> hdr; // the game's other last pass, where it shows HDR
	LastPassInputs                inputs;
	std::vector<uint32_t>         vertex_counts {4};
	EffectsPass                   effects;
	// Passes that need the TAA's result: while one runs the game keeps its TAA (adapters/taa/keepTaa.h).
	std::vector<uint64_t> keep_taa, keep_taa_hdr; // the second list: with `hdr` alone
};

// ---- The game has PSSR (the console's own upscaler, on a PS5 Pro) ----
struct ScenePass { // a compute pass whose constants have the scene's projection, which PSSR's packets do not carry
	uint64_t shader_hash = 0; // 0: none is known
	uint32_t constants   = 0; // the offset of the pointer to its constants in the table that the user data points to
	uint32_t projection  = 0; // the offset of the matrix in the constants
};
struct PssrFacts {
	bool      pro_packets = false; // the packets it sends as on a Pro (--trinity) have been checked: Kyty's upscalers may take them
	ScenePass scene_pass;
};

// ---- The game's tone curve ----
// The compute pass that makes the table with it, by the ACES output transforms, from a block of settings (adapters/tone/). It reads all through one table.
struct ToneTable {
	static constexpr uint32_t kMostTable = 64, kMostConstants = 64;
	uint64_t shader    = 0;
	uint32_t user_data = 0; // the pair of registers with the table's address
	uint32_t bytes     = 0; // of the table
	uint32_t settings  = 0; // the offset of the block's descriptor in it
	uint32_t constants = 0, constants_bytes = 0; // the offset of a pointer to other constants, and all that is read of them
};

// ---- Frame generation ----
struct HdrHudTable { // the table that a pass of hdr_hud_passes reads through, its address in registers 0 and 1; so does the last pass in HDR
	static constexpr uint32_t kMostBytes = 0x60;
	uint32_t                  bytes = kMostBytes; // what is read of both tables
	uint32_t                  hud   = 0x20;       // the offset of the HUD's descriptor
};
struct WithoutHud { // how a frame's picture without its HUD is made: adapters/hud/ways.h
	enum class Way : uint8_t { Scene, Replay, Display };
	Way                   way       = Way::Scene;
	uint64_t              composite = 0;       // the pass that draws the scene into the display
	Path                  scene;               // where that pass has the scene
	std::vector<uint64_t> other_composites;    // the same pass at other output sizes
	std::vector<uint64_t> hdr_composites;      // and in HDR
	std::vector<uint64_t> hdr_hud_passes;      // the passes that blend the HUD into the scene before those
	HdrHudTable           hdr_table;           // with hdr_hud_passes
	uint32_t              hud_register = 8;    // Replay: the pass has the descriptors of scene and HUD in its registers, the HUD's from here on
};
struct DepthConvention { // of the game's depth image
	bool inverted     = true; // the largest value is the nearest
	bool infinite_far = false;
};
struct FrameGeneration {
	bool                      mirrored     = false; // the last pass shows the picture mirrored, left to right
	bool                      dynamic_only = false; // it works only with the dynamic cadence
	uint32_t                  guide_lines  = 720;   // the most lines of the copies of depth and motion
	std::optional<WithoutHud> without_hud;
	std::optional<DepthConvention> depth; // where nothing else says it: a TAA has its creation flags, or a calibration
};

struct Camera {
	float near_plane = 0.1f, far_plane = 10000.0f, fov_y = 1.0f; // the angle in radians
};
struct Check { // a value in the executable
	uint64_t va = 0, value = 0;
	unsigned bytes = 0;
};
struct TitleProfile {
	bool        usable = false; // nothing below `why` holds anything else
	std::string path;           // its file
	std::string title, sha256;  // the title id and version, and the hash of the executable it is for
	std::string why;            // it is not usable
	bool        outdated = false; // its file was written before Kyty knew all these facts: one that is missing may be known by now

	uint64_t                         base = 0x900000000ull; // where Kyty maps the main executable
	std::vector<Check>               fingerprint;           // compared before any address is used
	std::optional<Fsr3Calls>         fsr3;                  // this or `taa`
	std::optional<RenderSizeTable>   render_sizes;
	std::optional<Taa>               taa;
	std::optional<CalibrationInputs> calibration;
	std::optional<LastPass>          last_pass;
	PssrFacts                        pssr;
	std::optional<ToneTable>         tone;
	FrameGeneration                  framegen;
	Camera                           camera;
	bool                             start_sizes = false; // there are plans that fix its render size at the start (titles/startPlan.h)

	[[nodiscard]] bool TaaIsDraw() const { return taa && taa->IsDraw(); }
	[[nodiscard]] bool RebuildsMotion() const { return taa && taa->rebuilt_motion; }
	[[nodiscard]] bool ViewDepth() const { return taa && taa->view_depth; }
	[[nodiscard]] bool LastPassHasTable() const { return last_pass && !last_pass->inputs.scene_in_constants; } // (the second kind of last pass, `table_bicubic_v1`)
	[[nodiscard]] bool LastPassHasHdr() const { return last_pass && last_pass->hdr; }
};

} // namespace Picture::Facts
