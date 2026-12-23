#include "graphics/picture/ledger/writerSearch.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <utility>

#include "graphics/picture/gpu/codeCreated.h"
#include "graphics/picture/gpu/image.h"

namespace Picture {

namespace {
// The two kinds of descriptor by their own words: T# (image, eight words) and V# (buffer, four).
bool     IsImage(const uint32_t* w) { return (w[3] >> 28u) >= 8u; }
uint64_t ImageBase(const uint32_t* w) { return ((static_cast<uint64_t>(w[1] & 0xffu) << 32u) | w[0]) << 8u; }
uint64_t BufferBase(const uint32_t* w) { return (static_cast<uint64_t>(w[1] & 0xffffu) << 32u) | w[0]; }

std::string Hex(uint64_t v) {
	char s[24];
	std::snprintf(s, sizeof(s), "\"0x%" PRIx64 "\"", v);
	return s;
}
template <class T, class Say>
std::string List(const std::vector<T>& all, Say say) {
	std::string s = "[";
	for (const T& one: all) s += (s.size() > 1 ? "," : "") + say(one);
	return s + "]";
}
template <class T>
void KeepLast(std::vector<T>& list, T value, size_t most) {
	std::erase(list, value);
	list.push_back(std::move(value));
	if (list.size() > most) list.erase(list.begin());
}
} // namespace

// Whether [lo, hi) touches a display buffer, by its address or, when `backing` is asked for, by the memory behind its first byte.
std::optional<WriterSearch::Hit> WriterSearch::Reaches(uint64_t lo, uint64_t hi, bool backing) {
	for (size_t i = 0; i < m_displays.size(); i++) {
		if (const Surface& s = m_displays[i].at; lo < s.base + s.bytes && s.base < hi) return Hit {i, false};
	}
	if (!backing || m_outside.place == nullptr) return std::nullopt;
	auto it = m_places.find(lo);
	if (it == m_places.end()) {
		if (m_places.size() >= kPlaces) {
			m_skipped++;
			return std::nullopt;
		}
		it = m_places.emplace(lo, m_outside.place(lo).backing).first;
	}
	for (size_t i = 0; it->second && i < m_displays.size(); i++) {
		const Display& d = m_displays[i];
		if (d.backing && *it->second < *d.backing + d.at.bytes && *d.backing < *it->second + (hi - lo)) return Hit {i, true};
	}
	return std::nullopt;
}

bool WriterSearch::Flip(bool writer_seen) {
	LogLater               say;
	const std::unique_lock lock(m_mutex, std::try_to_lock);
	if (!lock) return false;
	if (m_left != 0) {
		if (--m_left == 0) End(say);
		return false;
	}
	m_unseen = writer_seen ? 0 : m_unseen + 1;
	return m_unseen >= kPatience && m_look < kLooks;
}

void WriterSearch::Begin(const std::vector<Surface>& surfaces) {
	std::vector<Display> displays;
	for (const Surface& s: surfaces) displays.push_back({s, m_outside.place != nullptr ? m_outside.place(s.base).backing : std::nullopt});
	const std::unique_lock lock(m_mutex, std::try_to_lock);
	if (!lock) return;
	m_displays = std::move(displays);
	m_look++;
	m_left   = kFlips;
	m_reads  = 0;
	m_unread = {};
	m_passes = m_storing = m_raw = m_unknown = m_copies = m_dropped = m_skipped = 0;
	m_seen.clear();
	m_places.clear();
	m_found.clear();
	m_stores.clear();
	m_last_unknown.clear();
	m_last_raw.clear();
	m_last_targets.clear();
	m_looks.store(true, std::memory_order_release);
}

void WriterSearch::End(LogLater& say) {
	m_looks.store(false, std::memory_order_release);
	m_unseen = 0;
	for (const Entry& e: m_found) say("{\"event\":\"frame_ledger_writer\",\"look\":%u,%s,\"times\":%u}", m_look, e.what.c_str(), e.times);
	for (const Entry& e: m_stores) say("{\"event\":\"frame_ledger_store\",\"look\":%u,%s,\"times\":%u}", m_look, e.what.c_str(), e.times);
	const auto as_is    = [](const std::string& s) { return s; };
	const auto displays = List(m_displays, [](const Display& d) {
		return "[" + Hex(d.at.base) + "," + std::to_string(d.at.bytes) + "," + (d.backing ? Hex(*d.backing) : "null") + "]";
	});
	say("{\"event\":\"frame_ledger_writers\",\"look\":%u,\"flips\":%u,\"found\":%zu,\"dropped\":%" PRIu64 ",\"passes\":%" PRIu64 ",\"storing\":%" PRIu64
	    ",\"unknown\":%" PRIu64 ",\"raw\":%" PRIu64 ",\"unread\":{\"code\":%" PRIu64 ",\"no_pointer\":%" PRIu64 ",\"unmapped\":%" PRIu64 ",\"busy\":%" PRIu64
	    "},\"skipped\":%" PRIu64 ",\"copies\":%" PRIu64 ",\"displays\":%s,\"last_unknown\":%s,\"last_raw\":%s,\"last_targets\":%s}",
	    m_look, kFlips, m_found.size(), m_dropped, m_passes, m_storing, m_unknown, m_raw, m_unread[Code], m_unread[NoPointer], m_unread[Unmapped],
	    m_unread[Busy], m_skipped, m_copies, displays.c_str(), List(m_last_unknown, as_is).c_str(), List(m_last_raw, as_is).c_str(),
	    List(m_last_targets, Hex).c_str());
}

void WriterSearch::Note(std::string what) {
	for (Entry& e: m_found) {
		if (e.what != what) continue;
		e.times++;
		return;
	}
	if (m_found.size() == kFound) {
		m_dropped++;
		return;
	}
	m_found.push_back({std::move(what), 1});
}

std::string WriterSearch::Name(const Pass& pass, uint64_t hash) const {
	return std::string("\"pass\":\"") + (pass.kind == Kind::Draw ? "draw" : "dispatch") + "\",\"ring\":\"" + (pass.graphics ? "graphics" : "compute") +
	       "\",\"hash\":" + Hex(hash);
}
std::string WriterSearch::Text(const Hit& hit) const {
	return ",\"display\":" + Hex(m_displays[hit.display].at.base) + ",\"second_mapping\":" + (hit.second ? "1" : "0");
}

void WriterSearch::Copy(bool graphics, uint64_t lo, uint64_t hi) {
	std::lock_guard lock(m_mutex);
	if (m_left == 0) return;
	m_copies++;
	const auto hit = Reaches(lo, hi, hi - lo >= kLargeCopy);
	if (!hit) return;
	Note(std::string("\"pass\":\"copy\",\"ring\":\"") + (graphics ? "graphics" : "compute") + "\",\"bytes\":" + std::to_string(hi - lo) + Text(*hit));
}

bool WriterSearch::Read(uint64_t va, void* dst, size_t n) {
	if (m_reads >= kReads) {
		m_skipped++;
		return false;
	}
	m_reads++;
	if (m_outside.read(va, dst, n) == n) return true;
	m_unread[m_outside.place != nullptr && !m_outside.place(va).mapped ? Unmapped : Busy]++;
	return false;
}

bool WriterSearch::Descriptor(const Pass& pass, const DescriptorPath& path, std::array<uint32_t, 8>* words) {
	*words = {};
	if (path.depth == 0) {
		if (path.ud + 4 > pass.count) return false;
		std::copy_n(pass.ud + path.ud, std::min(8u, pass.count - path.ud), words->begin());
		return true;
	}
	uint32_t pointer[2] {};
	if (path.ud + 2 <= pass.count) std::copy_n(pass.ud + path.ud, 2, pointer);
	for (uint32_t i = 0;; i++) {
		const uint64_t va = (static_cast<uint64_t>(pointer[1]) << 32u) | pointer[0];
		if (va < 0x10000u || va >= 0x800000000000u) {
			m_unread[NoPointer]++;
			return false;
		}
		if (i + 1 == path.depth) return Read(va + path.off[i], words->data(), 32);
		if (!Read(va + path.off[i], pointer, 8)) return false;
	}
}

void WriterSearch::Stored(const Pass& pass, const ShaderStores& stores, const DescriptorPath& path, const std::array<uint32_t, 8>& words) {
	const uint32_t* const w     = words.data();
	const bool            image = IsImage(w);
	const uint64_t        base  = image ? ImageBase(w) : BufferBase(w);
	Gpu::Texture          t {};
	std::memcpy(t.fields, w, sizeof(t.fields));
	const Size size = image ? Gpu::SizeOf(t) : Size {};
	if (base == 0) return;
	std::string what = Name(pass, stores.hash) + ",\"at\":[" + std::to_string(path.ud);
	for (uint32_t i = 0; i < path.depth; i++) what += "," + std::to_string(path.off[i]);
	what += std::string("],\"is\":\"") + (image ? "image" : "buffer") + "\",\"base\":" + Hex(base);
	if (image) what += ",\"size\":[" + std::to_string(size.w) + "," + std::to_string(size.h) + "],\"format\":" + std::to_string(Gpu::FormatOf(t));
	const auto hit = Reaches(base, base + 1, true);
	if (hit) Note(what + Text(*hit));
	if (!image || size.w < kLarge.w || size.h < kLarge.h) return;
	if (const auto at = m_places.find(base); at != m_places.end() && at->second) what += ",\"backing\":" + Hex(*at->second);
	Entry entry {what, 0};
	if (const auto it = std::find_if(m_stores.begin(), m_stores.end(), [&](const Entry& e) { return e.what == what; }); it != m_stores.end()) {
		entry = std::move(*it);
		m_stores.erase(it);
	}
	entry.times++;
	m_stores.push_back(std::move(entry));
	if (m_stores.size() > kStores) m_stores.erase(m_stores.begin());
}

void WriterSearch::Look(const Pass& pass) {
	std::lock_guard lock(m_mutex);
	if (m_left == 0) return;
	m_passes++;
	for (uint32_t i = 0; pass.targets != nullptr && i < 8; i++) {
		if (pass.targets[i] == 0) continue;
		KeepLast(m_last_targets, pass.targets[i], kLast);
		if (const auto hit = Reaches(pass.targets[i], pass.targets[i] + 1, true)) {
			Note(std::string("\"pass\":\"draw\",\"ring\":\"") + (pass.graphics ? "graphics" : "compute") + "\",\"is\":\"target\",\"base\":" + Hex(pass.targets[i]) + Text(*hit));
		}
	}
	if (pass.shader == 0) return;
	Gpu::ForgetReplaced(m_shaders, &m_created);
	auto it = m_shaders.find(pass.shader);
	if (it == m_shaders.end()) {
		ShaderStores stores;
		if (m_shaders.size() == kShaders || !m_outside.stores(pass.shader, &stores)) {
			m_unread[Code]++;
			return;
		}
		it = m_shaders.emplace(pass.shader, std::move(stores)).first;
	}
	const ShaderStores& stores = it->second;
	if (!stores.Any()) return;
	m_storing++;
	if (stores.raw != 0) m_raw++, KeepLast(m_last_raw, Hex(stores.hash), kLast);
	if (stores.unknown != 0) m_unknown++, KeepLast(m_last_unknown, Hex(stores.hash), kLast);
	if (++m_seen[pass.shader] > kPerShader) {
		m_skipped++;
		return;
	}
	for (const DescriptorPath& path: stores.through) {
		std::array<uint32_t, 8> words {};
		if (Descriptor(pass, path, &words)) Stored(pass, stores, path, words);
	}
}

} // namespace Picture
