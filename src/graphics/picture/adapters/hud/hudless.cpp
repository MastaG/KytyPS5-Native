#include "graphics/picture/adapters/hud/hudless.h"

#if defined(__linux__)
#include <cstring>

#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Hud {
namespace {
using Gpu::FormatOf;
using Gpu::kR32ui;
using Gpu::kRgba16f;
using Gpu::ProgramId;
using Gpu::SetId;
using Gpu::SizeOf;


void NoteComposite(const TitleProfile& title, uint64_t shader, uint64_t hash, Pass pass) {
	const auto address = static_cast<unsigned long long>(shader), code = static_cast<unsigned long long>(hash);
	if (WaysFor(title, {}).scene) { // (such a title has only one)
		LogJson("{\"event\":\"hudless_composite\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\"}", address, code);
		return;
	}
	LogJson("{\"event\":\"hudless_composite\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\",\"main\":%u,\"hdr\":%u}", address, code,
	        hash == title.framegen.without_hud->composite ? 1u : 0u, pass == Pass::HdrComposite ? 1u : 0u);
}
} // namespace

Hudless::Hudless(const Gpu::ControlPage& page, FrameGen::RoleImages& images): page_(page), images_(images), composites_(CompositeOf, NoteComposite) {}

bool Hudless::IsComposite(const TitleProfile& title, uint64_t shader, bool hdr) {
	const Pass pass = composites_.Of(title, shader);
	return pass == Pass::Composite || (pass == Pass::HdrComposite && hdr);
}

bool Hudless::ComesBeforeHud(const TitleProfile& title, uint64_t shader) {
	return composites_.Of(title, shader) == Pass::Composite || title.framegen.without_hud->hdr_hud_passes.empty();
}

bool Hudless::CopyScene(const TitleProfile& title, uint64_t shader, const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	if (composites_.Of(title, shader) != Pass::Composite) return false;
	const uint64_t frame = images_.sets.Newest();
	if (!Wants(frame)) return false;
	Gpu::Texture scene {};
	uint64_t     at = 0;
	if (!Gpu::ResolvePath(ud, have, title.framegen.without_hud->scene, &at) || Gpu::TryRead(at, scene.fields, sizeof(scene.fields)) != sizeof(scene.fields) ||
	    !Gpu::Plain2D(scene) || FormatOf(scene) != kRgba16f) {
		if (scene_refused_()) LogJson("{\"event\":\"hudless_skipped\",\"why\":\"scene T# not as the profile says\",\"format\":%u}", FormatOf(scene));
		return false;
	}
	return Copy(scene, frame, {.mirrored = title.framegen.mirrored}, out);
}

bool Hudless::EmptyHud(const TitleProfile& title, const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	const uint32_t scene_at = title.framegen.without_hud->scene.ud, hud_at = title.framegen.without_hud->hud_register;
	Gpu::Texture scene {}, hud {}; // the pass has both T#s in its registers
	std::memcpy(scene.fields, ud + scene_at, sizeof(scene.fields));
	std::memcpy(hud.fields, ud + hud_at, sizeof(hud.fields));
	if (inputs_()) {
		LogJson("{\"event\":\"hudless_replay_inputs\",\"have\":%u,\"scene_format\":%u,\"ui_format\":%u}", have, FormatOf(scene), FormatOf(hud));
	}
	if (const uint32_t both = 0xffu << scene_at | 0xffu << hud_at; (have & both) != both) return false;
	const uint64_t frame = images_.sets.Newest();
	if (!Wants(frame)) {
		if (waits_()) {
			LogJson("{\"event\":\"hudless_replay_wait\",\"boundary\":%llu,\"last\":%llu}", static_cast<unsigned long long>(frame),
			        static_cast<unsigned long long>(images_.pictures.Last()));
		}
		return false;
	}
	// (While there is no HUD the game binds a black image of 1 x 1. That is as good: the whole T# is replaced.)
	const Size room = images_.Layout().without_hud, size = SizeOf(scene);
	if (!Gpu::Plain2D(scene) || hud.IsNull() || FormatOf(hud) != kRgba16f || size.w > room.w || size.h > room.h) {
		if (replay_refused_()) {
			LogJson("{\"event\":\"hudless_replay_texture_reject\",\"scene\":[%u,%u,%u,%u],\"ui\":[%u,%u,%u,%u],\"capacity\":[%u,%u]}",
			        static_cast<unsigned>(scene.Type()), scene.Depth(), size.w, size.h, static_cast<unsigned>(hud.Type()), hud.Depth(), SizeOf(hud).w,
			        SizeOf(hud).h, room.w, room.h);
		}
		return false;
	}
	Gpu::SetPixelUserData(out, hud_at, Gpu::LinearTexture(page_.TableVa(SetId::TransparentUi, 0), 32, 32, kRgba16f).fields);
	return true;
}

