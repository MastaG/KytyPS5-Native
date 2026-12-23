#include "graphics/picture/framegen/fsr3/dumpFormat.h"

#include <cstdio>

namespace Picture::FrameGen::Fsr3 {

bool DumpSchedule::Due(double now) {
	if (left > 0) return true;
	while (next < times.size() && now > times[next] + 30.0) next++;
	if (next >= times.size() || now < times[next]) return false;
	next++;
	left = frames;
	return true;
}

bool DumpSchedule::Written() {
	return --left == 0;
}

uint64_t DumpLayout::FileBytes() const {
	const Part last = bytes[WithoutHud] != 0 ? WithoutHud : Motion;
	return offset[last] + bytes[last];
}

DumpLayout LayoutOfDump(Size frame, Size guides, bool without_hud) {
	const auto pixels = [](Size s) { return static_cast<uint64_t>(s.w) * s.h * 4u; };
	DumpLayout l;
	l.bytes = {pixels(frame), pixels(frame), pixels(guides), pixels(guides), without_hud ? pixels(frame) : 0u};
	for (size_t i = 0; i < l.bytes.size(); i++) {
		l.offset[i] = l.total;
		l.total += (l.bytes[i] + 255u) & ~255ull;
	}
	return l;
}

std::string DumpLine(const DumpNumbers& d, const DumpLayout& l) {
	using ull = unsigned long long;
	char json[1024];
	std::snprintf(json, sizeof(json),
	              "{\"n\":%d,\"t\":%.3f,\"w\":%u,\"h\":%u,\"vk_format\":%d,\"gw\":%u,\"gh\":%u,\"seq\":%llu,\"want\":%llu,"
	              "\"frame_id\":%llu,\"jitter\":[%.6g,%.6g],\"mv_scale\":[%.6g,%.6g],\"render\":[%u,%u],\"factor\":%u,"
	              "\"frame_ms\":%.4g,\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"reset\":%d,\"off\":[%llu,%llu,%llu,%llu,%llu],"
	              "\"hudless\":%d}\n",
	              d.n, d.seconds, d.frame.w, d.frame.h, d.vk_format, d.guides.w, d.guides.h, static_cast<ull>(d.boundary),
	              static_cast<ull>(d.wanted_boundary), static_cast<ull>(d.frame_id), d.jitter[0], d.jitter[1], d.mv_scale[0], d.mv_scale[1],
	              d.render.w, d.render.h, d.factor, d.frame_ms, d.near_plane, d.far_plane, d.fov_y, d.reset ? 1 : 0,
	              static_cast<ull>(l.offset[0]), static_cast<ull>(l.offset[1]), static_cast<ull>(l.offset[2]), static_cast<ull>(l.offset[3]),
	              static_cast<ull>(l.offset[4]), l.bytes[DumpLayout::WithoutHud] != 0 ? 1 : 0);
	return json;
}

std::string DumpFileName(int n) {
	char name[64];
	std::snprintf(name, sizeof(name), "fg-%03d.bin", n);
	return name;
}

} // namespace Picture::FrameGen::Fsr3
