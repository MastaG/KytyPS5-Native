#include "graphics/picture/framegen/memoryNeed.h"

namespace Picture::FrameGen {
namespace {

// The sizes are those the code allocates, summed per pixel of the output (o) and of the guides (g). What cannot be read there (pipelines,
// descriptors, FidelityFX's buffers, alignment) is a rest that was measured at 4K.

// FSR 3. FidelityFX's frame interpolation: the previous frame 4 o, the inpainting pyramid 2.7 o and mask 1 o, five fields of 4 g and a mask of
// 2 g; what it shares with optical flow 12 g; optical flow at half the size, two pyramids 0.7 o. Kyty's depth and motion 8 g. The rest brings it to
// the 175 MiB measured at 4K with guides of 720 lines (PPSA38500, PPSA26344).
constexpr double kFsr3Output = 8.4, kFsr3Guides = 42, kFsr3Rest = 72;
constexpr double kFsr3Hud  = 8; // this frame and the one before without their HUD
constexpr double kFlowCopy = 1; // dynamic: optical flow's half-size copy of the frame

// MAKO FG in Kyty's runtime: two frames of history, the mask of its HUD, optical flow with its copy; the flow tensor of 12 words a pixel. With
// the guide buffer that is 252 MiB on the PSSR route and 490 with frames without HUD; measured 270 and 490 (G35).
constexpr double kMakoOutput = 8 + 1.25 + 1.8, kMakoGuides = 48, kMakoRest = 16;
constexpr double kMakoHud = 4; // the frame with its HUD, to put that back

// Its own program: three images it shares with Kyty, and itself (326 to 356 MiB resident; whether its GPU memory is in that is not known).
constexpr double kProgramOutput = 12, kProgramItself = 356;

double Bytes(Size s) {
	return static_cast<double>(s.w) * s.h;
}
} // namespace

long GeneratorMiB(const GeneratorAsk& ask) {
	const double o = Bytes(ask.output) / static_cast<double>(kMiB), g = Bytes(ask.guides) / static_cast<double>(kMiB), hud = ask.without_hud ? 1 : 0;
	const double frames = 4 * o * (ask.choice.dynamic ? 2 : 1); // (the dynamic cadence has one more waiting)
	double       own    = 0;
	switch (ask.choice.maker) {
		case Maker::None: return 0;
		case Maker::Fsr3: own = (kFsr3Output + kFsr3Hud * hud + (ask.choice.dynamic ? kFlowCopy : 0)) * o + kFsr3Guides * g + kFsr3Rest; break;
		case Maker::Mako:
			own = ask.program ? kProgramOutput * o + kProgramItself : (kMakoOutput + kMakoHud * hud) * o + kMakoGuides * g + kMakoRest;
			break;
	}
	return static_cast<long>(own + frames) + 1;
}

} // namespace Picture::FrameGen
