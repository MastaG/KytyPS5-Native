#include "graphics/picture/run/toneRoute.h"

#include "graphics/picture/adapters/tone/toneCurve.h"
#include "graphics/picture/control/optionRows.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/controlLayout.h"

namespace Picture::Run {
using namespace Adapters;

namespace {
constexpr double kUnusedSeconds = 3; // the pass runs once a frame

Control::Because ForThePlayer(Tone::Refused why) {
	switch (why) {
		case Tone::Refused::No: return Control::Because::None;
		case Tone::Refused::NotHdr: return Control::Because::OnlyHdr;
		case Tone::Refused::ColourBoost: return Control::Because::ColourBoost;
		case Tone::Refused::OtherForm:
		case Tone::Refused::OutOfRange: break;
	}
	return Control::Because::ToneSettings;
}
} // namespace

bool ToneRoute::Wanted() const { return title_.Profile().tone.has_value() && choices_.Now().tone_curve != Control::ToneCurve::Game; }

void ToneRoute::Prepare() { // (whatever is chosen now: the choice may come during play)
	const bool known = title_.Profile().tone.has_value();
	if (!known && title_.Switches().tone_curve != Control::ToneCurve::Game) {
		LogJson("{\"event\":\"tone_curve\",\"curve\":\"game\",\"why\":\"not known for this game\"}");
	} else if (known && !page_.Open()) {
		const QuietLock lock(mutex_);
		Tell(Control::Because::NoMemory, "no memory", nullptr);
	}
}

void ToneRoute::Tell(Control::Because why, const char* text, const Tone::Settings* settings) {
	why_ = why;
	if ((told_ == text && why != Control::Because::None) || !lines_()) return;
	told_             = text;
	const auto screen = settings != nullptr ? settings->Screen() : Tone::ScreenTone {};
	LogJson("{\"event\":\"tone_curve\",\"curve\":\"%s\",\"why\":\"%s\",\"peak\":%.1f,\"reference\":%.1f,\"surround\":%.4f}", why != Control::Because::None ? "game" : "vanilla_plus", text,
	        screen.peak, screen.reference, screen.surround);
}

std::optional<Control::Shortfall> ToneRoute::NotAsAsked() {
	const QuietLock lock(mutex_);
	if (!Wanted()) return seen_ = 0, std::nullopt;
	const double now = MonoSec();
	if (seen_ == 0) seen_ = now;
	// (Without memory nothing looks for the pass.)
	const auto why = why_ != Control::Because::NoMemory && now - seen_ > kUnusedSeconds ? Control::Because::ToneUnused : why_;
	if (why == Control::Because::None) return std::nullopt;
	const auto name = [](Control::ToneCurve c) { return Control::OptionLabel(Control::RowKey::ToneCurve, static_cast<int>(c)); };
	return Control::Shortfall {.asked = name(choices_.Now().tone_curve), .runs = {"game", name(Control::ToneCurve::Game)}, .why = {why}, .state = Control::FallbackState::Paused};
}

bool ToneRoute::Take(uint64_t shader, const uint32_t* ud, uint32_t have, ToneDispatch* out) {
	if (!Wanted() || shader == 0 || !page_.Page().Ready()) return false;
	const auto& pass = *title_.Profile().tone;
	if (!is_pass_.Of(shader, [&pass](uint64_t, uint64_t hash) { return hash == pass.shader; }).value_or(false)) return false;
	const auto      in = Tone::ReadInputs(ud, have, pass);
	const QuietLock lock(mutex_);
	seen_ = MonoSec();
	if (!in && !last_) {
		Tell(Control::Because::ToneSettings, "its settings could not be read", nullptr);
		return false;
	}
	// (Not readable just now: the last frame's go on, or this one frame would have the game's curve.)
	if (in && (!last_ || !in->SaysTheSame(*last_, pass))) {
		const auto  refused = in->settings.WhyNot();
		const auto  screen  = in->settings.Screen();
		if (refused == Tone::Refused::No && (!fitted_ || fitted_->screen != screen)) fitted_ = {screen, Tone::VanillaPlus(screen)};
		const auto  numbers = refused == Tone::Refused::No ? fitted_->numbers : std::nullopt;
		auto        why     = ForThePlayer(refused);
		const char* text    = Tone::TextOf(refused);
		if (refused == Tone::Refused::No && !numbers) why = Control::Because::ToneSettings, text = "no curve for this screen";
		last_ = in;
		made_ = 0;
		if (numbers) {
			Tone::Inputs ours = *in;
			ours.settings     = in->settings.With(*numbers);
			slot_             = (slot_ + 1) % Gpu::Get(Gpu::SetId::Tone).count;
			made_             = Tone::WriteInputs(page_.Page(), slot_, ours, pass);
		}
		Tell(why, text, &in->settings);
	}
	if (made_ == 0) return false;
	*out = {.user_data = pass.user_data, .table = made_};
	return true;
}

} // namespace Picture::Run