bool Hudless::CopyReplay(uint64_t display, Size size, uint32_t tile, Gpu::Words& out) {
	constexpr uint32_t kDisplayTile = 27; // what the display of these titles has; the caller has checked the rest of the target
	const Size         room         = images_.Layout().without_hud;
	if (display == 0 || size != room || tile != kDisplayTile) {
		if (replay_copy_refused_()) {
			LogJson("{\"event\":\"hudless_replay_copy_reject\",\"size\":[%u,%u],\"tile\":%u,\"capacity\":[%u,%u]}", size.w, size.h, tile, room.w, room.h);
		}
		return false;
	}
	const DisplayTarget target {
	    .base = display, .width = size.w, .height = size.h, .tile = tile, .format = kChannelLayout2101010, .order = kChannelOrderAlternate};
	return Copy(TextureOf(target), images_.sets.Newest(), {.encoded = true}, out);
}

bool Hudless::CopyDisplay(const TitleProfile& title, const DisplayTarget& target, Gpu::Words& out) {
	const Size room = images_.Layout().without_hud;
	if (const char* why = Refuse(target, room, !title.framegen.without_hud->hdr_composites.empty()); why != nullptr) {
		if (display_refused_()) {
			LogJson("{\"event\":\"hudless_skipped\",\"why\":\"%s\",\"size\":[%u,%u],\"tile\":%u,\"format\":%u,\"order\":%u,"
			        "\"samples\":%u,\"dcc\":%u,\"view\":%u,\"capacity\":[%u,%u]}",
			        why, target.width, target.height, target.tile, target.format, target.order, target.samples, target.dcc ? 1u : 0u,
			        target.view ? 1u : 0u, room.w, room.h);
		}
		return false;
	}
	if (!Copy(TextureOf(target), images_.sets.Newest(), {.encoded = true, .eight_bit = !IsTenBit(target)}, out)) return false;
	if (display_copied_()) {
		LogJson("{\"event\":\"hudless_display\",\"target\":\"0x%llx\",\"size\":[%u,%u],\"tile\":%u,\"format\":%u,\"order\":%u}",
		        static_cast<unsigned long long>(target.base), target.width, target.height, target.tile, target.format, target.order);
	}
	return true;
}

bool Hudless::CopyUpscaled(const TitleProfile& title, const Gpu::Texture& picture, uint64_t frame, bool encoded, Gpu::Words& out) {
	return Copy(picture, frame, {.encoded = encoded, .eight_bit = title.framegen.without_hud->way == Facts::WithoutHud::Way::Display}, out);
}

bool Hudless::Copy(const Gpu::Texture& from, uint64_t frame, Look look, Gpu::Words& out) {
	const auto& layout = images_.Layout();
	const Size  size   = SizeOf(from);
	if (!Wants(frame) || size.w > layout.without_hud.w || size.h > layout.without_hud.h) return false;
	const int                place = images_.pictures.Begin();
	const auto               entry = static_cast<uint32_t>(place);
	volatile uint32_t* const table = page_.Table(SetId::Hudless, entry);
	Gpu::WriteImages(table, {&from});
	const auto to = Gpu::BufferWords(images_.Buffer().Va() + layout.PictureAt(place), {.w = size.w, .h = size.h, .bpp = 4, .pitch = size.w, .format = kR32ui});
	for (unsigned i = 0; i < to.size(); i++) table[8 + i] = to[i];
	table[12] = look.mirrored ? 1u : 0u;
	table[13] = look.encoded ? 1u : 0u;
	table[14] = look.eight_bit ? 1u : 0u;
	Gpu::Dispatch(out, page_, {.program = ProgramId::FgHudless, .table_va = page_.TableVa(SetId::Hudless, entry), .w = size.w, .h = size.h, .s4 = size.w});
	images_.pictures.End(place, frame, size);
	if (copied_()) {
		LogJson("{\"event\":\"hudless\",\"boundary\":%llu,\"slot\":%u,\"size\":[%u,%u],\"scene\":\"0x%llx\"}", static_cast<unsigned long long>(frame), entry,
		        size.w, size.h, static_cast<unsigned long long>(from.Base40()));
	}
	return true;
}

} // namespace Picture::Adapters::Hud
#endif
