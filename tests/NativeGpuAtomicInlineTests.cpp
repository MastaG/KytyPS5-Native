// SPDX-License-Identifier: GPL-2.0-only
// The alignment of buffer atomics put in front of the atomic (kNativePatchAtomicInline): positions, branches and
// PC-relative addresses after the code moved.
#include "graphics/native_gpu/shaderIntegerPatcher.h"
#include "graphics/native_gpu/shaderScan.h"

#include <cstdio>
#include <cstdlib>
#include <vector>
using namespace Libs::Graphics::NativeGpu;
namespace {
void Check(bool ok, const char* why) {
	if (!ok) {
		std::fprintf(stderr, "atomic inline: %s\n", why);
		std::abort();
	}
}
constexpr uint32_t kNop = 0xbf800000u, kEnd = 0xbf810000u;
constexpr uint32_t kAtomicOffen = 0xe0c81000u, kAtomicIdxen = 0xe0c83000u; // buffer_atomic_add, offen / idxen + offen
uint32_t Addr(uint32_t vaddr) {
	return (128u << 24) | (2u << 16) | (2u << 8) | vaddr; // soffset 0, srsrc s[8:11], vdata v2
}
uint32_t Sopp(uint32_t op, int at, int target) {
	return 0xbf800000u | (op << 16) | (static_cast<uint32_t>(target - at - 1) & 0xffffu);
}
std::vector<uint32_t> Shader() {
	return {
	    0xbe801f00u,              //  0 s_getpc_b64 s[0:1]
	    0x800000ffu,              //  1 s_add_u32 s0, s0, literal
	    (14 - 1) * 4,             //  2 literal: dword 14
	    0x82010180u,              //  3 s_addc_u32 s1, s1, 0
	    kAtomicOffen, Addr(1),    //  4 atomic, offset v1
	    Sopp(5, 6, 10),           //  6 s_cbranch_scc1 -> 10
	    kNop,                     //  7
	    Sopp(2, 8, 4),            //  8 s_branch -> 4
	    kNop,                     //  9
	    kAtomicIdxen, Addr(3),    // 10 atomic, index v3, offset v4
	    Sopp(4, 12, 6),           // 12 s_cbranch_scc0 -> 6
	    kEnd,                     // 13
	    0xdeadbeefu, 0x12345678u, // 14 data
	};
}
} // namespace
int main() {
	const auto     original = Shader();
	const uint32_t vgprs    = 16;
	const auto     r = PatchNativeIntegerInstructions(original, vgprs, kNativePatchAtomicAlign | kNativePatchAtomicInline);
	Check(r.inlined && r.patched_sites == 2 && !r.unsupported_sites && !r.decode_error && r.scratch_vgprs == 2, "both sites in place");
	const std::vector<uint32_t> want {
	    0xbe801f00u,
	    0x800000ffu,
	    (17 - 1) * 4, // the data moved down three dwords
	    0x82010180u,
	    0x36000000u | (16u << 17) | (1u << 9) | 196u, //  4 v_and_b32 v16, -4, v1
	    kAtomicOffen, Addr(16),                       //  5
	    Sopp(5, 7, 11),                               //  7 -> the v_mov before the second atomic
	    kNop,                                         //  8
	    Sopp(2, 9, 4),                                //  9 -> the v_and before the first atomic
	    kNop,                                         // 10
	    0x7e000200u | (16u << 17) | 0x103u,           // 11 v_mov_b32 v16, v3
	    0x36000000u | (17u << 17) | (4u << 9) | 196u, // 12 v_and_b32 v17, -4, v4
	    kAtomicIdxen, Addr(16),                       // 13
	    Sopp(4, 15, 7),                               // 15
	    kEnd,                                         // 16
	    0xdeadbeefu, 0x12345678u,                     // 17
	};
	Check(r.code.size() >= want.size() && (r.code.size() & 15) == 0, "padded size");
	for (size_t i = 0; i < want.size(); i++) {
		if (r.code[i] != want[i]) {
			std::fprintf(stderr, "dword %zu: 0x%08x, want 0x%08x\n", i, r.code[i], want[i]);
			Check(false, "moved code");
		}
	}
	ShaderScanOptions opt;
	opt.known_dwords = opt.max_dwords = static_cast<uint32_t>(r.code.size());
	const auto scan                   = ScanShader(r.code, opt);
	Check(!scan.decode_error && !scan.truncated && !scan.Count(ScanKind::UnknownOpcode) && !scan.Count(ScanKind::BranchOutOfRange) &&
	          !scan.Count(ScanKind::OverlapDecode) && !scan.Count(ScanKind::PcRelOutside),
	      "the moved code scans clean");
	Check(scan.IsStart(4) && scan.IsStart(5) && scan.IsStart(11) && scan.IsStart(13) && !scan.IsStart(17), "instruction starts");

	// Without the bit: stubs, the original positions kept.
	const auto s = PatchNativeIntegerInstructions(original, vgprs, kNativePatchAtomicAlign);
	Check(!s.inlined && s.patched_sites == 2 && (s.code[4] >> 16) == 0xbf82u && s.code[14] == 0xdeadbeefu, "stubs as before");

	// A register that does not fit: nothing in place, and the stubs refuse it as before.
	auto bad = original;
	bad[11]  = Addr(15); // index v15, offset v16: past the shader's VGPRs
	const auto b = PatchNativeIntegerInstructions(bad, vgprs, kNativePatchAtomicAlign | kNativePatchAtomicInline);
	Check(!b.inlined && b.patched_sites == 0 && b.unsupported_sites != 0 && b.code == bad, "refusal leaves the code alone");

	// A branch that no longer reaches after the move: stubs.
	std::vector<uint32_t> far;
	far.push_back(Sopp(5, 0, 32767 + 1)); // s_cbranch_scc1: both ways are followed
	for (int i = 1; i < 32768; i++)
		far.push_back(i % 16 == 2 ? kAtomicOffen : i % 16 == 3 ? Addr(1) : kNop);
	far.push_back(kEnd);
	const auto f = PatchNativeIntegerInstructions(far, vgprs, kNativePatchAtomicAlign | kNativePatchAtomicInline);
	Check(!f.inlined, "an out-of-range branch is not moved");
	std::printf("atomic inline: ok\n");
	return 0;
}
