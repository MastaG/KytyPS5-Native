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
using Facts::LastPassInputs;

uint64_t Pointer(uint32_t lo, uint32_t hi) {
	return (static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32u)) & 0xffffffffffffull;
}
template <size_t N>
bool ReadWords(uint64_t at, std::array<uint32_t, N>& to, uint32_t bytes) {
	return at >= 0x10000 && Gpu::TryRead(at, to.data(), bytes) == bytes;
}
bool ReadInputs(const uint32_t* ud, uint32_t have, const LastPassInputs& layout, DrawInputs* in) {
	if ((have >> layout.user_data & 3u) != 3u) return false;
	const uint64_t table = Pointer(ud[layout.user_data], ud[layout.user_data + 1u]);
	if (!ReadWords(table, in->table, layout.bytes)) return false;
	const uint32_t at        = layout.constants / 4u;
	const uint64_t constants = Pointer(in->table[at], in->table[at + 1u]);
	if (!ReadWords(constants, in->constants, layout.constants_bytes)) return false;
	in->scene_at = (layout.scene_in_constants ? constants : table) + layout.scene;
	std::copy_n((layout.scene_in_constants ? in->constants.data() : in->table.data()) + layout.scene / 4u, 8, in->scene.fields);
	return true;
}

// Where the copies go: into the small region what fits there, a table and behind it the constants.
struct Copies {
	Gpu::TableRef table, constants;
};
Copies CopiesOf(const LastPassInputs& layout, uint32_t slot) {
	constexpr uint32_t kTable = 32, kConstants = 96;
	static_assert(kTable + kConstants == Gpu::Get(Gpu::SetId::Composite).stride);
	static_assert(LastPassInputs::kMostTable + LastPassInputs::kMostConstants == Gpu::Get(Gpu::SetId::CompositeWide).stride);
	const bool     small = layout.bytes <= kTable && layout.constants_bytes <= kConstants;
	const auto     set   = small ? Gpu::SetId::Composite : Gpu::SetId::CompositeWide;
	return {{set, slot}, {set, slot, small ? kTable : LastPassInputs::kMostTable}};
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
	if (!profile.last_pass) return std::nullopt;
	const bool read = ReadInputs(ud, have, profile.last_pass->inputs, &in);
	if (profile.LastPassHasTable()) {
		std::lock_guard lock(mutex_);
		if (read) {
			last_      = in;
			last_time_ = now;
		} else {
			if (!needed || !last_ || now - last_time_ > kReuseSeconds) return Unread(needed);
			in        = *last_;
			in.reused = true;
		}
	} else if (!read) {
		return Unread(needed);
	}

	const Size scene  = Gpu::SizeOf(in.scene);
	const auto format = static_cast<uint32_t>(in.scene.Format());
	const auto f      = [](uint32_t v) { return static_cast<float>(v); };
	if (!Gpu::Plain2D(in.scene)) return Refuse("scene is no plain 2D image", f(format), f(expected.format), scene);
	if (format != expected.format) return Refuse("scene format", f(format), f(expected.format), scene);
	if (scene != expected.render) return Refuse("scene size", f(expected.render.w), f(expected.render.h), scene);
	const float w = std::bit_cast<float>(in.constants[0]), h = std::bit_cast<float>(in.constants[1]);
	if (std::fabs(w - f(scene.w)) > 0.1f || std::fabs(h - f(scene.h)) > 0.1f) return Refuse("source dimensions", w, h, scene);
	return in;
}

uint64_t WriteDrawInputs(const Gpu::ControlPage& page, uint32_t slot, const DrawInputs& in, const TitleProfile& profile, const Gpu::Texture& picture,
                         Size size) {
	const auto&    layout    = profile.last_pass->inputs;
	const auto     at        = CopiesOf(layout, slot);
	auto* const    table     = page.Table(at.table);
	auto* const    constants = page.Table(at.constants);
	const uint32_t pointer   = layout.constants / 4u;
	std::copy_n(in.table.begin(), layout.bytes / 4u, table);
	table[pointer]      = static_cast<uint32_t>(page.TableVa(at.constants));
	table[pointer + 1u] = static_cast<uint32_t>(page.TableVa(at.constants) >> 32u);
	std::copy_n(in.constants.begin(), layout.constants_bytes / 4u, constants);
	const float w = static_cast<float>(size.w), h = static_cast<float>(size.h), dimensions[] = {w, h, 1.0f / w, 1.0f / h};
	for (unsigned i = 0; i < (layout.inverse_size ? 4u : 2u); i++) constants[i] = std::bit_cast<uint32_t>(dimensions[i]);
	std::copy_n(picture.fields, 8, (layout.scene_in_constants ? constants : table) + layout.scene / 4u);
	return page.TableVa(at.table);
}

} // namespace Picture::Adapters::Composite
#endif
