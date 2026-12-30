#include "graphics/picture/framegen/fsr3/works.h"

#include "graphics/picture/framegen/fsr3/generatorRules.h"

#include <utility>

namespace Picture::FrameGen::Fsr3 {

Works::Works(GraphicContext& graphics, const Settings& settings, std::shared_ptr<Health> health)
    : settings_(settings), health_(std::move(health)), ffx(graphics, *health_, Fallbacks(settings_), settings_.half_precision, settings_.filtered_reads, settings_.fill_image, settings_.own_queue ? Queues::Any : Queues::Graphics), inputs(graphics, settings_),
      check(graphics, settings_.check_from_flow_copy, settings_.own_queue ? Queues::Any : Queues::Graphics) {}

Works::~Works() {
	ffx.Free();
	check.Free();
	inputs.Free();
}

bool Works::Serves(const Wanted& wanted) const {
	return wanted.frame == for_.frame && wanted.format == for_.format && wanted.pq == for_.pq && wanted.depth == for_.depth &&
	       wanted.guides.width <= for_.guides.width && wanted.guides.height <= for_.guides.height;
}

bool Works::Make(const Wanted& wanted) {
	const double began = MonoSec();
	if (!inputs.Make(wanted.format, wanted.frame, wanted.guides) || (wanted.dynamic && !inputs.MakeFlowCopy(wanted.format))) {
		health_->Fail("image allocation failed");
		return false;
	}
	if (!ffx.Make({wanted.frame, wanted.guides, inputs.FlowExtent(), wanted.format, wanted.pq, wanted.depth})) return false;
	if (wanted.hudless) inputs.MakeWithoutHud(wanted.format, wanted.frame);
	const bool checks = wanted.dynamic ? settings_.motion_check_dynamic : settings_.motion_check;
	if (checks && !check.Make(wanted.format, inputs.Motion(), inputs.Depth())) {
		Report("motion-vector check unavailable (its resources could not be created)\n");
		check.Free();
	}
	for_ = wanted;
	Report("FSR 3.1 frame interpolation %ux%u, depth and motion up to %ux%u, optical flow %ux%u, %s depth%s%s%s (FidelityFX 3.1.6), made in %.0f ms\n",
	       wanted.frame.width, wanted.frame.height, wanted.guides.width, wanted.guides.height, inputs.FlowExtent().width, inputs.FlowExtent().height,
	       (wanted.depth & 1u) != 0 ? "inverted" : "usual", (wanted.depth & 2u) != 0 ? " to an infinite far plane" : "",
	       ffx.Half() ? ", 16-bit colours" : settings_.half_precision ? ", 32-bit colours: this device has no 16-bit floats" : "",
	       settings_.filtered_reads ? ", filtered reads" : "", (MonoSec() - began) * 1e3);
	return true;
}

} // namespace Picture::FrameGen::Fsr3
