#include "graphics/picture/run/hudPicture.h"

#include <cstdint>

#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/emit.h"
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
	if (!images || !of.Wanted()) return;
	ways = Hud::WaysFor(of.title_.Profile(), {.upscaler_draws = of.choices_.UpscalesAtLastPass(),
	                                          .hdr            = of.title_.LastPassIsHdr(),
	                                          .display_copies = of.title_.Switches().framegen.hudless_display});
}

bool HudPicture::Wanted() const {
	return guides_.Stage().Runs() && guides_.Images().HasPictures();
}
bool HudPicture::IsPass(uint64_t shader) {
	return Wanted() && copies_.IsComposite(title_.Profile(), shader, title_.LastPassIsHdr());
}

void HudPicture::CopyUpscaled(const Gpu::Texture& picture, uint64_t frame, bool encoded, Gpu::Words& out) {
	if (const Now now(*this); now.ways.upscaled) copies_.CopyUpscaled(title_.Profile(), picture, frame, encoded, out);
}
bool HudPicture::CopyScene(uint64_t shader, const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	const Now now(*this);
	return now.ways.scene && copies_.CopyScene(title_.Profile(), shader, ud, have, out);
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
	return (now.ways.replay || now.ways.display || now.ways.hdr) && copies_.CopyDisplay(title_.Profile(), target, out);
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
