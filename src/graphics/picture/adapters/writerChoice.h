// Who writes the picture of a frame: the one place that decides it. Pure functions of facts that the front reads once.
//
// There are two questions, because a game's upscaling can be several passes and they must agree. Whether the upscaler takes the frame is asked
// at the first of them, and the answer is kept (Admit). Who writes is asked where the picture is written, when the images are known as well
// (ChooseWriter).
#pragma once
#include <cstdint>

namespace Picture::Adapters {

// The upscaler's run, as the session tells it.
enum class RunState : uint8_t { None, Starting, Running, Failed };
struct UpscalerRun {
	RunState state      = RunState::None;
	bool     healthy    = false; // no frame of it has failed since the player chose it
	bool     stop_asked = false; // it goes when no frame uses it any more: no new one is let in
	// A frame may be handed to it now.
	[[nodiscard]] bool Open() const { return state == RunState::Running && healthy && !stop_asked; }
};

struct AdmissionFacts {
	bool        chosen  = false; // the player's choice is an upscaler of Kyty's
	bool        checked = false; // the game's passes were found to be what its profile says
	UpscalerRun run;
	bool        starts_later = false; // the upscaler cannot be started yet: how depends on a pass the game has not drawn so far
	// Asked only of a running upscaler.
	bool in_window = true; // (a comparison that takes turns with the game's own upscaler: it is the upscaler's turn)
	bool size_fits = true; // the frame is not larger than the upscaler's images
};
enum class Admission : uint8_t {
	No,
	Starts,   // no upscaler runs: one is to be started; this frame goes without it
	TooLarge, // it is there, but was made for smaller frames
	Takes,
};
Admission Admit(const AdmissionFacts& f);

enum class Way : uint8_t { // how the game asks for its picture
	InPlace,  // passes of its own write it, FSR 3 or a TAA, and the upscaler's picture goes where theirs went
	HandOver, // a TAA whose result a last pass shows, and that last pass is to show the upscaler's picture: nothing is upscaled yet
	LastPass, // that pass
	Packet,   // a PSSR packet: there is no pass of the game's that could do it
};
struct WriterFacts {
	Way  way    = Way::InPlace;
	bool takes  = false; // the upscaler takes the frame (Admit), or a test mode does
	bool fits   = false; // every image of the frame fits into its images (CheckFit)
	bool guides = false; // frame generation wants this frame's depth and motion
	// InPlace
	bool pass_has_no_memory = false; // the game's upscaler has lent its memory to the system: it must not run
	bool pass_must_run      = false; // the pass only reads what is replaced, or the player wants both to run
	// HandOver
	bool game_resolves = false; // the game's TAA stays for this frame, and the upscaler gets what it wrote
};
enum class Writer : uint8_t {
	Game,       // its own pass; in the last pass, the game's own scene
	Upscaler,
	PlainScale, // Kyty stretches the scene
	LaterPass,  // whoever is chosen at the last pass
};
struct WriterChoice {
	Writer writer    = Writer::Game;
	bool   drop_pass = false; // the game's pass does not run
	bool   guides    = false; // depth and motion are copied for frame generation

	friend bool operator==(const WriterChoice&, const WriterChoice&) = default;
};
WriterChoice ChooseWriter(const WriterFacts& f);

} // namespace Picture::Adapters
