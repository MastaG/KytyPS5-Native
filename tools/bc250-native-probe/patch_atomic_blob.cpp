// SPDX-License-Identifier: GPL-2.0-only
// Checks kNativePatchAtomicInline on shader blobs taken from a title: patch_atomic_blob <vgprs> <blob>...
// For each blob: the moved code scans clean, and walked beside the original it is the same instruction stream
// with the alignment in front of each atomic, every branch at the instruction it was at before, and every
// s_getpc_b64 address at the same data.
#include "graphics/native_gpu/shaderIntegerPatcher.h"
#include "graphics/native_gpu/shaderScan.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
using namespace Libs::Graphics::NativeGpu;

static bool IsBranch(std::span<const uint32_t> code, uint32_t dw) {
	uint16_t   op  = 0;
	const auto enc = ScanDecodeOpcode(code.subspan(dw), &op);
	return (enc == ScanEnc::SOPP && (op == 0x02u || (op >= 0x04u && op <= 0x09u) || (op >= 0x17u && op <= 0x1au))) ||
	       (enc == ScanEnc::SOPK && (op == 0x16u || op == 0x1bu || op == 0x1cu));
}
static bool IsGetPc(uint32_t w) {
	return (w >> 23) == 0x17d && ((w >> 8) & 255u) == 0x1f;
}

int main(int argc, char** argv) {
	if (argc < 3) return 2;
	const auto vgprs = static_cast<uint32_t>(std::strtoul(argv[1], nullptr, 0));
	int        bad   = 0;
	for (int a = 2; a < argc; a++) {
		std::FILE* f = std::fopen(argv[a], "rb");
		if (f == nullptr) return 2;
		std::vector<uint32_t> o;
		uint32_t              w = 0;
		while (std::fread(&w, 4, 1, f) == 1)
			o.push_back(w);
		std::fclose(f);
		const auto r = PatchNativeIntegerInstructions(o, vgprs, kNativePatchAtomicAlign | kNativePatchAtomicInline);
		const auto s = PatchNativeIntegerInstructions(o, vgprs, kNativePatchAtomicAlign);
		auto fail = [&](const char* why, uint32_t at) {
			std::printf("%s: FAIL %s at dword %u\n", argv[a], why, at);
			bad++;
		};
		if (!r.inlined) {
			std::printf("%s: not in place (sites %u, unsupported %u, decode error %d); stubs: %u sites\n", argv[a], r.patched_sites,
			            r.unsupported_sites, r.decode_error ? 1 : 0, s.patched_sites);
			continue;
		}
		ShaderScanOptions opt;
		opt.known_dwords = opt.max_dwords = static_cast<uint32_t>(o.size());
		const auto so                     = ScanShader(o, opt);
		opt.known_dwords = opt.max_dwords = static_cast<uint32_t>(r.code.size());
		const auto sn                     = ScanShader(r.code, opt);
		if (sn.decode_error || sn.truncated || sn.Count(ScanKind::BranchOutOfRange) || sn.Count(ScanKind::OverlapDecode) ||
		    sn.Count(ScanKind::PcRelOutside) || sn.instructions != so.instructions + r.patched_sites + (r.scratch_vgprs == 2 ? 0 : 0)) {
			// With an index register a site adds two instructions: counted below instead.
		}
		// Walk both streams by dword: i in the original, j in the moved code.
		std::map<uint32_t, uint32_t> at; // original dword -> moved dword (of the first inserted instruction at a site)
		uint32_t                     j = 0, sites = 0, added = 0;
		bool                         ok = true;
		for (uint32_t i = 0; i < o.size() && ok; i++, j++) {
			at[i] = j;
			if (so.IsStart(i) && i + 1 < o.size() && IsAlignableBufferAtomic(o[i], o[i + 1])) {
				const uint32_t words = 1 + ((o[i] >> 13) & 1), addr = o[i + 1] & 255u;
				if (words == 2) {
					if (r.code[j] != (0x7e000200u | (vgprs << 17) | 0x100u | addr)) { fail("index copy", i); ok = false; break; }
					j++;
				}
				const uint32_t dst = vgprs + words - 1, src = addr + words - 1;
				if (r.code[j] != (0x36000000u | (dst << 17) | (src << 9) | 196u)) { fail("v_and", i); ok = false; break; }
				j++;
				if (r.code[j] != o[i] || r.code[j + 1] != ((o[i + 1] & ~0xffu) | vgprs)) { fail("atomic", i); ok = false; break; }
				if (!sn.IsStart(j) || !sn.IsStart(j - 1)) { fail("atomic not reached in the moved code", i); ok = false; break; }
				sites++;
				added += words;
				i++;
				j++;
				at[i] = j;
				continue;
			}
		}
		at[static_cast<uint32_t>(o.size())] = j;
		if (ok && j + 0 > r.code.size()) { fail("length", j); ok = false; }
		for (uint32_t i = 0; i < o.size() && ok; i++) {
			const uint32_t n = at[i];
			if (so.IsStart(i) && i + 1 < o.size() && IsAlignableBufferAtomic(o[i], o[i + 1])) { i++; continue; }
			if (so.IsStart(i) != sn.IsStart(n)) { fail("instruction start differs", i); ok = false; break; }
			if (so.IsStart(i) && IsBranch(o, i)) {
				const int64_t to = int64_t(i) + 1 + static_cast<int16_t>(o[i] & 0xffffu);
				const int64_t tn = int64_t(n) + 1 + static_cast<int16_t>(r.code[n] & 0xffffu);
				if ((o[i] >> 16) != (r.code[n] >> 16) || at.find(static_cast<uint32_t>(to)) == at.end() ||
				    at[static_cast<uint32_t>(to)] != tn) { fail("branch target", i); ok = false; }
				continue;
			}
			if (i >= 2 && so.IsStart(i - 2) && IsGetPc(o[i - 2])) {
				const int64_t to = (int64_t(i) - 1) * 4 + static_cast<int32_t>(o[i]);
				const int64_t tn = (int64_t(at[i - 2]) + 1) * 4 + static_cast<int32_t>(r.code[n]);
				if (to % 4 != tn % 4 || at[static_cast<uint32_t>(to / 4)] != tn / 4 || o[to / 4] != r.code[tn / 4]) { fail("pc-relative address", i); ok = false; }
				continue;
			}
			if (o[i] != r.code[n]) { fail("word differs", i); ok = false; }
		}
		if (ok && (sn.decode_error || sn.truncated || sn.Count(ScanKind::BranchOutOfRange) || sn.Count(ScanKind::OverlapDecode) ||
		           sn.Count(ScanKind::PcRelOutside) || sn.instructions != so.instructions + added)) {
			fail("moved code does not scan as the original plus the alignment", sn.instructions);
			ok = false;
		}
		if (ok)
			std::printf("%s: ok, %u atomics in place, +%u dwords, %u private VGPRs, %u instructions; stubs would add %zu dwords\n", argv[a],
			            sites, added, r.scratch_vgprs, sn.instructions, s.code.size() - o.size());
	}
	return bad != 0 ? 1 : 0;
}
