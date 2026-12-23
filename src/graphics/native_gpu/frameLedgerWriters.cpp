#include "graphics/native_gpu/frameLedgerWriters.h"

#include "graphics/native_gpu/shaderStoresOf.h"
#include "graphics/picture/gpu/guestRead.h"

#include <utility>
#include <variant>
#include <vector>

namespace Picture {

namespace {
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

void LedgerReadsPasses() { TheFlipLedger().ReadsPassesWith({.read = ReadOnce, .stores = ReadStores}); }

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
