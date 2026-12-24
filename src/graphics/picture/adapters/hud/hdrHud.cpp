#include "graphics/picture/adapters/hud/hdrHud.h"

#if defined(__linux__)
#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <utility>

#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Hud {
namespace {
using Gpu::kRgba16f;
using Gpu::ProgramId;
using Gpu::SetId;
using Gpu::SizeOf;

constexpr uint64_t kAlign = 0x10000; // a 64 KiB block
constexpr uint32_t kSide  = 32; // the empty HUD: kSide x kSide pixels of 8 bytes

// Both passes read their descriptors from a table whose address is in registers 0 and 1 (Facts::HdrHudTable). Where the HUD's T# is in the table
// of its pass the profile says; the scene's T# is looked for in the last pass's, at every multiple of the size of a V#.
constexpr uint32_t kStep = 0x10;
using TableWords         = std::array<uint32_t, Facts::HdrHudTable::kMostBytes / 4>;
static_assert(sizeof(TableWords) <= Gpu::Get(SetId::HdrReplay).stride && sizeof(TableWords) <= Gpu::Get(SetId::HdrBlend).stride);
static_assert(Gpu::Get(SetId::HdrEmptyUi).stride == kSide * kSide * 8);

// The table a pass is given: its address, 0 when it cannot be read now.
uint64_t ReadTable(const uint32_t* ud, uint32_t have, uint32_t bytes, TableWords& words) {
	static const Gpu::Path kTable {.ud = 0, .offs = {0}};
	uint64_t               at = 0;
	return Gpu::ReadPath(ud, have, kTable, words.data(), bytes, &at) ? at : 0;
}
Gpu::Texture TextureAt(const TableWords& words, uint32_t at) {
	Gpu::Texture t {};
	std::memcpy(t.fields, words.data() + at / 4, sizeof(t.fields));
	return t;
}
// Gives the pass a copy of its table instead, with another T# at `at`.
void GiveTable(const Gpu::ControlPage& page, SetId set, uint32_t turn, std::span<const uint32_t> words, uint32_t at, const Gpu::Texture& image, Gpu::Words& out) {
	const uint32_t           entry = turn % Gpu::Get(set).count;
	volatile uint32_t* const table = page.Table(set, entry);
	for (size_t i = 0; i < words.size(); i++) table[i] = words[i];
	Gpu::WriteImages(table + at / 4, {&image});
	const uint64_t va = page.TableVa(set, entry);
	Gpu::SetPixelUserData(out, 0, std::array {static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32u)});
}
// For a copy that moves the bits as they are, in whatever order the game reads the channels.
Gpu::Texture InStoredOrder(Gpu::Texture t) {
	t.fields[3] = (t.fields[3] & ~0xfffu) | Gpu::kSelectXyzw;
	return t;
}
bool Same(const Gpu::Texture& a, const Gpu::Texture& b) {
	return std::memcmp(a.fields, b.fields, sizeof(a.fields)) == 0;
}
void NoteHudPass(const TitleProfile& /*title*/, uint64_t shader, uint64_t hash, Pass /*pass*/) {
	LogJson("{\"event\":\"hdr_ui_blend\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\"}", static_cast<unsigned long long>(shader),
	        static_cast<unsigned long long>(hash));
}
} // namespace

Gpu::Texture OntoCopy(const Gpu::Texture& scene, uint64_t copy) {
	Gpu::Texture   t  = scene;
	const uint64_t va = copy | (scene.Base40() & 0xff00u);
	t.fields[0]       = static_cast<uint32_t>(va >> 8u);
	t.fields[1]       = (scene.fields[1] & ~0xffu) | (static_cast<uint32_t>(va >> 40u) & 0xffu);
	return t;
}

uint64_t CopyBytes(Size size) {
	return ((static_cast<uint64_t>(size.w) + 255u) & ~255ull) * ((static_cast<uint64_t>(size.h) + 255u) & ~255ull) * 4u;
}
uint64_t BufferBytes(Size size) {
	return CopyBytes(size) + kAlign;
}

HdrHud::HdrHud(const Gpu::ControlPage& page, const FrameGen::RoleImages& images): page_(page), images_(images), hud_passes_(HudBlendOf, NoteHudPass) {}

uint64_t HdrHud::CopyVa() const {
	return (buffer_.Buffer().Va() + kAlign - 1) & ~(kAlign - 1);
}

