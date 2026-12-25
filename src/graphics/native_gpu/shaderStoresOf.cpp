#include "graphics/native_gpu/shaderStoresOf.h"

#include "graphics/native_gpu/shaderScan.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace Picture {

using namespace Libs::Graphics::NativeGpu;

namespace {
bool Starts(std::string_view s, std::string_view with) { return s.substr(0, with.size()) == with; }

// The registers a mnemonic's result takes, by its first type: s_bcnt1_i32_b64 gives one, s_lshl_b64 two.
uint32_t ResultWidth(std::string_view name) {
	for (size_t at = name.find('_'); at != std::string_view::npos; at = name.find('_', at + 1)) {
		const auto type = name.substr(at + 1, 3);
		if (type.size() < 3 || (type[0] != 'b' && type[0] != 'i' && type[0] != 'u' && type[0] != 'f')) continue;
		if (type.substr(1) == "64") return 2;
		if (type.substr(1) == "32") return 1;
	}
	return 1;
}
uint32_t LoadWidth(std::string_view name) { // s_load_dwordx8: 8
	const size_t x = name.find("dword");
	const auto   n = x != std::string_view::npos ? name.substr(x + 5) : std::string_view();
	return n == "x2" ? 2u : n == "x4" ? 4u : n == "x8" ? 8u : n == "x16" ? 16u : 1u;
}

// Where each scalar register has its value from, as far as the walk has come.
class Scalars {
public:
	Scalars() {
		for (uint32_t i = 0; i < 32; i++) at_[i] = DescriptorPath {.ud = i};
	}
	// What an instruction does to them. `code`: from its first word.
	void Step(ScanEnc enc, uint16_t op, std::span<const uint32_t> code) {
		const char* const known = Gfx1013Mnemonic(enc, op);
		const auto        name  = std::string_view(known != nullptr ? known : "");
		const uint32_t    w0 = code[0], w1 = code.size() > 1 ? code[1] : 0u, dst = (w0 >> 16u) & 0x7fu;
		switch (enc) {
			case ScanEnc::SOP1:
				if (name == "s_mov_b32" || name == "s_mov_b64") return Copy(dst, w0 & 0xffu, name == "s_mov_b64" ? 2 : 1);
				if (Starts(name, "s_movreld")) return Lose(0, kCount); // (which one it writes, another register says)
				if (name != "s_setpc_b64" && name != "s_rfe_b64") Lose(dst, ResultWidth(name));
				return;
			case ScanEnc::SOP2: return Lose(dst, ResultWidth(name));
			case ScanEnc::SOPK:
				if (!Starts(name, "s_cmpk") && !Starts(name, "s_setreg") && !Starts(name, "s_waitcnt")) Lose(dst, name == "s_call_b64" ? 2 : 1);
				return;
			case ScanEnc::SMEM:
				if (Starts(name, "s_load_dword")) return Load(w0, w1, LoadWidth(name));
				if (Starts(name, "s_store") || Starts(name, "s_buffer_store") || Starts(name, "s_scratch_store") || Starts(name, "s_dcache") || Starts(name, "s_icache")) return;
				Lose((w0 >> 6u) & 0x7fu, Starts(name, "s_mem") ? 2 : std::max(LoadWidth(name), name.find("atomic") != std::string_view::npos ? 4u : 1u));
				return;
			case ScanEnc::VOP1:
				if (name == "v_readfirstlane_b32") Lose((w0 >> 17u) & 0xffu, 1);
				return;
			case ScanEnc::VOPC: // (without SDWA the result goes to VCC, which holds no descriptor)
				if ((w0 & 0x1ffu) == 0xf9u && (w1 & 0x8000u) != 0u) Lose((w1 >> 8u) & 0x7fu, 2);
				return;
			case ScanEnc::VOP3:
				if (op < 0x100u) {
					Lose(w0 & 0xffu, 2); // a comparison
				} else if (Starts(name, "v_readlane") || Starts(name, "v_readfirstlane")) {
					Lose(w0 & 0xffu, 1);
				} else if (CarriesOut(op)) {
					Lose((w0 >> 8u) & 0x7fu, 2);
				}
				return;
			default: return;
		}
	}
	// The place `words` registers from `reg` on have their values from, when it is one.
	[[nodiscard]] std::optional<DescriptorPath> Of(uint32_t reg, uint32_t words) const {
		if (reg + words > kCount || !at_[reg]) return std::nullopt;
		for (uint32_t i = 1; i < words; i++) {
			if (at_[reg + i] != Next(*at_[reg], i)) return std::nullopt;
		}
		return at_[reg];
	}

private:
	static constexpr uint32_t kCount = 106; // s0 to s105

