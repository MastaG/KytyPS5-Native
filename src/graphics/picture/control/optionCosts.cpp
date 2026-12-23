#include "graphics/picture/control/optionCosts.h"

#include "graphics/picture/control/imageOptionsCatalog.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Picture::Control {

namespace C = Catalog;

namespace {
int Bucket(int h) { // the measured table's heights
	return h <= 1080 ? 1080 : h <= 1440 ? 1440 : 2160;
}
// The output height a cost was measured at: its case's "... -> 2560x1440"; a case that names none was measured at 4K.
int CostOutputHeight(const char* what) {
	const char* to = std::strstr(what, "-> ");
	const char* x  = to != nullptr ? std::strchr(to, 'x') : nullptr;
	return x != nullptr ? std::atoi(x + 1) : 2160;
}
} // namespace

int UpscalerMiB(UpscalerKind u, int render_h, int output_h, bool fit) {
	if (u == UpscalerKind::Game || u >= UpscalerKind::Count) return -1;
	const char* key = UpscalerKey(u);
	int         out = Bucket(output_h > 0 ? output_h : 2160);
	int         in  = std::min(Bucket(render_h > 0 ? render_h : out), out);
	if (!fit) in = out = 2160; // the 4K layout
	for (const auto& f: C::kUpscalerMiB) {
		if (std::strcmp(f.option, key) == 0 && f.render == in && f.output == out) return f.mib;
	}
	return -1;
}

int UpscalerNeedMiB(UpscalerKind u, int render_h, int output_h, bool fit) {
	const int mib = UpscalerMiB(u, render_h, output_h, fit);
	return mib < 0 && u == UpscalerKind::HlxFull ? UpscalerMiB(UpscalerKind::Hlx, render_h, output_h, fit) : mib;
}
int FrameGenMiB(FrameGenMode mode) {
	if (mode == FrameGenMode::Off) return 0;
	return IsMako(mode) ? C::kFrameGenMakoMiB : C::kFrameGenFsr3MiB; // (the dynamic cadence keeps the same history and guides)
}

std::string CostText(RowKey k, const char* value, const std::string& title_id, int output_h, int mib, bool hlx_vulkan) {
	const std::string title = C::CanonicalTitle(title_id.c_str()), backend = hlx_vulkan ? "vulkan" : "d3d12";
	double            ms    = -1;
	for (const auto& c: C::kCosts) {
		if (title != c.title || std::strcmp(c.row, RowName(k)) != 0 || std::strcmp(c.option, value) != 0) continue;
		if (c.mib >= 0) mib = c.mib;
		if (CostOutputHeight(c.what) != output_h) continue; // (the time grows with the output: another size's is not this one's)
		if (*c.backend != '\0' && backend != c.backend) continue;
		ms = c.ms;
		break;
	}
	const int mb = mib > 0 ? (mib + 5) / 10 * 10 : 0;
	char      line[96];
	if (ms >= 0 && mb > 0) {
		std::snprintf(line, sizeof(line), "Costs about %.1f ms a frame and %d MB of memory.", ms, mb);
	} else if (ms >= 0) {
		std::snprintf(line, sizeof(line), "Costs about %.1f ms a frame.", ms);
	} else if (mb > 0) {
		std::snprintf(line, sizeof(line), "Uses about %d MB of memory.", mb);
	} else {
		return "";
	}
	return line;
}

} // namespace Picture::Control