const char* HdrHud::Refuse(const Target& target) const {
	// (CB_COLOR0_INFO.FORMAT 4 to 10: the formats of 32 bits a pixel, which CopyBytes and the copy's program are for)
	if (target.dcc || target.format < 4u || target.format > 10u) return "UI blend target not a 32-bit target without DCC";
	const Size room = images_.Layout().without_hud;
	return target.size.w > room.w || target.size.h > room.h ? "UI blend target larger than a picture without UI can be" : nullptr;
}
Gpu::Texture* HdrHud::SceneAt(uint64_t base) {
	const auto at = std::find_if(scenes_.begin(), scenes_.end(), [base](const auto& s) { return s && s->Base40() == base; });
	return at != scenes_.end() ? &**at : nullptr;
}
bool HdrHud::Learn(const Gpu::Texture& scene) {
	if (Gpu::Texture* const known = SceneAt(scene.Base40()); known == nullptr) {
		scenes_[next_scene_++ % kScenes] = scene;
	} else if (!Same(*known, scene)) {
		*known = scene;
	} else {
		return false;
	}
	return true;
}
const char* HdrHud::WaitsFor(const Target& target, const Gpu::LateBuffer::Use& copy) {
	const Gpu::Texture* const scene = SceneAt(target.base);
	if (scene == nullptr || SizeOf(*scene) != target.size) return "the last pass has not shown yet how it reads this target";
	// (one that was still being made when the run before ended can be too small for this run's)
	if (copy) return BufferBytes(target.size) <= buffer_.Buffer().Size() ? nullptr : "the copy is smaller than this target";
	const uint64_t bytes = BufferBytes(images_.Layout().without_hud);
	buffer_.MakeSoon(bytes, [bytes](bool made) {
		LogJson("{\"event\":\"hdr_ui_snapshot_buffer\",\"bytes\":%llu,\"ok\":%u}", static_cast<unsigned long long>(bytes), made ? 1u : 0u);
	});
	return CopyState() == Gpu::LateBuffer::Phase::Failed ? "there is no memory for the copy" : "the memory for the copy is being made";
}

bool HdrHud::SaveScene(const TitleProfile& title, uint64_t shader, const Target& target, Gpu::Words& out) {
	const uint64_t frame = images_.sets.Newest();
	if (target.base == 0 || frame == 0 || hud_passes_.Of(title, shader) != Pass::HudBlend) return false;
	LogLater        say;
	std::lock_guard lock(mutex_);
	if (hud_target_.frame == frame) return false;
	hud_target_ = {frame, target.base, target.size};
	if (const char* why = Refuse(target); why != nullptr) {
		if (target_refused_()) {
			say("{\"event\":\"hdr_ui_skipped\",\"why\":\"%s\",\"size\":[%u,%u],\"format\":%u,\"dcc\":%u}", why, target.size.w, target.size.h, target.format,
			    target.dcc ? 1u : 0u);
		}
		return false;
	}
	const auto copy = buffer_.Enter(); // (until the commands are written)
	if (const char* why = WaitsFor(target, copy); why != nullptr) {
		if (waits_()) say("{\"event\":\"hdr_ui_waits\",\"boundary\":%llu,\"why\":\"%s\"}", static_cast<unsigned long long>(frame), why);
		return false;
	}

	const Gpu::Texture scene = *SceneAt(target.base);
	const uint32_t     entry = saves_++ % Gpu::Get(SetId::HdrSnap).count;
	const Gpu::Texture from = InStoredOrder(scene), to = InStoredOrder(OntoCopy(scene, CopyVa()));
	Gpu::WriteImages(page_.Table(SetId::HdrSnap, entry), {&from, &to});
	Gpu::Dispatch(out, page_, {.program = ProgramId::Copy4, .table_va = page_.TableVa(SetId::HdrSnap, entry), .w = target.size.w, .h = target.size.h,
	                           .s4 = target.size.w});
	saved_ = {.frame = frame, .from = scene};
	if (saved_log_()) {
		say("{\"event\":\"hdr_ui_snapshot\",\"boundary\":%llu,\"target\":\"0x%llx\",\"size\":[%u,%u],\"format\":%u,\"snapshot\":\"0x%llx\"}",
		    static_cast<unsigned long long>(frame), static_cast<unsigned long long>(target.base), target.size.w, target.size.h, target.format,
		    static_cast<unsigned long long>(CopyVa()));
	}
	return true;
}

