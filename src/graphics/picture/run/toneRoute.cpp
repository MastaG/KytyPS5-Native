#include "graphics/picture/run/toneRoute.h"

#include "graphics/picture/adapters/tone/toneCurve.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/controlLayout.h"

namespace Picture::Run {
using namespace Adapters;

bool ToneRoute::Wanted() const { return title_.Switches().tone_curve != Control::ToneCurve::Game && title_.Profile().tone.has_value(); }

void ToneRoute::Prepare() {
	if (title_.Switches().tone_curve == Control::ToneCurve::Game) return;
	if (!Wanted()) {
		LogJson("{\"event\":\"tone_curve\",\"curve\":\"game\",\"why\":\"not known for this game\"}");
	} else if (!page_.Open()) {
		LogJson("{\"event\":\"tone_curve\",\"curve\":\"game\",\"why\":\"no memory\"}");
	}
}

void ToneRoute::Tell(const char* why, const Tone::Settings* settings) {
	const std::string text = why != nullptr ? why : "";
	if ((text == told_ && why != nullptr) || !lines_()) return;
	told_               = text;
	const auto screen = settings != nullptr ? settings->Screen() : Tone::ScreenTone {};
	LogJson("{\"event\":\"tone_curve\",\"curve\":\"%s\",\"why\":\"%s\",\"peak\":%.1f,\"reference\":%.1f,\"surround\":%.4f}", why != nullptr ? "game" : "vanilla_plus",
	        text.c_str(), screen.peak, screen.reference, screen.surround);
}

bool ToneRoute::Take(uint64_t shader, const uint32_t* ud, uint32_t have, ToneDispatch* out) {
	if (!Wanted() || shader == 0 || !page_.Page().Ready()) return false;
	const auto& pass = *title_.Profile().tone;
	if (!is_pass_.Of(shader, [&pass](uint64_t, uint64_t hash) { return hash == pass.shader; }).value_or(false)) return false;
	const auto      in = Tone::ReadInputs(ud, have, pass);
	const QuietLock lock(mutex_);
	if (!in && !last_) {
		Tell("its settings could not be read", nullptr);
		return false;
	}
	// (Not readable just now: the last frame's go on, or this one frame would have the game's curve.)
	if (in && (!last_ || !in->SaysTheSame(*last_, pass))) {
		const char* why     = in->settings.WhyNot();
		const auto  numbers = why == nullptr ? Tone::VanillaPlus(in->settings.Screen()) : std::nullopt;
		if (why == nullptr && !numbers) why = "no curve for this screen";
		last_ = in;
		made_ = 0;
		if (numbers) {
			Tone::Inputs ours = *in;
			ours.settings     = in->settings.With(*numbers);
			slot_             = (slot_ + 1) % Gpu::Get(Gpu::SetId::Tone).count;
			made_             = Tone::WriteInputs(page_.Page(), slot_, ours, pass);
		}
		Tell(why, &in->settings);
	}
	if (made_ == 0) return false;
	*out = {.user_data = pass.user_data, .table = made_};
	return true;
}

} // namespace Picture::Run
