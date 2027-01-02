#include "graphics/picture/framegen/memoryNeed.h"

#include "graphics/picture/framegen/fidelityFxBytes.h"
#include "graphics/picture/framegen/fsr3/memoryNeed.h"
#include "graphics/picture/framegen/helix/memoryNeed.h"
#include "graphics/picture/framegen/lsfg/memoryNeed.h"
#include "graphics/picture/framegen/mako/memoryNeed.h"
#include "graphics/picture/framegen/xefg/memoryNeed.h"

namespace Picture::FrameGen {

uint64_t GeneratorBytes(const GeneratorAsk& ask) {
	const uint64_t waiting = ImageBytes(ask.output, 4) * (ask.choice.dynamic ? 2 : 1); // (the dynamic cadence has one more waiting)
	switch (ask.choice.maker) {
		case Maker::None: break;
		case Maker::Helix: return waiting + Helix::BytesFor(ask.output, ask.guides, ask.hud_moves && ask.without_hud, ask.one_copy);
		case Maker::Fsr3: return waiting + Fsr3::BytesFor(ask.fsr3, ask.output, ask.guides, ask.without_hud, ask.choice.dynamic);
		case Maker::Mako:
			if (ask.program && ask.again) return waiting + Mako::ProgramAgainBytesFor(ask.output); // (the presenter's pool frees those soon after an end)
			return waiting + (ask.program ? Mako::ProgramBytesFor(ask.output) : Mako::RuntimeBytesFor(ask.mako, ask.output, ask.guides, ask.without_hud));
		case Maker::Lsfg: return waiting + Lsfg::BytesFor(ask.lsfg, ask.output);
		case Maker::Xefg: return waiting + Xefg::BytesFor(ask.xefg, ask.output, ask.guides, ask.without_hud);
	}
	return 0;
}

} // namespace Picture::FrameGen
