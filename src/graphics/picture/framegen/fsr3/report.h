// What the generator says, and how it ends.
#pragma once

namespace Picture::FrameGen::Fsr3 {

// "[frame generation] <text>" on stderr; the text brings its line end. At most 511 characters.
void Report(const char* format, ...) __attribute__((format(printf, 1, 2)));

// Whether the generator still works. A failure ends it for good, since what failed once would fail at every frame: the log has the cause, the
// player's status that frame generation is off and at which moment, and the game's own frames go on.
class Health {
public:
	explicit Health(void (*off)(const char* why)): off(off) {}

	void Fail(const char* format, ...) __attribute__((format(printf, 2, 3))); // the cause, without "; off" and a line end
	void FailSilently() { failed = true; }                                    // told neither in the log nor to the player
	bool Failed() const { return failed; }
	void MadeFrame() { made_frame = true; } // one that was shown

private:
	void (*off)(const char* why);
	bool failed = false, made_frame = false;
};

} // namespace Picture::FrameGen::Fsr3
