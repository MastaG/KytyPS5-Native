#include "graphics/picture/adapters/composite/effectsPass.h"

#if defined(__linux__)
#include <algorithm>

#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Composite {

bool EffectsPassShader::Is(uint64_t shader, const Facts::EffectsPass& pass) {
	if (pass.shader == 0 || shader == 0) return false;
	return is_pass_.Of(shader, [&pass](uint64_t, uint64_t hash) { return hash == pass.shader; }).value_or(false);
}

bool RawSceneFits(const CapturedFrame& taa) {
	const auto& raw = taa.res[kColor];
	const auto& made = taa.res[kOutput];
	return raw.present && made.present && taa.n.output_scale == 1.0f && raw.t.Format() == made.t.Format() && Gpu::SizeOf(raw.t) == Gpu::SizeOf(made.t);
}

std::optional<EffectsTable> ReadEffectsTable(const uint32_t* ud, uint32_t have, const Facts::EffectsPass& pass) {
	if ((have >> pass.user_data & 3u) != 3u) return std::nullopt;
	const uint64_t at = (static_cast<uint64_t>(ud[pass.user_data]) | static_cast<uint64_t>(ud[pass.user_data + 1u]) << 32u) & 0xffffffffffffull;
	EffectsTable   table;
	if (at < 0x10000 || Gpu::TryRead(at, table.words.data(), pass.bytes) != pass.bytes) return std::nullopt;
	std::copy_n(table.words.begin() + pass.scene / 4u, 8, table.scene.fields);
	return table;
}

uint64_t WriteEffectsTable(const Gpu::ControlPage& page, uint32_t slot, const EffectsTable& table, const Facts::EffectsPass& pass, const Gpu::Texture& scene) {
	static_assert(Facts::EffectsPass::kMostTable == Gpu::Get(Gpu::SetId::Effects).stride);
	const Gpu::TableRef to {Gpu::SetId::Effects, slot};
	auto* const         words = page.Table(to);
	std::copy_n(table.words.begin(), pass.bytes / 4u, words);
	std::copy_n(scene.fields, 8, words + pass.scene / 4u);
	return page.TableVa(to);
}

} // namespace Picture::Adapters::Composite
#endif
