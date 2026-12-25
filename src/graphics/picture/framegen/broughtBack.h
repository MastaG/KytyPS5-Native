// What the end of a generator has brought back, beside what its start was counted at (memoryNeed.h): one line of the log, `framegen_took`, so that every run on
// the board that switches frame generation off, or to another kind, measures those figures by itself. Nothing is decided by it. One thread.
#pragma once
#include <algorithm>

#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/generators.h"
#include "graphics/picture/memory/systemMemory.h"

namespace Picture::FrameGen {

class BroughtBack {
public:
	struct Counted { // MiB
		Choice choice;
		Size   frames;
		long   generator = 0, guides = 0;
	};
	// At each look while it makes pictures: the last one is what its end is measured against. The game takes and gives memory too, so the nearer the better.
	void Runs(const Counted& counted, const Memory::SystemMemory& now) {
		counted_ = counted;
		before_  = now;
		since_   = MonoSec();
		open_    = true;
	}
	[[nodiscard]] bool Open() const { return open_; }
	// Nothing of it is left. `guides`: nor of the guide buffer; else that stays, for the next choice or for good, and is not counted.
	void Ended(bool guides, const Memory::SystemMemory& now) {
		if (!open_) return;
		open_              = false;
		const auto& c      = counted_;
		const long  buffer = guides ? c.guides : 0;
		const long  back   = now.available - before_.available + std::max(0L, now.swap_free - before_.swap_free);
		LogJson("{\"event\":\"framegen_took\",\"mode\":\"%s\",\"variant\":%u,\"frames\":[%u,%u],\"generator_mib\":%ld,\"guides_mib\":%ld,\"counted_mib\":%ld,"
		        "\"mib\":%ld,\"gtt_mib\":%ld,\"ms\":%.0f}",
		        Of(ModeOf(c.choice.maker, c.choice.dynamic)).key, c.choice.variant, c.frames.w, c.frames.h, c.generator, buffer, c.generator + buffer, back,
		        before_.gpu - now.gpu, (MonoSec() - since_) * 1e3);
	}

private:
	Counted              counted_;
	Memory::SystemMemory before_;
	double               since_ = 0;
	bool                 open_  = false;
};

} // namespace Picture::FrameGen
