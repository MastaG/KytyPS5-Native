#include "graphics/picture/framegen/xefg/programs.h"

#include "graphics/picture/framegen/xefg/sha256.h"

#include <array>
#include <cstring>
#include <set>

namespace Picture::FrameGen::Xefg {
namespace {

struct Bytes {
	std::span<const uint8_t> all;

	[[nodiscard]] bool Has(size_t at, size_t n) const { return at <= all.size() && n <= all.size() - at; }
	template <class T>
	[[nodiscard]] std::optional<T> Get(size_t at) const {
		if (!Has(at, sizeof(T))) return std::nullopt;
		T v;
		std::memcpy(&v, all.data() + at, sizeof(T));
		return v;
	}
};

struct Range {
	uint32_t type, count, first, space, offset;
};
struct Signature {
	std::vector<std::vector<Range>> tables;
	std::optional<SamplerOf>        sampler;
};

constexpr uint32_t kVersion10 = 1, kVersion12 = 3;

std::optional<Bytes> SignatureBytes(std::span<const uint8_t> blob) {
	const Bytes b {blob};
	const auto  tag = b.Get<uint32_t>(0), total = b.Get<uint32_t>(24), chunks = b.Get<uint32_t>(28);
	if (!tag || *tag != 0x43425844 || !total || *total > blob.size() || !chunks || *chunks > 256) return std::nullopt;
	const Bytes whole {blob.first(*total)};
	for (uint32_t i = 0; i < *chunks; i++) {
		const auto at = whole.Get<uint32_t>(32 + size_t {i} * 4);
		if (!at) return std::nullopt;
		const auto name = whole.Get<uint32_t>(*at), size = whole.Get<uint32_t>(size_t {*at} + 4);
		if (!name || !size || !whole.Has(size_t {*at} + 8, *size)) return std::nullopt;
		if (*name == 0x30535452) return Bytes {whole.all.subspan(size_t {*at} + 8, *size)};
	}
	return std::nullopt;
}

std::optional<Signature> ReadSignature(std::span<const uint8_t> blob) {
	const auto b = SignatureBytes(blob);
	if (!b) return std::nullopt;
	const auto head = b->Get<std::array<uint32_t, 6>>(0);
	if (!head) return std::nullopt;
	const auto [version, count, at, samplers, samplers_at, flags] = *head;
	if (version < kVersion10 || version > kVersion12 || count > 64) return std::nullopt;
	Signature out;
	out.tables.resize(count);
	for (uint32_t i = 0; i < count; i++) {
		const auto parameter = b->Get<std::array<uint32_t, 3>>(size_t {at} + size_t {i} * 12);
		if (!parameter) return std::nullopt;
		if ((*parameter)[0] != 0) continue;
		const auto table = b->Get<std::array<uint32_t, 2>>((*parameter)[2]);
		if (!table || (*table)[0] > 256) return std::nullopt;
		const size_t bytes = version == kVersion10 ? 20 : 24;
		for (uint32_t k = 0; k < (*table)[0]; k++) {
			const size_t from = size_t {(*table)[1]} + k * bytes;
			const auto   r    = b->Get<std::array<uint32_t, 4>>(from);
			const auto   last = b->Get<uint32_t>(from + bytes - 4);
			if (!r || !last || (*r)[0] > 3) return std::nullopt;
			out.tables[i].push_back({(*r)[0], (*r)[1], (*r)[2], (*r)[3], *last});
		}
	}
	if (samplers != 0) {
		out.sampler = b->Get<SamplerOf>(samplers_at);
		if (!out.sampler) return std::nullopt;
	}
	return out;
}

std::set<uint32_t> ArrayBindings(const std::vector<uint32_t>& words) {
	std::set<uint32_t>           arrays, found;
	std::map<uint32_t, uint32_t> bindings;
	for (size_t at = 5; at < words.size();) {
		const uint32_t* w = words.data() + at;
		const size_t    n = w[0] >> 16;
		if (n == 0 || at + n > words.size()) break;
		switch (w[0] & 0xffffu) {
			case 71:
				if (n > 3 && w[2] == 33) bindings[w[1]] = w[3];
				break;
			case 25:
				if (n > 5 && w[5] == 1) arrays.insert(w[1]);
				break;
			case 32:
				if (arrays.contains(w[3])) arrays.insert(w[1]);
				break;
			case 59:
				if (const auto b = bindings.find(w[2]); arrays.contains(w[1]) && b != bindings.end()) found.insert(b->second);
				break;
			default: break;
		}
		at += n;
	}
	return found;
}

std::optional<Kernel::Source> SourceOf(const Signature& signature, uint32_t binding) {
	std::optional<Kernel::Source> found;
	for (uint32_t table = 0; table < signature.tables.size(); table++) {
		uint32_t offset = 0;
		for (const auto& r: signature.tables[table]) {
			if (r.offset != ~0u) offset = r.offset;
			const uint32_t first = r.type * 64 + r.first;
			if (r.space == 0 && binding >= first && binding - first < r.count) found = Kernel::Source {table, offset + binding - first, false};
			offset += r.count;
		}
	}
	return found;
}

} // namespace

std::optional<Programs> Programs::Read(std::span<const uint8_t> archive) {
	const Bytes b {archive};
	Programs    out;
	for (size_t at = 0; at < archive.size();) {
		if (!b.Has(at, 80)) return std::nullopt;
		const std::string hash(reinterpret_cast<const char*>(archive.data() + at), 64);
		const auto        head = *b.Get<std::array<uint32_t, 4>>(at + 64);
		Program           p {.id = head[0], .push = head[2], .words = std::vector<uint32_t>(head[1] / 4), .slots = {}};
		at += 80;
		if (head[3] > 17 || head[2] > 256 || !b.Has(at, size_t {head[3]} * 4)) return std::nullopt;
		for (uint32_t i = 0; i < head[3]; i++, at += 4) {
			const uint32_t v = *b.Get<uint32_t>(at);
			if ((v >> 16) > 4) return std::nullopt;
			p.slots.push_back({v & 0xffffu, static_cast<Binding>(v >> 16)});
		}
		if (!b.Has(at, head[1]) || p.words.size() < 5) return std::nullopt;
		std::memcpy(p.words.data(), archive.data() + at, p.words.size() * 4);
		at += head[1];
		out.programs_.emplace(hash, std::move(p));
	}
	return out;
}

std::shared_ptr<const Kernel> Programs::KernelOf(std::span<const uint8_t> blob) const {
	const auto found = programs_.find(Sha256(blob));
	if (found == programs_.end()) return nullptr;
	const auto signature = ReadSignature(blob);
	if (!signature) return nullptr;
	const auto arrays = ArrayBindings(found->second.words);
	auto       k      = std::make_shared<Kernel>();
	k->program        = &found->second;
	k->sampler        = signature->sampler;
	for (const auto& s: k->program->slots) {
		if (s.kind == Binding::Sampler) {
			k->sources.emplace_back();
			continue;
		}
		auto source = SourceOf(*signature, s.binding);
		if (!source) return nullptr;
		source->array = arrays.contains(s.binding);
		k->sources.push_back(*source);
	}
	return k;
}

} // namespace Picture::FrameGen::Xefg
