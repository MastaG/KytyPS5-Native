#include "graphics/picture/adapters/composite/lastPassDraw.h"

#if defined(__linux__)
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Composite {
namespace {
constexpr uint32_t kRootWords   = 24; // of the constants that a root points to; the scene's descriptor is at word 16
constexpr uint32_t kSceneInRoot = 16;

uint64_t Pointer(uint32_t lo, uint32_t hi) {
	return (static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32u)) & 0xffffffffffffull;
}
uint64_t Root(const uint32_t* ud, const TitleProfile& profile) {
	const uint32_t at = LastPassUserData(profile);
	return Pointer(ud[at], ud[at + 1u]);
}
template <size_t N>
bool ReadWords(uint64_t at, std::array<uint32_t, N>& to, uint32_t bytes) {
	return Gpu::TryRead(at, to.data(), bytes) == bytes;
}
bool ReadScene(const uint32_t* ud, uint32_t have, const TitleProfile& profile, DrawInputs* in) {
	return profile.last_pass && Gpu::ResolvePath(ud, have, profile.last_pass->scene, &in->scene_at) && Gpu::TryRead(in->scene_at, in->scene.fields, 32) == 32;
}
bool ReadRoot(const uint32_t* ud, const TitleProfile& profile, DrawInputs* in) {
	std::array<uint32_t, 4> pointers {};
	if (!ReadWords(Root(ud, profile), pointers, sizeof(pointers))) return false;
	in->ui = static_cast<uint64_t>(pointers[2]) | (static_cast<uint64_t>(pointers[3]) << 32u);
	return ReadWords(Pointer(pointers[0], pointers[1]), in->constants, kRootWords * 4u);
}
} // namespace

LastPass LastPassShaders::Of(uint64_t shader, const TitleProfile& profile) {
	LogLater   say;
	const auto pass = passes_.Of(shader, [&](uint64_t, uint64_t hash) {
		if (passes_.Cleared() && !std::exchange(told_, true)) say("{\"event\":\"composite_shader_cache_cleared\",\"entries\":%zu,\"cap\":%zu}", kMaxShaders, kMaxShaders);
		if (hash == 0 || !profile.last_pass) return LastPass::None;
		const auto& pass = *profile.last_pass;
		return hash == pass.sdr.shader ? LastPass::Sdr : pass.hdr && hash == pass.hdr->shader ? LastPass::Hdr : LastPass::None;
	});
	return pass.value_or(LastPass::None);
}

bool LastPassReader::ReadTable(const uint32_t* ud, uint32_t have, const TitleProfile& profile, DrawInputs* in) const {
	// (the scene's descriptor is in the table: one read serves both)
	const auto&    layout = *profile.last_pass->table;
	const uint64_t root   = Root(ud, profile);
	Gpu::Prefetch  table;
	if (!table.Add(root, layout.bytes) || !ReadScene(ud, have, profile, in) || !ReadWords(root, in->table, layout.bytes)) return false;
	const uint32_t at        = layout.constants / 4u;
	const uint64_t constants = Pointer(in->table[at], in->table[at + 1u]);
	return constants >= 0x10000 && ReadWords(constants, in->constants, layout.constants_bytes);
}

std::nullopt_t LastPassReader::Refuse(const char* why, float a, float b, Size scene) {
	if (tell_()) LogJson("{\"event\":\"composite_rejected\",\"why\":\"%s\",\"value\":[%.6g,%.6g],\"scene\":[%u,%u]}", why, a, b, scene.w, scene.h);
	return std::nullopt;
}

std::nullopt_t LastPassReader::Unread(bool needed) {
	if (needed && tell_unread_()) LogJson("{\"event\":\"composite_rejected\",\"why\":\"what the draw reads could not be read\"}");
	return std::nullopt;
}

