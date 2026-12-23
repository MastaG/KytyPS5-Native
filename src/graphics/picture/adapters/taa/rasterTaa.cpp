#include "graphics/picture/adapters/taa/rasterTaa.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace Picture::Adapters::Taa {

std::optional<Gpu::Texture> WrittenHistory(const uint32_t* ud, uint32_t have, const Facts::DrawHistory& known, uint64_t written, Size size) {
	const uint32_t registers = 0xffu << known.first_register;
	if (written == 0 || (have & registers) != registers) return std::nullopt;
	Gpu::Texture view {};
	std::memcpy(view.fields, ud + known.first_register, sizeof(view.fields));
	if (!Gpu::Plain2D(view) || Gpu::FormatOf(view) != known.format || view.MetaCompress() || view.WriteCompress() || Gpu::SizeOf(view) != size) {
		return std::nullopt;
	}
	view.fields[0] = static_cast<uint32_t>(written >> 8u);
	view.fields[1] = (view.fields[1] & ~0xffu) | static_cast<uint32_t>((written >> 40u) & 0xffu);
	return view;
}

void RasterTaa::Drawn(const uint32_t* ud, uint32_t have, uint64_t output) {
	Draw draw {.have = have, .output = output};
	std::copy_n(ud, draw.ud.size(), draw.ud.begin());
	std::lock_guard lock(mutex_);
	draw_ = draw;
}

std::optional<RasterTaa::Draw> RasterTaa::AtReader(uint64_t reader, const Gpu::Texture& result) {
	std::lock_guard lock(mutex_);
	reader_          = reader;
	const auto draw  = std::exchange(draw_, std::nullopt);
	if (!Gpu::Plain2D(result)) return std::nullopt;
	if (results_.size() >= kMostResults) results_.clear();
	results_[result.Base40()] = result;
	return draw && draw->output == result.Base40() ? draw : std::nullopt;
}

std::optional<RasterTaa::Replaceable> RasterTaa::CanReplace(uint64_t output, Size size, const Gpu::Texture& history) {
	std::lock_guard lock(mutex_);
	const auto      it = results_.find(output);
	if (it == results_.end() || it->second.Width5() + 1u != size.w || it->second.Height5() + 1u != size.h || !draw_ || draw_->output != output) {
		return std::nullopt;
	}
	draw_->history = history;
	return Replaceable {it->second, reader_};
}

} // namespace Picture::Adapters::Taa
