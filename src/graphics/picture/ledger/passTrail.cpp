#include "graphics/picture/ledger/passTrail.h"

#include <algorithm>

#include "graphics/picture/gpu/codeCreated.h"

namespace Picture {

void PassTrail::Add(const StoringPass& pass, FrameId frame) {
	if (m_passes.empty()) m_passes.resize(kPasses);
	Kept& k = m_passes[m_head++ % kPasses];
	k.pass  = pass;
	k.frame = frame;
}

// Null: it stores nothing that could be a picture, or that cannot be known now (`wait`: a later flip may).
const ShaderStores* PassTrail::StoresOfPass(uint64_t shader, uint32_t* decodes, bool* wait) {
	auto it = m_shaders.find(shader);
	if (it == m_shaders.end()) {
		if (*decodes == kDecodes) {
			*wait = true;
			return nullptr;
		}
		++*decodes;
		ShaderStores stores;
		if (!m_outside.stores(shader, &stores)) {
			Add(Unread);
			return nullptr;
		}
		if (m_shaders.size() >= kShaders) m_shaders.clear(); // (a game that loads code all the time uses ever new addresses)
		it = m_shaders.emplace(shader, std::move(stores)).first;
	}
	return it->second.images + it->second.buffers != 0 ? &it->second : nullptr;
}

bool PassTrail::Into(const StoringPass& pass, const DescriptorPath& path, uint64_t base, uint64_t bytes, uint32_t* reads) {
	std::array<uint32_t, 4> words {}; // (the address of either kind of descriptor is in its first two words, the kind in its fourth)
	const auto              read = [&](uint64_t va, void* dst, size_t n) {
		++*reads;
		Add(ReadCount);
		if (va >= 0x10000u && va < 0x800000000000u && m_outside.read(va, dst, n) == n) return true;
		Add(Unread);
		return false;
	};
	if (path.ud + (path.depth == 0 ? 4u : 2u) > pass.ud.size()) return false;
	std::copy_n(pass.ud.begin() + path.ud, path.depth == 0 ? 4 : 2, words.begin());
	for (uint32_t i = 0; i < path.depth; i++) {
		const uint64_t va = (static_cast<uint64_t>(words[1]) << 32u) | words[0];
		if (!read(va + path.off[i], words.data(), i + 1 == path.depth ? 16 : 8)) return false;
	}
	const uint64_t at = (words[3] >> 28u) >= 8u ? ((static_cast<uint64_t>(words[1] & 0xffu) << 32u) | words[0]) << 8u  // T#
	                                            : (static_cast<uint64_t>(words[1] & 0xffffu) << 32u) | words[0]; // V#
	return at >= base && at - base < bytes;
}

std::optional<FrameId> PassTrail::Writer(uint64_t base, uint64_t bytes, uint64_t since, FrameId than) {
	if (m_outside.read == nullptr || m_outside.stores == nullptr) return std::nullopt;
	Add(Asked);
	Gpu::ForgetReplaced(m_shaders, &m_created);
	uint64_t oldest = std::max(since, m_from);
	oldest          = std::max(oldest, m_head > kPasses ? m_head - kPasses : 0);
	uint32_t decodes = 0, reads = 0, looked = 0;
	for (uint64_t at = m_head; at > oldest; at--) {
		const Kept& k = m_passes[(at - 1) % kPasses];
		if (k.frame <= than) return std::nullopt; // (what was seen to write the buffer is as new as this, or newer)
		if (looked == kBack || reads >= kReads) {
			Add(Cut);
			return std::nullopt;
		}
		looked++;
		Add(Looked);
		bool                      wait   = false;
		const ShaderStores* const stores = StoresOfPass(k.pass.shader, &decodes, &wait);
		if (wait) { // (going on without it could find an older writer in place of this one)
			Add(Cut);
			return std::nullopt;
		}
		if (stores == nullptr) continue;
		if (stores->unknown != 0) Add(Unknown);
		for (const DescriptorPath& path: stores->through) {
			if (!Into(k.pass, path, base, bytes, &reads)) continue;
			Add(Found);
			return k.frame;
		}
	}
	return std::nullopt;
}

PassTrail::Counts PassTrail::Count() const {
	const auto n = [&](Counter c) { return m_counts[c].load(std::memory_order_relaxed); };
	return {n(Asked), n(Found), n(Looked), n(ReadCount), n(Unread), n(Unknown), n(Cut)};
}

} // namespace Picture