std::optional<DrawInputs> LastPassReader::Read(const uint32_t* ud, uint32_t have, const TitleProfile& profile, const DrawExpected& expected, bool needed,
                                               double now) {
	DrawInputs in;
	if (profile.LastPassHasTable()) {
		const bool      read = ReadTable(ud, have, profile, &in);
		std::lock_guard lock(mutex_);
		if (read) {
			last_      = in;
			last_time_ = now;
		} else {
			if (!needed || !last_ || now - last_time_ > kReuseSeconds) return Unread(needed);
			in        = *last_;
			in.reused = true;
		}
	} else if (!ReadScene(ud, have, profile, &in)) {
		return Unread(needed);
	}

	const Size scene  = Gpu::SizeOf(in.scene);
	const auto format = static_cast<uint32_t>(in.scene.Format());
	const auto f      = [](uint32_t v) { return static_cast<float>(v); };
	if (!Gpu::Plain2D(in.scene)) return Refuse("scene is no plain 2D image", f(format), f(expected.format), scene);
	if (format != expected.format) return Refuse("scene format", f(format), f(expected.format), scene);
	if (scene != expected.render) return Refuse("scene size", f(expected.render.w), f(expected.render.h), scene);
	if (profile.LastPassHasTable()) { // the descriptor that the table is changed at must be the one the draw samples
		const uint32_t* in_table = in.table.data() + profile.last_pass->table->scene / 4u;
		if (std::memcmp(in_table, in.scene.fields, 32) != 0) return Refuse("scene T# moved", 0, 0, scene);
	} else if (!ReadRoot(ud, profile, &in)) {
		return Unread(needed);
	}
	const float w = std::bit_cast<float>(in.constants[0]), h = std::bit_cast<float>(in.constants[1]);
	if (std::fabs(w - f(scene.w)) > 0.1f || std::fabs(h - f(scene.h)) > 0.1f) return Refuse("source dimensions", w, h, scene);
	return in;
}

uint64_t WriteDrawInputs(const Gpu::ControlPage& page, uint32_t slot, const DrawInputs& in, const TitleProfile& profile, const Gpu::Texture& picture,
                         Size size) {
	const float w = static_cast<float>(size.w), h = static_cast<float>(size.h);
	if (profile.LastPassHasTable()) {
		const auto&         layout = *profile.last_pass->table;
		const Gpu::TableRef at {Gpu::SetId::CompositeWide, slot}, constants_at {Gpu::SetId::CompositeWide, slot, 64};
		auto* const         table     = page.Table(at);
		auto* const         constants = page.Table(constants_at);
		const uint32_t      pointer   = layout.constants / 4u;
		std::copy_n(in.constants.begin(), layout.constants_bytes / 4u, constants);
		constants[0] = std::bit_cast<uint32_t>(w);
		constants[1] = std::bit_cast<uint32_t>(h);
		std::copy_n(in.table.begin(), layout.bytes / 4u, table);
		std::copy_n(picture.fields, 8, table + layout.scene / 4u);
		table[pointer]      = static_cast<uint32_t>(page.TableVa(constants_at));
		table[pointer + 1u] = static_cast<uint32_t>(page.TableVa(constants_at) >> 32u);
		return page.TableVa(at);
	}
	const Gpu::TableRef at {Gpu::SetId::Composite, slot}, constants_at {Gpu::SetId::Composite, slot, 32};
	auto* const         root      = page.Table(at);
	auto* const         constants = page.Table(constants_at);
	root[0]                       = static_cast<uint32_t>(page.TableVa(constants_at));
	root[1]                       = static_cast<uint32_t>(page.TableVa(constants_at) >> 32u);
	root[2]                       = static_cast<uint32_t>(in.ui);
	root[3]                       = static_cast<uint32_t>(in.ui >> 32u);
	std::copy_n(in.constants.begin(), kRootWords, constants);
	const float dimensions[] = {w, h, 1.0f / w, 1.0f / h};
	for (unsigned i = 0; i < 4; ++i) constants[i] = std::bit_cast<uint32_t>(dimensions[i]);
	std::copy_n(picture.fields, 8, constants + kSceneInRoot);
	return page.TableVa(at);
}

} // namespace Picture::Adapters::Composite
#endif
