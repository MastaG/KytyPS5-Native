#include "graphics/native_gpu/frameLedgerWriters.h"

#include "graphics/native_gpu/shaderScan.h"
#include "graphics/picture/gpu/guestRead.h"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace Picture {

namespace {
using Libs::Graphics::NativeGpu::ScanEnc;

bool StoresImage(uint16_t op) { return (op >= 0x08u && op <= 0x0bu) || (op >= 0x0fu && op <= 0x1fu); } // store, atomic
bool StoresBuffer(ScanEnc enc, uint16_t op) {
	return enc == ScanEnc::MTBUF ? (op & 7u) >= 4u
	                             : (op & 0x7cu) == 0x04u || (op >= 0x18u && op <= 0x1fu) || op == 0x27u || (op >= 0x30u && op < 0x80u); // store, atomic
}
bool StoresRaw(uint16_t op) { return (op >= 0x18u && op <= 0x1fu) || op >= 0x30u; }

// Where each scalar register has its value from, as far as the walk has come.
class Origins {
public:
	Origins() {
		for (uint32_t i = 0; i < 32; i++) at_[i] = DescriptorPath {.ud = i};
	}
	void Lose(uint32_t reg, uint32_t count) {
		for (uint32_t i = reg; i < reg + count && i < at_.size(); i++) at_[i].reset();
	}
	void Load(uint32_t w0, uint32_t w1, uint32_t op) { // s_load_dword, x2, x4, x8, x16
		const uint32_t count = 1u << op, to = (w0 >> 6u) & 0x7fu, base = (w0 & 0x3fu) * 2u;
		const auto     from = base < at_.size() ? at_[base] : std::nullopt;
		Lose(to, count);
		if (!from || from->depth == 2u || (w1 >> 25u) != 0x7du || (w1 & (1u << 20u)) != 0u) return; // (another register added, or a negative offset)
		for (uint32_t i = 0; i < count && to + i < at_.size(); i++) {
			DescriptorPath p = *from;
			p.off[p.depth++] = (w1 & 0xfffffu) + 4u * i;
			at_[to + i]      = p;
		}
	}
	[[nodiscard]] std::optional<DescriptorPath> Of(uint32_t reg) const { return reg < at_.size() ? at_[reg] : std::nullopt; }

private:
	std::array<std::optional<DescriptorPath>, 106> at_;
};

bool ReadStores(uint64_t shader, ShaderStores* out) {
	const Gpu::SingleAttempt once;
	std::vector<uint32_t>    code(16384);
	size_t                   words = code.size();
	while (words >= 64 && Gpu::TryRead(shader, code.data(), words * 4u) != words * 4u) words /= 2;
	if (words < 64) return false;
	*out      = StoresOf({code.data(), words});
	out->hash = Gpu::CodeHash64(shader);
	return true;
}
WriterSearch::Place PlaceOf(uint64_t va) {
	const auto place = g_ledger_place.load(std::memory_order_acquire);
	return place != nullptr ? place(va) : WriterSearch::Place {.mapped = true, .backing = {}};
}
size_t ReadOnce(uint64_t va, void* dst, size_t n) {
	const Gpu::SingleAttempt once;
	return Gpu::TryRead(va, dst, n);
}
} // namespace

ShaderStores StoresOf(std::span<const uint32_t> code) {
	using namespace Libs::Graphics::NativeGpu;
	ShaderScanOptions options;
	options.max_dwords = static_cast<uint32_t>(code.size());
	const auto   scan  = ScanShader(code, options);
	ShaderStores out;
	Origins      origins;
	for (uint32_t dw = 0; dw + 2 <= code.size(); dw++) {
		if (!scan.IsStart(dw)) continue;
		uint16_t      op  = 0;
		const auto    enc = ScanDecodeOpcode(code.subspan(dw), &op);
		const uint32_t w0 = code[dw], w1 = code[dw + 1];
		uint32_t*     kind = nullptr;
		switch (enc) {
			case ScanEnc::SOP1:
			case ScanEnc::SOP2:
			case ScanEnc::SOPK: origins.Lose((w0 >> 16u) & 0x7fu, 2); break;
			case ScanEnc::SMEM:
				if (op <= 4u) {
					origins.Load(w0, w1, op);
				} else if (op >= 8u && op <= 12u) { // s_buffer_load
					origins.Lose((w0 >> 6u) & 0x7fu, 1u << (op - 8u));
				}
				break;
			case ScanEnc::MIMG: kind = StoresImage(op) ? &out.images : nullptr; break;
			case ScanEnc::MUBUF:
			case ScanEnc::MTBUF: kind = StoresBuffer(enc, op) ? &out.buffers : nullptr; break;
			case ScanEnc::FLAT:
			case ScanEnc::GLOBAL: out.raw += StoresRaw(op) ? 1u : 0u; break;
			default: break;
		}
		if (kind == nullptr) continue;
		++*kind;
		const auto from = origins.Of(((w1 >> 16u) & 0x1fu) * 4u);
		if (from && std::find(out.through.begin(), out.through.end(), *from) != out.through.end()) continue;
		from && out.through.size() < 16 ? out.through.push_back(*from) : void(out.unknown++);
	}
	return out;
}

WriterSearch& LedgerWriters() {
	static auto* const search = new WriterSearch({.read = ReadOnce, .stores = ReadStores, .place = PlaceOf}); // (never freed, as the ledger)
	return *search;
}

void LedgerWritersFlip(const FlipFrame& ledger) {
	if (LedgerStampOn()) return;
	const auto* const why = std::get_if<NoFrame>(&ledger.shown.frame);
	if (!LedgerWriters().Flip(why == nullptr || *why != NoFrame::UnseenWriter)) return;
	std::vector<WriterSearch::Surface> surfaces;
	for (const auto& [base, bytes]: TheFlipLedger().Surfaces()) surfaces.push_back({base, bytes});
	LedgerWriters().Begin(std::move(surfaces));
}

} // namespace Picture
