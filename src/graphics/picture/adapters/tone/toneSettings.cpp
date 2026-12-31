#include "graphics/picture/adapters/tone/toneSettings.h"

#if defined(__linux__)
#include <algorithm>
#include <bit>
#include <cmath>

#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Tone {
namespace {
// By word. ("Older" and "newer" form of the curve: toneCurve.h.)
constexpr size_t kLow = 0, kHigh = 10, kMin = 20, kMid = 22, kMax = 24, kSlopeLow = 26, kSlopeHigh = 27; // the older form's numbers
constexpr size_t kBlack = 67, kPeak = 68, kScale = 69, kNewer = 70, kByLuminance = 71, kSurround = 72, kEncoding = 75, kSaturation = 77, kUsesSurround = 78,
                 kLuminanceOnly = 79, kChroma = 83, kReference = 90;
constexpr size_t   kUnread[] {82, 92, 93};
constexpr uint32_t kNits = 4; // kEncoding: the table holds light, in nits, for a pass that encodes it for an HDR screen

float    F(uint32_t word) { return std::bit_cast<float>(word); }
uint32_t W(double value) { return std::bit_cast<uint32_t>(static_cast<float>(value)); }

uint64_t AddressAt(const uint32_t* words) { return (static_cast<uint64_t>(words[0]) | static_cast<uint64_t>(words[1]) << 32u) & 0xffffffffffffull; }
bool     ReadAt(uint64_t at, void* to, uint32_t bytes) { return at >= 0x10000 && Gpu::TryRead(at, to, bytes) == bytes; }
} // namespace

ScreenTone Settings::Screen() const { return {.peak = F(words[kPeak]), .reference = F(words[kReference]), .surround = F(words[kSurround])}; }

const char* TextOf(Refused why) {
	switch (why) {
		case Refused::No: return "";
		case Refused::NotHdr: return "the picture is not HDR";
		case Refused::OtherForm: return "the game uses another form of its curve";
		case Refused::ColourBoost: return "the game boosts colours in the table";
		case Refused::OutOfRange: return "its settings are out of range";
	}
	return "";
}

Refused Settings::WhyNot() const {
	const auto in = [](double v, double least, double most) { return std::isfinite(v) && v >= least && v <= most; };
	const auto s  = Screen();
	if (words[kEncoding] != kNits) return Refused::NotHdr;
	if (words[kNewer] != 1 || F(words[kByLuminance]) != 0.0f || words[kUsesSurround] != 0 || words[kLuminanceOnly] != 0) return Refused::OtherForm;
	if (!(F(words[kChroma]) <= 0.0f)) return Refused::ColourBoost;
	if (!in(s.peak, 100, 10000) || !in(s.reference, 1, 200) || !in(s.surround, 0.5, 2) || !in(F(words[kBlack]), 0, 1) || !in(F(words[kScale]), 1, 1) ||
	    !in(F(words[kSaturation]), 0, 2)) {
		return Refused::OutOfRange;
	}
	return Refused::No;
}

Settings Settings::With(const CurveNumbers& n) const {
	Settings   to    = *this;
	const auto point = [&to](size_t at, const CurvePoint& p) { to.words[at] = W(p.x), to.words[at + 1] = W(p.y); };
	std::transform(n.low.begin(), n.low.end(), to.words.begin() + kLow, W);
	std::transform(n.high.begin(), n.high.end(), to.words.begin() + kHigh, W);
	point(kMin, n.min), point(kMid, n.mid), point(kMax, n.max);
	to.words[kSlopeLow]     = W(n.slope_low);
	to.words[kSlopeHigh]    = W(n.slope_high);
	to.words[kNewer]        = 0;
	to.words[kUsesSurround] = 1;
	to.words[kScale]        = W(n.scale);
	to.words[kBlack]        = W(BeforeScale(F(words[kBlack]), n, Screen().surround)); // the shader's least value, before the scale
	return to;
}

void Settings::ClearUnread() {
	for (const size_t i: kUnread) words[i] = 0;
}

bool Inputs::SaysTheSame(const Inputs& other, const Facts::ToneTable& pass) const {
	const auto here = [&pass](size_t word) { return word * 4 == pass.settings || word * 4 == pass.constants || word * 4 == pass.constants + 4; };
	for (size_t i = 0; i < table.size(); i++) {
		const uint32_t mask = i * 4 == pass.settings + 4 ? 0xffff0000u : here(i) ? 0u : ~0u; // (the second word of the descriptor has the address's end)
		if (((table[i] ^ other.table[i]) & mask) != 0) return false;
	}
	return constants == other.constants && settings == other.settings;
}

std::optional<Inputs> ReadInputs(const uint32_t* ud, uint32_t have, const Facts::ToneTable& pass) {
	if ((have >> pass.user_data & 3u) != 3u) return std::nullopt;
	Inputs in;
	if (!ReadAt(AddressAt(ud + pass.user_data), in.table.data(), pass.bytes)) return std::nullopt;
	const uint32_t* const block = in.table.data() + pass.settings / 4u;
	const uint32_t        bytes = (block[1] >> 16u & 0x3fffu) * block[2]; // the descriptor's stride and count
	if (bytes < kLeastSettingsBytes || bytes > kSettingsBytes) return std::nullopt;
	if (!ReadAt(AddressAt(block), in.settings.words.data(), kLeastSettingsBytes)) return std::nullopt;
	if (!ReadAt(AddressAt(in.table.data() + pass.constants / 4u), in.constants.data(), pass.constants_bytes)) return std::nullopt;
	in.settings.ClearUnread();
	return in;
}

uint64_t WriteInputs(const Gpu::ControlPage& page, uint32_t slot, const Inputs& in, const Facts::ToneTable& pass) {
	constexpr uint32_t kConstantsAt = Facts::ToneTable::kMostTable, kSettingsAt = kConstantsAt + Facts::ToneTable::kMostConstants;
	static_assert(kSettingsAt + kSettingsBytes <= Gpu::Get(Gpu::SetId::Tone).stride);
	const Gpu::TableRef to {Gpu::SetId::Tone, slot}, constants {Gpu::SetId::Tone, slot, kConstantsAt}, settings {Gpu::SetId::Tone, slot, kSettingsAt};
	auto* const         words = page.Table(to);
	std::copy(in.table.begin(), in.table.end(), words);
	std::copy(in.constants.begin(), in.constants.end(), page.Table(constants));
	std::copy(in.settings.words.begin(), in.settings.words.end(), page.Table(settings));
	const uint64_t block = page.TableVa(settings), numbers = page.TableVa(constants);
	words[pass.settings / 4u]       = static_cast<uint32_t>(block);
	words[pass.settings / 4u + 1u]  = (in.table[pass.settings / 4u + 1u] & 0xffff0000u) | static_cast<uint32_t>(block >> 32u);
	words[pass.constants / 4u]      = static_cast<uint32_t>(numbers);
	words[pass.constants / 4u + 1u] = static_cast<uint32_t>(numbers >> 32u);
	return page.TableVa(to);
}

} // namespace Picture::Adapters::Tone
#endif
