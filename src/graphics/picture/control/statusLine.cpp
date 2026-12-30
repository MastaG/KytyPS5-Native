#include "graphics/picture/control/statusLine.h"

#include "graphics/picture/control/frameRateCap.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Picture::Control {

namespace {
constexpr const char* kDot = " \xc2\xb7 ", *kArrow = " \xe2\x86\x92 ";

int RenderHeight(const TitleCaps& caps, const ImageSettings& s) { // 0: not known
	return s.render_h > 0 ? s.render_h : caps.ps5_h;
}
std::string RenderText(const TitleCaps& caps, const ImageSettings& s) {
	const int h = RenderHeight(caps, s);
	if (h > 0) {
		const bool  drs  = caps.backend == Backend::Table || caps.backend == Backend::Step || caps.backend == Backend::Bounds;
		std::string text = (drs ? "up to " : "") + std::to_string(h) + "p";
		if (caps.ps5_h <= 0) return text;
		if (h == caps.ps5_h) return text + " (PS5)";
		return text + " (" + std::to_string(static_cast<int>(std::lround(100.0 * h / caps.ps5_h))) + " %)";
	}
	// A backend that has yet to find the size a Scale is taken of (PPSA26344: by a probe) renders the game's until then.
	if (s.render.kind == RenderResolution::Kind::Scale && caps.backend != Backend::None) {
		return "the game's size until Scale " + std::to_string(s.render.value) + " % is ready";
	}
	return "the game's size";
}

const Fallback* Find(const Plan& plan, const char* row) {
	const auto it = std::find_if(plan.fallbacks.begin(), plan.fallbacks.end(), [row](const Fallback& f) { return f.row == row; });
	return it != plan.fallbacks.end() ? &*it : nullptr;
}

// " · PSSR → HLX FSR 4.1.2 Lite → 2160p", or how the game's own upscaler reaches the output.
std::string UpscalerText(const Plan& plan, const TitleCaps& caps, const ImageSettings& s) {
	const bool        pssr_only = caps.PssrOnly();
	const bool        offered   = caps.profile || pssr_only;
	const Fallback*   instead   = Find(plan, "upscaler");
	const auto        chosen    = static_cast<int>(offered ? s.upscaler : UpscalerKind::Game);
	const std::string runs      = instead != nullptr ? UpscalerRunning(*instead) : OptionLabel(RowKey::Upscaler, chosen);
	const bool        games     = (instead != nullptr ? instead->value : OptionValue(RowKey::Upscaler, chosen)) == OptionValue(RowKey::Upscaler, static_cast<int>(UpscalerKind::Game));
	const std::string output    = std::to_string(plan.output_h) + "p";

	std::string text;
	if (offered && s.upscaler != UpscalerKind::Game && (s.source == Source::Pssr || pssr_only) && caps.pssr_path && Find(plan, "source") == nullptr) {
		text += std::string(kDot) + "PSSR";
	}
	if (!games || !caps.own_stretches) return text + kArrow + (games ? "game's upscaler" : runs) + kArrow + output;
	const int h = RenderHeight(caps, s);
	return h <= 0 || h < plan.output_h ? text + ", stretched to " + output : text;
}

// "off", "paused", "idle"; "": it runs.
std::string FrameGenAway(const Plan& plan, const ImageSettings& s) {
	if (const Fallback* f = Find(plan, "framegen"); f != nullptr && FallbackLasting(*f)) return "off";
	for (const char* row: {"framegen_pause", "framegen_inputs", "framegen_room"}) {
		if (const Fallback* f = Find(plan, row); f != nullptr) return f->state == FallbackState::NotNeeded ? "idle" : "paused";
	}
	return s.framegen == FrameGenMode::Off ? "off" : "";
}
std::string FrameGenText(const Plan& plan, const ImageSettings& s) {
	const std::string away = FrameGenAway(plan, s);
	return away.empty() ? OptionLabel(RowKey::FrameGen, static_cast<int>(s.framegen)) : away;
}
// The same without the generator's name: its row has it.
std::string FrameGenBrief(const Plan& plan, const ImageSettings& s) {
	const std::string away = FrameGenAway(plan, s);
	return !away.empty() ? away : Picture::FrameGen::Of(s.framegen).dynamic ? "dynamic" : "2x";
}

std::string CapText(const ImageSettings& s, const DisplayState& disp) {
	return (s.fps_cap >= 0 && disp.refresh_hz > 0 ? "cap " : "cap: ") + CapLabel(s.fps_cap, disp);
}
} // namespace

std::string StatusLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp) {
	return "Renders " + RenderText(caps, s) + UpscalerText(plan, caps, s) + kDot + "FG " + FrameGenText(plan, s) + kDot + CapText(s, disp);
}

std::string PictureLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s) {
	std::string text = RenderText(caps, s) + UpscalerText(plan, caps, s);
	if (text[0] >= 'a' && text[0] <= 'z') text[0] = static_cast<char>(text[0] - 'a' + 'A'); // ("up to 1440p", "the game's size")
	return text;
}

std::string HeaderLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s) {
	return "Renders " + RenderText(caps, s) + UpscalerText(plan, caps, s) + kDot + "FG " + FrameGenBrief(plan, s);
}

int OutputNow(const Plan& run, const ImageSettings& s, const OutputFacts& facts) {
	if (s.upscaler == UpscalerKind::Game) return facts.screen_1080 ? 1080 : run.output_h; // (a size kept for one of Kyty's says nothing of this picture)
	if (!facts.stands_in && facts.made > 0) return facts.made;
	// Plain scaling goes to 4K, and so does an upscaler for which the size asked for is below the render size or of no use.
	if (!facts.engine_writes && s.output != 0 && (facts.stands_in || s.output < s.render_h || facts.unused)) return 2160;
	return run.output_h;
}

std::string MemoryLine(const Plan& now, const Plan* staged) {
	if (now.budget_mib <= 0) return "";
	constexpr int kCells = 10;
	const int     used   = std::clamp(static_cast<int>(std::lround(static_cast<double>(now.kyty_mib) * kCells / now.budget_mib)), 0, kCells);
	std::string   bar;
	for (int i = 0; i < kCells; i++) bar += i < used ? "\xe2\x96\x88" : "\xe2\x96\x91"; // full / light shade

	const std::string kyty = now.kyty_mib <= 0 && !now.mib_partial ? "Kyty adds nothing" : "Kyty " + std::string(now.mib_partial ? "over " : "") + std::to_string(now.kyty_mib) + " MB";
	const auto        rest = [&now](int kyty_mib) {
		const int left = now.budget_mib - kyty_mib;
		return left >= 0 ? std::to_string(left) + " MB left" : std::to_string(-left) + " MB too much";
	};
	std::string line = "Memory " + bar + " " + kyty + kDot + rest(now.kyty_mib);
	if (staged != nullptr && staged->kyty_mib != now.kyty_mib) line += kArrow + rest(staged->kyty_mib);
	return line;
}

} // namespace Picture::Control
