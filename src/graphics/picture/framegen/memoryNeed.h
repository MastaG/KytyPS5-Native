// How much memory frame generation takes, beside its guide buffer: the question before a start needs all of it.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/generatorChoice.h"

namespace Picture::FrameGen {

struct GeneratorAsk {
	Choice choice;
	bool   program = false;     // MAKO FG's own program, not Kyty's runtime for its model
	Size   output {};           // of the pictures
	Size   guides {};           // the largest plane of depth and motion; 0 x 0: it reads none
	bool   without_hud = false; // the title's frames come without their HUD too
};
// In MiB: the generator's own images and buffers, and the frames that it keeps in the presenter's pool.
long GeneratorMiB(const GeneratorAsk& ask);

} // namespace Picture::FrameGen
