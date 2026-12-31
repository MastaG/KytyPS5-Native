#include "graphics/picture/control/statusLine.h"

#include "graphics/picture/control/frameRateCap.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace Picture::Control {

int RenderHeight(const TitleCaps& caps, const ImageSettings& s) {
	return s.render_h > 0 || caps.size_by_packets ? s.render_h : std::max(caps.ps5_h, 0);
}

std::string UpscalerNamed(std::string name, const TitleCaps& caps) {
	return !caps.own_upscaler.empty() && name == UpscalerName(UpscalerKind::Game) ? caps.own_upscaler : std::move(name);
}

namespace {
constexpr const char* kDot = " \xc2\xb7 ", *kArrow = " \xe2\x86\x92 ";

std::string RenderText(const TitleCaps& caps, const ImageSettings& s) {
	const int h = RenderHeight(caps, s);
	if (h > 0) {
		std::string text = (caps.RendersUpTo() ? "up to " : "") + std::to_string(h) + "p";
		if (caps.ps5_h <= 0) return text;
		if (h == caps.ps5_h) return text;
		return text + " (" + std::to_string(static_cast<int>(std::lround(100.0 * h / caps.ps5_h))) + " %)";
	}
	// A backend that has yet to find the size a Scale is taken of (PPSA26344: by a probe) renders the game's until then.
	if (s.render.kind == RenderResolution::Kind::Scale && caps.backend != Backend::None) {
		return "the game's size, Scale " + std::to_string(s.render.value) + " % soon";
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
	const auto        chosen    = offered ? s.upscaler : UpscalerKind::Game;
	const std::string runs      = instead != nullptr ? UpscalerRunning(*instead) : UpscalerName(chosen); // (one that is in no row has a name too)
	const bool        games     = instead != nullptr ? instead->value == UpscalerKey(UpscalerKind::Game) : chosen == UpscalerKind::Game;
	const std::string output    = plan.output_h == 2160 ? "4K" : std::to_string(plan.output_h) + "p"; // (as the row names it)

	std::string text;
	if (offered && !games && s.upscaler != UpscalerKind::Game && (s.source == Source::Pssr || pssr_only) && caps.pssr_path && Find(plan, "source") == nullptr) {
		text += std::string(kDot) + "PSSR";
	}
	if (!games || !caps.own_stretches) {
		const bool plainly = instead != nullptr && instead->value == kPlain;
		return text + kArrow + (games ? (caps.own_upscaler.empty() ? "game's upscaler" : caps.own_upscaler) : plainly ? "plain scaling" : runs) + kArrow + output;
	}
	const int h = RenderHeight(caps, s);
	return h <= 0 || h < plan.output_h ? text + kArrow + "stretched" + kArrow + output : text;
}

// "FG off", "FG paused", "FG not needed"; "": it runs.
std::string FrameGenAway(const Plan& plan, const ImageSettings& s) {
	if (const Fallback* f = Find(plan, "framegen"); f != nullptr && FallbackLasting(*f)) return "FG off";
	for (const char* row: {"framegen_pause", "framegen_inputs", "framegen_room"}) {
		if (const Fallback* f = Find(plan, row); f != nullptr) return f->state == FallbackState::NotNeeded ? "FG not needed" : "FG paused";
	}
	return s.framegen == FrameGenMode::Off ? "FG off" : "";
}
std::string FrameGenText(const Plan& plan, const ImageSettings& s) {
	const std::string away = FrameGenAway(plan, s);
	return away.empty() ? OptionLabel(RowKey::FrameGen, static_cast<int>(s.framegen)) : away;
}
// The same without the generator's name: its row has it.
std::string FrameGenBrief(const Plan& plan, const ImageSettings& s) {
	const std::string away = FrameGenAway(plan, s);
	return !away.empty() ? away : Picture::FrameGen::Of(s.framegen).dynamic ? "FG dynamic" : "FG 2x";
}

std::string CapText(const ImageSettings& s, const DisplayState& disp) {
	const std::string label = CapLabel(s.fps_cap, disp);
	return (disp.refresh_hz > 0 && label[0] >= '0' && label[0] <= '9' ? "cap " : "cap: ") + label;
}
} // namespace

std::string StatusLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp) {
	return PictureLine(plan, caps, s) + kDot + FrameGenText(plan, s) + kDot + CapText(s, disp);
}

std::string PictureLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s) {
	std::string text = RenderText(caps, s) + UpscalerText(plan, caps, s);
	if (text[0] >= 'a' && text[0] <= 'z') text[0] = static_cast<char>(text[0] - 'a' + 'A'); // ("up to 1440p", "the game's size")
	return text;
}

std::string HeaderLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s) {
	return PictureLine(plan, caps, s) + kDot + FrameGenBrief(plan, s);
}

bool OwnStretches(const OwnMade& own, bool by_profile, int screen) {
	return own.output <= 0 ? by_profile : own.output <= own.render && own.output < screen;
}

int OutputNow(const Plan& run, const ImageSettings& s, const OutputFacts& facts) {
	if (s.upscaler == UpscalerKind::Game) { // (a size kept for one of Kyty's says nothing of this picture)
		const int screen = facts.screen_1080 ? 1080 : run.output_h;
		return facts.own.output > facts.own.render ? std::min(facts.own.output, screen) : screen; // (else it upscales nothing: OwnStretches)
	}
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

	const std::string kyty = "Kyty " + std::string(now.mib_partial ? "over " : "") + std::to_string(now.kyty_mib) + " MB";
	const auto        left = [&now](int kyty_mib) { return now.budget_mib - kyty_mib; };
	const auto        rest = [](int mib) { return std::to_string(std::abs(mib)) + (mib >= 0 ? " MB left" : " MB short"); };
	const bool        then = staged != nullptr && staged->kyty_mib != now.kyty_mib;
	const int         mib  = left(now.kyty_mib);
	std::string       line = "Memory " + bar + " " + kyty + kDot + (then && mib >= 0 ? std::to_string(mib) : rest(mib));
	if (then) line += kArrow + rest(left(staged->kyty_mib));
	return line;
}

} // namespace Picture::Control
