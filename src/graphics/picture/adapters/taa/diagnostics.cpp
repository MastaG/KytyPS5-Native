#include "graphics/picture/adapters/taa/diagnostics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <thread>
#include <vector>

#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Taa {
namespace {
// Where the engines seen so far keep them: the table of a pass's images in user data 12, in it the pass's own constants, and the view's.
constexpr uint32_t kTable = 12, kPassConstants = 224, kViewConstants = 240;

unsigned long long Llu(uint64_t v) {
	return static_cast<unsigned long long>(v);
}
bool FirstAndSome(uint32_t n) { // the first three, then every 2000th up to 20000
	return n < 3 || (n % 2000 == 0 && n <= 20000);
}
std::string Image(const Gpu::Texture& t) {
	char b[128];
	std::snprintf(b, sizeof(b), "\"format\":%u,\"w\":%u,\"h\":%u", static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u);
	return b;
}

// The image in the user data itself (slot -1), and those of the table.
std::string ImagesOf(const UserData& ud) {
	std::string list;
	const auto  add = [&](const Gpu::Path& path, int slot) {
        Gpu::Texture t;
        if (!ud.Read(path, t.fields, sizeof(t.fields))) return;
        char one[200];
        std::snprintf(one, sizeof(one), "%s{\"slot\":%d,%s,\"type\":%u,\"base\":\"0x%llx\"}", list.empty() ? "" : ",", slot, Image(t).c_str(),
		               static_cast<unsigned>(t.Type()), Llu(t.Base40()));
        list += one;
	};
	add({.ud = 0, .offs = {}, .inline_ud = true}, -1);
	for (uint32_t at = 0; at <= 352; at += 32) add({.ud = kTable, .offs = {at}}, static_cast<int>(at));
	return list;
}

// Device depth lies in 0 to 1, view depth does not. Two bytes a pixel, every third of the first million.
void LogDepthValues(const CapturedFrame& s) {
	const Gpu::Texture&       t    = s.res[kDepth].t;
	const uint32_t            most = std::min<uint32_t>(1u << 20u, (t.Width5() + 1u) * (t.Height5() + 1u));
	const float               below[] = {0.0f, 0.01f, 0.1f, 0.5f, std::nextafter(1.0f, 2.0f), 10.0f, 1000.0f}; // (1 itself is device depth)
	std::array<uint32_t, 8>   histogram {};
	std::vector<uint16_t>     part(0x6000); // (a multiple of three, below what one read takes)
	uint32_t                  not_finite = 0;
	float                     least = 1e30f, greatest = -1e30f;
	const Gpu::SingleAttempt  once;
	for (uint32_t from = 0; from < most; from += static_cast<uint32_t>(part.size())) {
		const uint32_t n = std::min(static_cast<uint32_t>(part.size()), most - from);
		if (Gpu::TryRead(t.Base40() + from * 2ull, part.data(), n * 2u) != n * 2u) continue;
		for (uint32_t i = 0; i < n; i += 3) {
			const float v = HalfToFloat(part[i]);
			if (!std::isfinite(v)) {
				not_finite++;
				continue;
			}
			least    = std::min(least, v);
			greatest = std::max(greatest, v);
			histogram[static_cast<size_t>(std::upper_bound(std::begin(below), std::end(below), v) - std::begin(below))]++;
		}
	}
	const auto& h = histogram;
	LogJson("{\"event\":\"depth_values\",\"invocation\":%llu,\"min\":%g,\"max\":%g,\"nonfinite\":%u,"
	        "\"hist\":{\"<0\":%u,\"<0.01\":%u,\"<0.1\":%u,\"<0.5\":%u,\"<=1\":%u,\"<10\":%u,\"<1000\":%u,\">=1000\":%u}}",
	        Llu(s.id), static_cast<double>(least), static_cast<double>(greatest), not_finite, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
}

void LogFrame(const CapturedFrame& s, bool compute_ring, uint64_t unread) {
	const auto& color = s.res[kColor].t;
	const auto& output = s.res[kOutput].t;
	LogJson("{\"event\":\"taa_capture\",\"ring\":\"%s\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"color_capacity\":[%u,%u],\"output_capacity\":[%u,%u],\"jitter_px\":[%.4f,%.4f],\"scale\":%.5g,"
	        "\"color\":\"0x%llx\",\"depth\":\"0x%llx\",\"motion\":\"0x%llx\",\"output_va\":\"0x%llx\",\"busy\":%llu}",
	        compute_ring ? "compute" : "graphics", Llu(s.id), s.n.render.w, s.n.render.h, s.n.output.w, s.n.output.h, color.Width5() + 1u, color.Height5() + 1u,
	        output.Width5() + 1u, output.Height5() + 1u, static_cast<double>(s.n.jitter[0]), static_cast<double>(s.n.jitter[1]),
	        static_cast<double>(s.n.output_scale), Llu(color.Base40()), Llu(s.res[kDepth].t.Base40()), Llu(s.res[kMotion].t.Base40()), Llu(output.Base40()),
	        Llu(unread));
}

std::string Hex(const uint8_t* p, size_t n) {
	std::string out;
	for (size_t i = 0; i < n; i++) {
		char b[4];
		std::snprintf(b, sizeof(b), "%02x", p[i]);
		out += b;
	}
	return out;
}
// The executable's data searched for the render size, as two integers or two floats, and for two thirds, a common scale. At most 48 of each.
void ScanData(uint64_t base, uint64_t from, uint64_t to, Size render, uint64_t frame) {
	const char* const     kinds[]   = {"u32_pair", "f32_pair", "f32_two_thirds"};
	const float           pair[2]   = {static_cast<float>(render.w), static_cast<float>(render.h)}, third = 0.6666667f;
	const uint32_t        whole[2]  = {render.w, render.h};
	unsigned              hits[3]   = {};
	std::vector<uint8_t>  part(0x10000);
	LogJson("{\"event\":\"res_scan\",\"at\":%llu,\"range\":[\"0x%llx\",\"0x%llx\"],\"render\":[%u,%u]}", Llu(frame), Llu(from), Llu(to), render.w, render.h);
	for (uint64_t at = from; at < to; at += part.size()) {
		const size_t n = static_cast<size_t>(std::min<uint64_t>(part.size(), to - at));
		if (!Gpu::Read(base + at, part.data(), n)) continue;
		for (size_t o = 0; o + 8 <= n; o += 4) {
			const int kind = std::memcmp(&part[o], whole, 8) == 0 ? 0 : std::memcmp(&part[o], pair, 8) == 0 ? 1 : std::memcmp(&part[o], &third, 4) == 0 ? 2 : -1;
			if (kind < 0 || hits[kind]++ >= 48) continue;
			const size_t around = o >= 16 ? o - 16 : 0;
			LogJson("{\"event\":\"res_scan_hit\",\"at\":%llu,\"kind\":\"%s\",\"rva\":\"0x%llx\",\"context_from\":\"0x%llx\",\"bytes\":\"%s\"}", Llu(frame), kinds[kind],
			        Llu(at + o), Llu(at + around), Hex(&part[around], std::min<size_t>(48, n - around)).c_str());
		}
	}
	LogJson("{\"event\":\"res_scan_done\",\"at\":%llu,\"u32_pairs\":%u,\"f32_pairs\":%u,\"two_thirds\":%u}", Llu(frame), hits[0], hits[1], hits[2]);
}
} // namespace

void Diagnostics::OtherPass(const Pass& pass) {
	if (options_.images_of != 0 && pass.shader == options_.images_of && FirstAndSome(others_.fetch_add(1))) {
		LogJson("{\"event\":\"taa_table\",\"shader\":\"0x%llx\",\"hash\":\"0x%016llx\",\"images\":[%s]}", Llu(pass.shader), Llu(Gpu::CodeHash64(pass.shader)),
		        ImagesOf({pass.ud, pass.have}).c_str());
	}
	if (options_.find_image != 0) FindImage(pass);
}

// Each shader's first four passes, at most 4096 shaders.
void Diagnostics::FindImage(const Pass& pass) {
	{
		std::lock_guard lock(mutex_);
		if (looked_at_.size() > 4096 || ++looked_at_[pass.shader] > 4) return;
	}
	const UserData ud(pass.ud, pass.have);
	// slot: -1 - n for an image in the user data from register n on, else 1000 * the table's register + the offset in it
	const auto check = [&](const Gpu::Path& path, int slot) {
		Gpu::Texture t;
		if (!ud.Read(path, t.fields, sizeof(t.fields)) || t.Base40() != options_.find_image) return;
		{
			std::lock_guard lock(mutex_);
			if (found_.size() >= 512 || !found_.emplace(pass.shader, slot).second) return;
		}
		LogJson("{\"event\":\"image_user\",\"shader\":\"0x%llx\",\"hash\":\"0x%016llx\",\"slot\":%d,%s,\"compute_ring\":%d}", Llu(pass.shader),
		        Llu(Gpu::CodeHash64(pass.shader)), slot, Image(t).c_str(), pass.compute_ring ? 1 : 0);
	};
	for (uint32_t at = 0; at + 8 <= 16; at += 4) check({.ud = at, .offs = {}, .inline_ud = true}, -1 - static_cast<int>(at));
	for (uint32_t at = 0; at + 1 < 16; at += 2) {
		for (uint32_t offset = 0; offset <= 512; offset += 32) check({.ud = at, .offs = {offset}}, static_cast<int>(at * 1000u + offset));
	}
}

void Diagnostics::TaaRun(const Run& run) {
	if (!options_.log_images || !FirstAndSome(runs_.fetch_add(1))) return;
	LogJson("{\"event\":\"taa_table\",\"shader\":\"0x%llx\",\"images\":[%s]}", Llu(run.shader), ImagesOf(run.ud).c_str());
}

void Diagnostics::Sizes(const Run& run, Size image) {
	if (!options_.find_size) return;
	const uint32_t n = sizes_.fetch_add(1);
	if (n != 3 && (n % 2000 != 0 || n == 0 || n > 10000)) return;
	const struct {
		uint32_t slot, from, count;
	} parts[] = {{kPassConstants, 0, 96}, {kViewConstants, 2048, 32}};
	for (const auto& part: parts) {
		uint64_t at         = 0;
		float    values[96] = {};
		if (!run.ud.Find({.ud = kTable, .offs = {part.slot, part.from}}, &at) || Gpu::TryRead(at, values, part.count * 4u) != part.count * 4u) continue;
		std::string list;
		for (uint32_t i = 0; i < part.count; i++) {
			char one[32];
			std::snprintf(one, sizeof(one), "%s%.6g", i == 0 ? "" : ",", std::isfinite(values[i]) ? static_cast<double>(values[i]) : -1.0);
			list += one;
		}
		LogJson("{\"event\":\"find_size\",\"call\":%u,\"slot\":%u,\"from\":%u,\"image\":[%u,%u],\"floats\":[%s]}", n, part.slot, part.from, image.w, image.h,
		        list.c_str());
	}
}

void Diagnostics::Taken(const CapturedFrame& s, bool compute_ring, uint64_t unread, uint64_t base) {
	if ((s.id == 2000 || s.id == 3000) && s.res[kDepth].present && static_cast<uint32_t>(s.res[kDepth].t.Format()) == 13u) LogDepthValues(s);
	if (options_.log_render) LogJson("{\"event\":\"rs\",\"id\":%llu,\"t\":%.2f,\"w\":%u,\"h\":%u}", Llu(s.id), MonoSec() * 1e3, s.n.render.w, s.n.render.h);
	if (s.id <= 3 || s.id % 600 == 0) LogFrame(s, compute_ring, unread);
	if (options_.scan_to != 0 && (s.id == 600 || s.id == 3000)) {
		std::thread(ScanData, base, options_.scan_from, options_.scan_to, s.n.render, s.id).detach();
	}
}

} // namespace Picture::Adapters::Taa