uint64_t HdrHud::EmptyHud(const TitleProfile& title, const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	const auto     layout = title.framegen.without_hud->hdr_table;
	const uint64_t frame = images_.sets.Newest();
	TableWords     words {};
	const uint64_t table = frame != 0 ? ReadTable(ud, have, layout.bytes, words) : 0;
	if (table == 0) return 0;
	LogLater        say;
	std::lock_guard lock(mutex_);
	const auto copy = buffer_.Enter();
	if (!copy || saved_.frame != frame) return 0;
	const Gpu::Texture hud = TextureAt(words, layout.hud);
	if (hud.IsNull()) {
		if (no_hud_()) say("{\"event\":\"hdr_ui_skipped\",\"why\":\"UI blend has no UI texture at +0x%x\"}", layout.hud);
		return 0;
	}
	if (!std::exchange(empty_written_, true)) {
		volatile uint32_t* const pixels = page_.Table(SetId::HdrEmptyUi, 0);
		for (uint32_t i = 0; i < Gpu::Get(SetId::HdrEmptyUi).stride / 4; i++) pixels[i] = 0;
	}
	// Colour 0, alpha 0: nothing is blended. The game's sampler, noise image and constants stay, and so does its dither.
	const auto empty = Gpu::LinearTexture(page_.TableVa(SetId::HdrEmptyUi, 0), kSide, kSide, kRgba16f);
	GiveTable(page_, SetId::HdrBlend, empties_++, std::span(words).first(layout.bytes / 4), layout.hud, empty, out);
	const uint64_t target = OntoCopy(saved_.from, CopyVa()).Base40();
	saved_.dithered       = true;
	if (emptied_()) {
		say("{\"event\":\"hdr_ui_blend_replay\",\"boundary\":%llu,\"table\":\"0x%llx\",\"ui_format\":%u,\"target\":\"0x%llx\"}",
		    static_cast<unsigned long long>(frame), static_cast<unsigned long long>(table), static_cast<unsigned>(hud.Format()),
		    static_cast<unsigned long long>(target));
	}
	return target;
}

bool HdrHud::ReplaceScene(const TitleProfile& title, const uint32_t* ud, uint32_t have, Gpu::Words& out) {
	const uint32_t bytes = title.framegen.without_hud->hdr_table.bytes;
	const uint64_t frame = images_.sets.Newest();
	TableWords     words {};
	const uint64_t table = frame != 0 && !images_.pictures.Has(frame) ? ReadTable(ud, have, bytes, words) : 0;
	if (table == 0) return false;
	LogLater        say;
	std::lock_guard lock(mutex_);
	if (hud_target_.frame != frame) return false;
	const auto is_scene = [this](const Gpu::Texture& t) {
		return t.Base40() == hud_target_.base && Gpu::Plain2D(t) && t.LastLevel() == 0 && SizeOf(t) == hud_target_.size;
	};
	uint32_t at = 0;
	while (at + sizeof(Gpu::Texture::fields) <= bytes && !is_scene(TextureAt(words, at))) at += kStep;
	if (at + sizeof(Gpu::Texture::fields) > bytes) {
		if (not_read_()) {
			say("{\"event\":\"hdr_ui_skipped\",\"why\":\"no plain 2D T# in the composite's table reads the UI blend's target\","
			    "\"target\":\"0x%llx\",\"table\":\"0x%llx\"}",
			    static_cast<unsigned long long>(hud_target_.base), static_cast<unsigned long long>(table));
		}
		return false;
	}
	const Gpu::Texture scene = TextureAt(words, at);
	if (Learn(scene) && learned_()) {
		say("{\"event\":\"hdr_ui_learned\",\"offset\":%u,\"base\":\"0x%llx\",\"format\":%u,\"size\":[%u,%u]}", at,
		    static_cast<unsigned long long>(scene.Base40()), static_cast<unsigned>(scene.Format()), SizeOf(scene).w, SizeOf(scene).h);
	}
	const auto copy = buffer_.Enter();
	if (!copy || saved_.frame != frame || !Same(saved_.from, scene)) return false;
	if (!saved_.dithered) {
		if (unfinished_()) say("{\"event\":\"hdr_ui_skipped\",\"why\":\"the UI blend was not drawn onto the copy\",\"boundary\":%llu}", static_cast<unsigned long long>(frame));
		return false;
	}
	GiveTable(page_, SetId::HdrReplay, replaces_++, std::span(words).first(bytes / 4), at, OntoCopy(scene, CopyVa()), out);
	if (replaced_()) {
		say("{\"event\":\"hdr_ui_replay\",\"boundary\":%llu,\"table\":\"0x%llx\",\"offset\":%u}", static_cast<unsigned long long>(frame),
		    static_cast<unsigned long long>(table), at);
	}
	return true;
}

} // namespace Picture::Adapters::Hud
#endif
