#include "graphics/picture/control/statusLine.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Picture::Control {

std::string StatusLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp) {
	std::string line = "Renders ";
	const bool  drs  = caps.backend == Backend::Table || caps.backend == Backend::Step || caps.backend == Backend::Bounds;
	const int   h    = s.render_h > 0 ? s.render_h : caps.ps5_h;
	if (h > 0) {
		line += (drs ? "up to " : "") + std::to_string(h) + "p";
		if (caps.ps5_h > 0 && h == caps.ps5_h) {
			line += " (PS5)";
		} else if (caps.ps5_h > 0) {
			line += " (" + std::to_string(static_cast<int>(std::lround(100.0 * h / caps.ps5_h))) + " %)";
		}
	} else if (s.render.kind == RenderResolution::Kind::Scale && caps.backend != Backend::None) {
		// Scale before its base size is known (Ghost of Yotei: the mode's best size, found by a probe): the game's size
		// renders until then, and the line says which choice waits (gaps.md G42)
		line += "the game's size until Scale " + std::to_string(s.render.value) + " % is ready";
	} else {
		line += "the game's size";
	}
	const auto fallback = [&plan](const char* row) -> const Fallback* {
		const auto it = std::find_if(plan.fallbacks.begin(), plan.fallbacks.end(), [row](const Fallback& f) { return f.row == row; });
		return it != plan.fallbacks.end() ? &*it : nullptr;
	};
	const bool pssr_only = caps.pssr_path && !caps.profile;
	const bool kyty      = (caps.profile || pssr_only) && s.upscaler != Upscaler::Game;
	if (kyty && (s.source == Source::Pssr || pssr_only) && caps.pssr_path && fallback("source") == nullptr) line += " \xc2\xb7 PSSR"; // (refused: its fallback says so)
	const Fallback*   up       = fallback("upscaler");
	const std::string upscaler = up != nullptr                ? UpscalerRunning(*up)
	                             : caps.profile || pssr_only ? OptionLabel(RowKey::Upscaler, static_cast<int>(s.upscaler))
	                                                          : OptionLabel(RowKey::Upscaler, static_cast<int>(Upscaler::Game));
	const bool own = upscaler == OptionLabel(RowKey::Upscaler, static_cast<int>(Upscaler::Game));
	if (own && caps.own_stretches) {
		if (h <= 0 || h < plan.output_h) line += ", stretched to " + std::to_string(plan.output_h) + "p";
	} else {
		line += " \xe2\x86\x92 " + upscaler + " \xe2\x86\x92 " + std::to_string(plan.output_h) + "p";
	}
	line += " \xc2\xb7 FG ";
	if (const Fallback* fg = fallback("framegen"); fg != nullptr && FallbackLasting(*fg)) {
		line += fg->running == "Off" ? std::string("off") : fg->running;
	} else if (fallback("framegen_pause") != nullptr || fallback("framegen_inputs") != nullptr) {
		line += "waiting";
	} else {
		line += s.framegen == FrameGen::Off ? "off" : OptionLabel(RowKey::FrameGen, static_cast<int>(s.framegen));
	}
	if (s.fps_cap < 0) {
		line += " \xc2\xb7 cap: game";
	} else if (disp.refresh_hz > 0) {
		line += " \xc2\xb7 cap " + std::to_string(disp.refresh_hz / (s.fps_cap + 1));
	} else { // (the refresh rate not known: the catalog's words)
		line += std::string(" \xc2\xb7 cap: ") + OptionLabel(RowKey::FpsCap, 1 + std::min(s.fps_cap, 2));
	}
	return line;
}

std::string MemoryLine(const Plan& now, const Plan* staged) {
	if (now.budget_mib <= 0) return "";
	std::string parts;
	const auto  part = [&parts](const char* what, int mib) {
        if (mib > 0) parts += (parts.empty() ? "" : " \xc2\xb7 ") + std::string(what) + " +" + std::to_string(mib) + " MiB";
	};
	part("upscaler", now.upscaler_mib);
	part("FG", now.framegen_mib);
	part("PSSR", now.source_mib);
	if (parts.empty()) parts = "Kyty adds nothing";
	if (now.mib_partial) parts += " (a part not measured)";
	std::string   line   = "Memory ";
	constexpr int kCells = 16;
	const int     used   = std::clamp(static_cast<int>(std::lround(static_cast<double>(now.kyty_mib) * kCells / now.budget_mib)), 0, kCells);
	for (int i = 0; i < kCells; i++) line += i < used ? "\xe2\x96\x88" : "\xe2\x96\x91"; // full / light shade
	line += " " + parts + " \xc2\xb7 ";
	line += now.kyty_mib <= now.budget_mib ? std::to_string(now.budget_mib - now.kyty_mib) + " MiB left in this game's budget"
	                                       : std::to_string(now.kyty_mib - now.budget_mib) + " MiB over this game's budget";
	if (staged != nullptr && staged->kyty_mib != now.kyty_mib) {
		const int d = staged->kyty_mib - now.kyty_mib;
		line += " \xc2\xb7 staged " + std::string(d >= 0 ? "+" : "\xe2\x88\x92") + std::to_string(std::abs(d)) + " MiB";
	}
	return line;
}

} // namespace Picture::Control
