#include "graphics/picture/ledger/writerSearch.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <utility>

#include "graphics/picture/gpu/image.h"

namespace Picture {

namespace {
constexpr uint32_t kTableWords = 256, kInnerWords = 64, kInnerTables = 24; // of a table in the registers; of one it points to; of those

uint64_t PointerAt(const uint32_t* w) { return (static_cast<uint64_t>(w[1]) << 32u) | w[0]; }
bool     Pointer(uint64_t va) { return va >= 0x10000u && va < 0x800000000000u && (va & 3u) == 0; }

// The two kinds of descriptor by their own words: T# (image, eight words) and V# (buffer, four).
bool     IsImage(const uint32_t* w) { return (w[3] >> 28u) >= 8u; }
uint64_t ImageBase(const uint32_t* w) { return ((static_cast<uint64_t>(w[1] & 0xffu) << 32u) | w[0]) << 8u; }
bool     IsBuffer(const uint32_t* w) { return (w[3] >> 30u) == 0 && w[2] != 0; }
uint64_t BufferBase(const uint32_t* w) { return (static_cast<uint64_t>(w[1] & 0xffffu) << 32u) | w[0]; }

Gpu::Texture TextureOf(const uint32_t* w) {
	Gpu::Texture t {};
	std::memcpy(t.fields, w, sizeof(t.fields));
	return t;
}
std::string Hex(uint64_t v) {
	char s[24];
	std::snprintf(s, sizeof(s), "0x%" PRIx64, v);
	return s;
}
std::string Text(const DescriptorPath& p) {
	std::string s = "[" + std::to_string(p.ud);
	for (uint32_t i = 0; i < p.depth; i++) s += "," + std::to_string(p.off[i]);
	return s + "]";
}
template <class T>
void KeepLast(std::vector<T>& list, T value, size_t most) {
	std::erase(list, value);
	list.push_back(std::move(value));
	if (list.size() > most) list.erase(list.begin());
}
} // namespace

const WriterSearch::Surface* WriterSearch::In(uint64_t lo, uint64_t hi) const {
	const auto it = std::find_if(m_surfaces.begin(), m_surfaces.end(), [&](const Surface& s) { return lo < s.base + s.bytes && s.base < hi; });
	return it != m_surfaces.end() ? &*it : nullptr;
}

bool WriterSearch::Flip(bool writer_seen) {
	const std::unique_lock lock(m_mutex, std::try_to_lock);
	if (!lock) return false; // (a pass is looked at, which may read a shader: this thread does not wait, and the look is a flip longer)
	if (m_left != 0) {
		if (--m_left == 0) End();
		return false;
	}
	m_unseen = writer_seen ? 0 : m_unseen + 1;
	return m_unseen >= kPatience && m_look < kLooks;
}

void WriterSearch::Begin(std::vector<Surface> surfaces) {
	std::lock_guard lock(m_mutex);
	m_surfaces = std::move(surfaces);
	m_look++;
	m_left = kFlips;
	m_reads = 0;
	m_passes = m_storing = m_raw = m_unread = m_copies = m_dropped = 0;
	m_seen.clear();
	m_found.clear();
	m_last_passes.clear();
	m_last_targets.clear();
	m_looks.store(true, std::memory_order_release);
}

void WriterSearch::End() {
	m_looks.store(false, std::memory_order_release);
	m_unseen = 0;
	for (const Found& f: m_found) {
		if (f.copy) {
			LogJson("{\"event\":\"frame_ledger_writer\",\"look\":%u,%s,\"bytes\":%" PRIu64 ",\"times\":%u}", m_look, f.what.c_str(), f.bytes, f.times);
			continue;
		}
		LogJson("{\"event\":\"frame_ledger_writer\",\"look\":%u,%s,\"at\":%s,\"stored\":%d,\"is\":\"%s\",\"base\":\"0x%" PRIx64
		        "\",\"size\":[%u,%u],\"format\":%u,\"stores\":{\"image\":%u,\"buffer\":%u,\"raw\":%u},\"times\":%u,\"table\":[%s]}",
		        m_look, f.what.c_str(), Text(f.at).c_str(), f.stored ? 1 : 0, f.image ? "image" : "buffer", f.base, f.size.w, f.size.h, f.format,
		        f.stores.images, f.stores.buffers, f.stores.raw, f.times, f.table.c_str());
	}
	std::string passes, targets;
	for (const auto& p: m_last_passes) passes += (passes.empty() ? "" : ",") + p;
	for (const auto t: m_last_targets) targets += (targets.empty() ? "\"" : ",\"") + Hex(t) + "\"";
	LogJson("{\"event\":\"frame_ledger_writers\",\"look\":%u,\"flips\":%u,\"found\":%zu,\"dropped\":%" PRIu64 ",\"passes\":%" PRIu64 ",\"storing\":%" PRIu64
	        ",\"raw\":%" PRIu64 ",\"unread\":%" PRIu64 ",\"copies\":%" PRIu64 ",\"cut_short\":%d,\"last_storing\":[%s],\"last_targets\":[%s]}",
	        m_look, kFlips, m_found.size(), m_dropped, m_passes, m_storing, m_raw, m_unread, m_copies, m_reads >= kReads ? 1 : 0, passes.c_str(),
	        targets.c_str());
}

void WriterSearch::Note(Found&& found) {
	for (Found& f: m_found) {
		if (f.what != found.what || !(f.at == found.at) || f.image != found.image || f.copy != found.copy) continue;
		f.times++;
		return;
	}
	if (m_found.size() == kFound) {
		m_dropped++;
		return;
	}
	found.times = 1;
	m_found.push_back(std::move(found));
}

void WriterSearch::Copy(bool graphics, uint64_t lo, uint64_t hi) {
	std::lock_guard lock(m_mutex);
	if (m_left == 0) return;
	m_copies++;
	const Surface* const s = In(lo, hi);
	if (s == nullptr) return;
	Found f;
	f.what  = std::string("\"pass\":\"copy\",\"ring\":\"") + (graphics ? "graphics" : "compute") + "\"";
	f.copy  = true;
	f.bytes = hi - lo;
	Note(std::move(f));
}

// Up to kTableWords words, fewer where the memory ends.
size_t WriterSearch::Read(uint64_t va, uint32_t* to) {
	for (uint32_t words = kTableWords; words >= 16; words /= 4) {
		if (m_reads >= kReads) return 0;
		m_reads++;
		if (m_outside.read(va, to, words * 4u) == words * 4u) return words;
	}
	m_unread++;
	return 0;
}

void WriterSearch::Table(const Pass& pass, const ShaderStores& stores, const uint32_t* words, uint32_t count, DescriptorPath at) {
	for (uint32_t i = 0; i + 4 <= count; i += at.depth == 0 ? 1 : 4) { // (registers: at any of them)
		const uint32_t* const w     = words + i;
		const bool            image = i + 8 <= count && IsImage(w) && In(ImageBase(w), ImageBase(w) + 1) != nullptr;
		if (!image && !(IsBuffer(w) && In(BufferBase(w), BufferBase(w) + 1) != nullptr)) continue;
		Found f;
		f.what = std::string("\"pass\":\"") + (pass.kind == Kind::Draw ? "draw" : "dispatch") + "\",\"ring\":\"" + (pass.graphics ? "graphics" : "compute") +
		         "\",\"hash\":\"" + Hex(stores.hash) + "\"";
		f.at = at;
		(at.depth == 0 ? f.at.ud : f.at.off[at.depth - 1]) = at.depth == 0 ? i : i * 4u;
		f.image  = image;
		f.stored = std::find(stores.through.begin(), stores.through.end(), f.at) != stores.through.end();
		f.base   = image ? ImageBase(w) : BufferBase(w);
		f.stores = stores;
		if (image) {
			f.size   = Gpu::SizeOf(TextureOf(w));
			f.format = Gpu::FormatOf(TextureOf(w));
		}
		for (uint32_t k = 0, n = 0; at.depth != 0 && k + 8 <= count && n < 10; k += 8) {
			const Gpu::Texture t = TextureOf(words + k);
			if (!IsImage(words + k) || !Pointer(ImageBase(words + k))) continue;
			const Size size = Gpu::SizeOf(t);
			f.table += (n++ == 0 ? "[" : ",[") + std::to_string(k * 4u) + "," + std::to_string(size.w) + "," + std::to_string(size.h) + "," +
			           std::to_string(Gpu::FormatOf(t)) + "]";
		}
		Note(std::move(f));
	}
}

void WriterSearch::Look(const Pass& pass) {
	std::lock_guard lock(m_mutex);
	if (m_left == 0) return;
	m_passes++;
	if (pass.target != 0) KeepLast(m_last_targets, pass.target, kLast);
	if (pass.shader == 0) return;
	auto it = m_shaders.find(pass.shader);
	if (it == m_shaders.end()) {
		ShaderStores stores;
		if (m_shaders.size() == kShaders || !m_outside.stores(pass.shader, &stores)) {
			m_unread++;
			return;
		}
		it = m_shaders.emplace(pass.shader, std::move(stores)).first;
	}
	const ShaderStores& stores = it->second;
	if (!stores.Any()) return;
	m_storing++;
	m_raw += stores.raw != 0 ? 1 : 0;
	KeepLast(m_last_passes, "\"" + Hex(stores.hash) + "\"", kLast);
	if (++m_seen[pass.shader] > kPerShader) return;

	Table(pass, stores, pass.ud, pass.count, {});
	for (uint32_t i = 0; i + 2 <= pass.count; i++) {
		const uint64_t outer = PointerAt(pass.ud + i);
		uint32_t       words[kTableWords];
		if (!Pointer(outer)) continue;
		const auto count = static_cast<uint32_t>(Read(outer, words));
		Table(pass, stores, words, count, {.ud = i, .depth = 1});
		for (uint32_t k = 0, inner = 0; k + 2 <= count && inner < kInnerTables; k += 2) {
			uint32_t more[kInnerWords];
			if (words[k + 1] == 0 || !Pointer(PointerAt(words + k)) || m_reads >= kReads) continue;
			inner++;
			m_reads++; // (most of these are no pointers: a failed read says nothing)
			if (m_outside.read(PointerAt(words + k), more, sizeof(more)) != sizeof(more)) continue;
			Table(pass, stores, more, kInnerWords, {.ud = i, .depth = 2, .off = {k * 4u, 0}});
		}
	}
}

} // namespace Picture
