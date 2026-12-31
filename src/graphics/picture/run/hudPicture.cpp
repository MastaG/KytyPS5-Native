#include "graphics/picture/run/hudPicture.h"

#include <atomic>
#include <cstdint>

#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/title.h"

namespace Picture::Run {

namespace {
namespace Hud = Adapters::Hud;
} // namespace

HudPicture::HudPicture(const Title& title, const Choices& choices, Guides& guides, const OwnPage& page)
    : title_(title), choices_(choices), guides_(guides), copies_(page.Page(), guides.Images()), hdr_(page.Page(), guides.Images()) {
	guides.Stage().AlsoGivesBack(hdr_.Copy());
}

HudPicture::Now::Now(const HudPicture& of): images(of.guides_.Images().Enter()) {
	if (images && of.Wanted()) ways = of.WaysNow();
}
Hud::Ways HudPicture::WaysNow() const {
	return Hud::WaysFor(title_.Profile(), {.upscaler_draws = choices_.UpscalesAtLastPass() && shows_upscaled_.load(std::memory_order_relaxed),
	                                       .hdr            = title_.LastPassIsHdr(),
	                                       .display_copies = title_.Switches().framegen.hudless_display});
}

bool HudPicture::Made(bool added) {
	if (added) made_[title_.LastPassIsHdr() ? 1 : 0].store(true, std::memory_order_relaxed);
	return added;
}
Control::HudMiss HudPicture::Miss() {
	if (hdr_.CopyState() == Gpu::LateBuffer::Phase::Failed) return Control::HudMiss::NoMemory; // (not after a stop: that closes it)
	const bool hdr = title_.LastPassIsHdr();
	if (!Wanted() || made_[hdr ? 1 : 0].load(std::memory_order_relaxed)) return Control::HudMiss::None;
	if (!title_.Switches().framegen.hudless_display) return Control::HudMiss::None; // (a diagnostic: that it is off is no news)
	const uint32_t frames   = guides_.Images().WithoutPicture();
	const bool     hud_only = WaysNow().hdr && copies_.CompositeSeen(hdr) && !hdr_.HudPassSeen();
	if (frames < (hud_only ? kNoHudPass : kNoLastPass)) return Control::HudMiss::None;
	if (!told_unknown_[hdr ? 1 : 0].exchange(true)) LogUnknown(frames);
	return Control::HudMiss::NotKnown;
}
void HudPicture::LogUnknown(uint32_t frames) {
	const bool hdr = title_.LastPassIsHdr();
	LogJson("{\"event\":\"hudless_unknown\",\"frames\":%u,\"hdr\":%u,\"last_pass_seen\":%u,\"hud_pass_seen\":%u,\"display_pass\":\"0x%016llx\"}", frames, hdr ? 1u : 0u,
	        copies_.CompositeSeen(hdr) ? 1u : 0u, hdr_.HudPassSeen() ? 1u : 0u,
	        static_cast<unsigned long long>(Gpu::CodeHash64(display_shader_.load(std::memory_order_relaxed))));
}

bool HudPicture::Wanted() const {
	return guides_.Stage().Runs() && guides_.Images().HasPictures();
}
bool HudPicture::IsPass(uint64_t shader) {
	return Wanted() && copies_.IsComposite(title_.Profile(), shader, title_.LastPassIsHdr());
}

void HudPicture::CopyUpscaled(const Gpu::Texture& picture, uint64_t frame, bool encoded, Gpu::Words& out) {
	if (const Now now(*this); now.ways.upscaled) (void)Made(copies_.CopyUpscaled(title_.Profile(), picture, frame, encoded, out));
}
bool HudPicture::CopyScene(uint64_t shader, const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	display_shader_.store(shader, std::memory_order_relaxed);
	const Now now(*this);
	return now.ways.scene && Made(copies_.CopyScene(title_.Profile(), shader, ud, have, title_.DisplayMirrored().value_or(title_.Profile().framegen.mirrored), out));
}
bool HudPicture::EmptyHud(uint64_t shader, const Hud::DisplayTarget& target, const uint32_t* ud, uint32_t have, Gpu::Words& out, uint32_t* first_register) {
	const Now now(*this);
	if (!now.ways.replay || !IsPass(shader) || !copies_.EmptyHud(title_.Profile(), target, ud, have, out)) return false;
	*first_register = title_.Profile().framegen.without_hud->hud_register;
	return true;
}
bool HudPicture::CopiesDisplay(uint64_t shader) {
	const Now now(*this);
	return now.ways.display && IsPass(shader) && copies_.ComesBeforeHud(title_.Profile(), shader);
}
bool HudPicture::CopyDisplay(const Hud::DisplayTarget& target, Gpu::Words& out) {
	const Now now(*this);
	return (now.ways.replay || now.ways.display || now.ways.hdr) && Made(copies_.CopyDisplay(title_.Profile(), target, out));
}
bool HudPicture::SaveScene(uint64_t shader, const Hud::HdrHud::Target& target, Gpu::Words& out) {
	const Now now(*this);
	return now.ways.hdr && hdr_.SaveScene(title_.Profile(), shader, target, out);
}
uint64_t HudPicture::EmptyHdrHud(const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	return Hud::HasWay(title_.Profile()) ? hdr_.EmptyHud(title_.Profile(), ud, have, out) : 0;
}
bool HudPicture::ReplaceScene(const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	const Now now(*this);
	return now.ways.hdr && hdr_.ReplaceScene(title_.Profile(), ud, have, out);
}

} // namespace Picture::Run