	static bool CarriesOut(uint16_t op) { // VOP3 with a second, scalar result: v_*_co_*, v_div_scale_*, v_mad_*64_*32
		return (op >= 0x128u && op <= 0x12au) || op == 0x16du || op == 0x16eu || op == 0x176u || op == 0x177u || op == 0x30fu || op == 0x310u || op == 0x319u;
	}
	static DescriptorPath Next(DescriptorPath p, uint32_t words) {
		(p.depth == 0 ? p.ud : p.off[p.depth - 1]) += p.depth == 0 ? words : 4u * words;
		return p;
	}
	void Lose(uint32_t reg, uint32_t count) {
		for (uint32_t i = reg; i < reg + count && i < kCount; i++) at_[i].reset();
	}
	void Copy(uint32_t to, uint32_t from, uint32_t count) {
		std::array<std::optional<DescriptorPath>, 2> value {};
		for (uint32_t i = 0; i < count; i++) value[i] = from + i < kCount ? at_[from + i] : std::nullopt; // (a constant has none)
		for (uint32_t i = 0; i < count && to + i < kCount; i++) at_[to + i] = value[i];
	}
	void Load(uint32_t w0, uint32_t w1, uint32_t count) {
		const uint32_t to   = (w0 >> 6u) & 0x7fu;
		const auto     from = Of((w0 & 0x3fu) * 2u, 2);
		Lose(to, count);
		if (!from || from->depth == 2u || (w1 >> 25u) != 0x7du || (w1 & (1u << 20u)) != 0u) return; // (another register added, or a negative offset)
		DescriptorPath p = *from;
		p.off[p.depth++] = w1 & 0xfffffu;
		for (uint32_t i = 0; i < count && to + i < kCount; i++) at_[to + i] = Next(p, i);
	}

	std::array<std::optional<DescriptorPath>, kCount> at_;
};

bool StoresImage(uint16_t op) { return (op >= 0x08u && op <= 0x0bu) || (op >= 0x0fu && op <= 0x1fu); } // store, atomic
bool StoresBuffer(ScanEnc enc, uint16_t op) {
	return enc == ScanEnc::MTBUF ? (op & 7u) >= 4u
	                             : (op & 0x7cu) == 0x04u || (op >= 0x18u && op <= 0x1fu) || op == 0x27u || (op >= 0x30u && op < 0x80u); // store, atomic
}
bool StoresRaw(uint16_t op) { return (op >= 0x18u && op <= 0x1fu) || op == 0x27u || op >= 0x30u; }
} // namespace

ShaderStores StoresOf(std::span<const uint32_t> code) {
	ShaderScanOptions options;
	options.max_dwords = static_cast<uint32_t>(code.size());
	const auto                  scan = ScanShader(code, options);
	ShaderStores                out;
	std::vector<DescriptorPath> buffers;
	Scalars                     scalars;
	for (uint32_t dw = 0; dw + 2 <= code.size() && dw < scan.image_dwords; dw++) {
		if (!scan.IsStart(dw)) continue;
		uint16_t   op    = 0;
		const auto enc   = ScanDecodeOpcode(code.subspan(dw), &op);
		const bool image = enc == ScanEnc::MIMG && StoresImage(op);
		if (enc == ScanEnc::FLAT || enc == ScanEnc::GLOBAL) out.raw += StoresRaw(op) ? 1u : 0u;
		scalars.Step(enc, op, code.subspan(dw));
		if (!image && !((enc == ScanEnc::MUBUF || enc == ScanEnc::MTBUF) && StoresBuffer(enc, op))) continue;
		(image ? out.images : out.buffers)++;
		const bool short_image = image && (code[dw] & (1u << 15u)) != 0; // (R128: a descriptor of four words)
		const auto from        = scalars.Of(((code[dw + 1] >> 16u) & 0x1fu) * 4u, image && !short_image ? 8 : 4);
		auto&      list        = image ? out.through : buffers;
		if (from && std::find(list.begin(), list.end(), *from) != list.end()) continue;
		from && list.size() < ShaderStores::kPaths ? list.push_back(*from) : void(out.unknown++);
	}
	for (const DescriptorPath& p: buffers) {
		if (std::find(out.through.begin(), out.through.end(), p) != out.through.end()) continue;
		out.through.size() < ShaderStores::kPaths ? out.through.push_back(p) : void(out.unknown++);
	}
	return out;
}

} // namespace Picture
