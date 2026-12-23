// SPDX-License-Identifier: GPL-2.0-only
#include "graphics/native_gpu/nativeShaderPatches.h"

#include "common/virtualMemory.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/native_gpu/gemBacking.h"
#include "graphics/native_gpu/shaderNativePatcher.h"
#include "graphics/native_gpu/shaderScan.h"
#include "graphics/shader/shader.h"
#include "kernel/memory.h"

#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>

#include <bit>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Libs::Graphics::NativeGpu {
#if KYTY_GEM_BACKING_SUPPORTED
namespace {
// Patched shaders go into one arena that the GPU reaches from the title's first shader on: a userptr mapping made
// when a shader is created is not there yet for a KFD queue's dispatch (its pages are bound by the next CS job that
// lists it, and the KFD queue has none: VM fault on the first instruction fetch, VMID 8). The arena is an always-valid
// buffer (GemBacking::BindOwnBuffer), resident without being listed.
// KYTY_NATIVE_GPU_SHADER_ARENA_MIB sizes it (default 32, 0 = a mapping per shader as before).
struct ShaderArena {
	uint64_t base = 0, size = 0, used = 0;
};
// The PS5's sample and gather opcodes with the adjustment flag (ImageOps.cpp, the _a entries): image_sample_*_a
// 0xa0-0xbe and image_gather4_*_a 0xc0-0xde, each its ordinary gfx10 opcode (0x20-0x5e) with bit 7 set. (huntyh, #36)
bool IsSampleAdjustOpcode(uint32_t op) {
	static constexpr uint8_t kAdjust[] = {0xa0, 0xa1, 0xa5, 0xa6, 0xa8, 0xa9, 0xad, 0xae, 0xb0, 0xb1, 0xb5, 0xb6, 0xb8, 0xb9, 0xbd, 0xbe,
	                                      0xc0, 0xc1, 0xc5, 0xc6, 0xc8, 0xc9, 0xcd, 0xce, 0xd0, 0xd1, 0xd5, 0xd6, 0xd8, 0xd9, 0xdd, 0xde};
	for (const auto a: kAdjust) {
		if (op == a) {
			return true;
		}
	}
	return false;
}
ShaderArena& Arena() {
	static ShaderArena arena;
	return arena;
}
void ArenaInit(GemBacking* gem) {
	uint64_t mib = 32;
	if (const char* v = std::getenv("KYTY_NATIVE_GPU_SHADER_ARENA_MIB"); v != nullptr && v[0] != '\0') mib = std::strtoull(v, nullptr, 0);
	if (mib == 0 || mib > 512) return;
	const uint64_t size = mib << 20u;
	uint32_t refused = 0;
	for (uint64_t candidate = 0x000000FD00000000ULL; candidate >= 0x000000FC00000000ULL; candidate -= 0x20000000ULL) {
		if (!Common::VirtualMemory::AllocFixed(candidate, size, Common::VirtualMemory::Mode::ReadWrite)) {
			refused++;
			continue;
		}
		// A buffer of its own, resident at once; a userptr range (bound by the next CS job that lists it) only where
		// blocks are not always-valid buffers.
		const bool own = gem->BindOwnBuffer(candidate, size);
		std::memset(reinterpret_cast<void*>(candidate), 0, size);
		if (!own && !gem->BindExternal(candidate, size, false)) {
			gem->UnbindExternal(candidate, size);
			Common::VirtualMemory::Free(candidate, size);
			refused = 1000;
			break;
		}
		Arena().base = candidate;
		Arena().size = size;
		std::fprintf(stderr, "native shader: patched shaders go to an arena at %p, %llu MiB, %s (KYTY_NATIVE_GPU_SHADER_ARENA_MIB)\n",
		             reinterpret_cast<void*>(candidate), static_cast<unsigned long long>(mib), own ? "a buffer of its own" : "a userptr range");
		return;
	}
	std::fprintf(stderr, "native shader: no arena for patched shaders, each gets its own mapping (%u)\n", refused);
}
// Patched copy -> the code hash of the title's shader it was made from (NativePatchedShaderHash). One original per
// copy is enough: copies are shared only by originals with the same code.
std::mutex                             g_original_mutex;
std::unordered_map<uint64_t, uint64_t> g_original_hash;
// FNV-1a 64 over the first 64 dwords at `code` (picture/gpu/guestRead.h CodeHash64, nativePassCapture.cpp CodeHash): from
// the copy already made of the shader where it is that long, else read past its end as those do; 0 when unreadable.
uint64_t OriginalHash(uint64_t code, const std::vector<uint32_t>& original) {
	uint32_t w[64] {};
	if (original.size() >= 64) {
		std::memcpy(w, original.data(), sizeof(w));
	} else {
		iovec local {w, sizeof(w)}, remote {reinterpret_cast<void*>(code), sizeof(w)};
		if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != static_cast<ssize_t>(sizeof(w))) return 0;
	}
	uint64_t h = 0xcbf29ce484222325ull;
	for (uint32_t x: w) h = (h ^ x) * 0x100000001b3ull;
	return h;
}
void NoteOriginal(uint64_t copy, uint64_t code, const std::vector<uint32_t>& original) {
	std::lock_guard lock(g_original_mutex);
	if (!g_original_hash.contains(copy)) g_original_hash.emplace(copy, OriginalHash(code, original));
}

// KYTY_NATIVE_GPU_POPS_SLEEP=<n> (64 by default, 0 turns it off): the wait loop of a primitive-ordered pixel shader
// sleeps n instead of 0 between two looks at the exiting wave ID.
//   s_setreg_b32 hwreg(POPS_PACKER, 0, 3), ..     b9xx1019
//   s_add_i32 .., exiting_wave_id               (first look)
//   ..
//   s_sleep 0                                    bf8e0000   <- the word changed
//   s_add_i32 .., exiting_wave_id, ..            SOP2 with source 0xef
// A title's loop sleeps 0, so the waiting waves never leave their SIMD's queue; on the BC-250 a frame was seen to stop
// with 185 waves in that loop and the older waves they wait for standing on ordinary instructions (Mesa's own loop
// sleeps 0xffff on this generation "to let overlapped waves run"). A workaround: which PS5 setting lets a sleep of 0 work
// there is not known. The word is changed where the title put the shader (same size, nothing moves), through
// /proc/self/mem so a read-only page is an error and not a fault. Pixel shaders only. Returns the number of loops
// changed.
[[maybe_unused]] uint32_t LengthenPopsSleep(Shader* shader) {
	static const uint32_t sleep = [] {
		const char* v = std::getenv("KYTY_NATIVE_GPU_POPS_SLEEP");
		const unsigned long n = v != nullptr && v[0] != '\0' ? std::strtoul(v, nullptr, 0) : 64;
		return static_cast<uint32_t>(n > 0xffffu ? 0xffffu : n);
	}();
	if (sleep == 0 || shader == nullptr || shader->code == nullptr || (shader->shader_size & 3u) != 0 ||
	    static_cast<Prospero::ShaderBinaryType>(shader->type) != Prospero::ShaderBinaryType::kPs)
		return 0;
	const uint64_t dwords = shader->shader_size / 4;
	if (dwords < 16 || dwords > 1024 * 1024) return 0;
	const auto*       src   = reinterpret_cast<const volatile uint32_t*>(shader->code);
	const auto        uses  = [](uint32_t w) { return (w >> 30u) == 2u && ((w & 0xffu) == 0xefu || ((w >> 8u) & 0xffu) == 0xefu); };
	static const int  memfd = open("/proc/self/mem", O_RDWR | O_CLOEXEC);
	uint32_t          done  = 0;
	for (uint64_t i = 8; i + 1 < dwords; ++i) {
		if (src[i] != 0xbf8e0000u || !uses(src[i + 1])) continue;
		bool packer = false;
		for (uint64_t k = i - 8; k < i; ++k) packer |= (src[k] & 0xff80ffffu) == 0xb9801019u;
		if (!packer) continue;
		const uint32_t word = 0xbf8e0000u | sleep;
		const uint64_t at   = reinterpret_cast<uint64_t>(shader->code) + i * 4;
		const bool     ok   = memfd >= 0 && pwrite(memfd, &word, 4, static_cast<off_t>(at)) == 4 && src[i] == word;
		static std::atomic<uint32_t> logged {0};
		if (logged.fetch_add(1) < 16)
			std::fprintf(stderr, "native shader: POPS wait loop at %p +%llu: s_sleep 0 -> %u%s (KYTY_NATIVE_GPU_POPS_SLEEP)\n",
			             const_cast<const void*>(shader->code), static_cast<unsigned long long>(i), sleep, ok ? "" : " FAILED, left as it is");
		done += ok ? 1u : 0u;
	}
	return done;
}
} // namespace
#endif
bool NativePatchedShaderHash(uint64_t address, uint64_t* hash) {
#if KYTY_GEM_BACKING_SUPPORTED
	if (address < 0x000000FC00000000ULL || address >= 0x0000010000000000ULL) return false; // (none outside: cheap per dispatch)
	std::lock_guard lock(g_original_mutex);
	if (auto it = g_original_hash.find(address); it != g_original_hash.end()) {
		*hash = it->second;
		return true;
	}
#else
	(void)address;
	(void)hash;
#endif
	return false;
}
bool PrepareNativeShader(Shader* shader, uint32_t* patched_size) {
	if (patched_size) *patched_size = 0;
#if KYTY_GEM_BACKING_SUPPORTED
	static const bool log_success = [] { const char* v = std::getenv("KYTY_LOG_NATIVE_SHADER_PATCH"); return v && v[0] == '1'; }();
	const char* primary = std::getenv("KYTY_NATIVE_GPU_PRIMARY");
	const char* control = std::getenv("KYTY_NATIVE_GPU_INTEGER_PATCH");
	// KYTY_NATIVE_GPU_ATOMIC_ALIGN=1: buffer atomics with an unaligned offset (they halt their wave on the BC-250) get an
	// aligned one, with or without KYTY_NATIVE_GPU_INTEGER_PATCH. Off by default; SAROS needs it
	// (title-defaults/PPSA07631.json). (The open-world title fell to ~5 fps with it: not the patched code, but the
	// upscaler's TAA match reading each patched copy's code at every dispatch, fixed by NativePatchedShaderHash.)
	// =2: through stubs only, as before the alignment went in front of the atomic (two taken branches per atomic).
	static const bool align_on = [] { const char* v = std::getenv("KYTY_NATIVE_GPU_ATOMIC_ALIGN"); return v != nullptr && (v[0] == '1' || v[0] == '2'); }();
	static const bool align_inline = [] { const char* v = std::getenv("KYTY_NATIVE_GPU_ATOMIC_ALIGN"); return v == nullptr || v[0] != '2'; }();
	const bool integer_on = control && control[0] == '1';
	if (primary != nullptr && primary[0] == '1') LengthenPopsSleep(shader);
	if (!primary || primary[0] != '1' || (!integer_on && !align_on)) return true;
	auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	if (!gem || !shader || !shader->code || !shader->shader_size || (shader->shader_size & 3))
		return true;
	{
		static std::once_flag arena_once;
		std::call_once(arena_once, [gem] { ArenaInit(gem); });
	}
	// AGC shader_size includes the embedded constants and program trailer.
	// Do not read beyond that declared blob when retaining a relocated copy.
	const uint64_t original_bytes = shader->shader_size;
	if (original_bytes > 4 * 1024 * 1024) return true;
	const auto*           src = reinterpret_cast<const volatile uint32_t*>(shader->code);
	std::vector<uint32_t> original(original_bytes / 4);
	for (size_t i = 0; i < original.size(); ++i)
		original[i] = src[i];
	ShaderScanOptions options;
	options.known_dwords = options.max_dwords = static_cast<uint32_t>(original.size());
	const auto scan                           = ScanShader(original, options);
	bool       needs_patch                    = false;
	for (const auto& finding: scan.findings) {
		if (!integer_on) break;
		needs_patch |= (finding.kind == ScanKind::DotOther || finding.kind == ScanKind::Dot2c) &&
		               (finding.enc == ScanEnc::VOP2 || finding.enc == ScanEnc::VOP3P);
	}
	for (const auto& finding: scan.findings)
		needs_patch |= integer_on && finding.kind == ScanKind::UnknownOpcode && finding.enc == ScanEnc::GLOBAL &&
		               (finding.op == 0x16 || finding.op == 0x17);
	for (const auto& finding: scan.findings)
		needs_patch |= integer_on && finding.kind == ScanKind::UnknownOpcode &&
		               (finding.enc == ScanEnc::MUBUF || finding.enc == ScanEnc::GLOBAL) &&
		               finding.op == 0x34;
	bool needs_scratch = needs_patch;
	for (const auto& finding: scan.findings)
		needs_patch |= integer_on && finding.kind == ScanKind::UnknownOpcode && finding.enc == ScanEnc::VOP3 &&
		               finding.op == 0x182;
	const bool other_patch = needs_patch;
	uint32_t   align_sites = 0;
	for (uint32_t dw = 0; align_on && dw + 1 < original.size(); ++dw)
		align_sites += scan.IsStart(dw) && IsAlignableBufferAtomic(original[dw], original[dw + 1]) ? 1u : 0u;
	needs_scratch |= align_sites != 0;
	// The sampling experiment below edits words by their original position: no moved code with it.
	const char*    sample_env = std::getenv("KYTY_NATIVE_GPU_SAMPLE_ADJUST_EXPERIMENT");
	const bool     move_ok    = align_inline && !(sample_env != nullptr && sample_env[0] == '1');
	const uint32_t kinds      = (other_patch ? kNativePatchLowerings : 0u) |
	                            (align_sites != 0 ? kNativePatchAtomicAlign | (move_ok ? kNativePatchAtomicInline : 0u) : 0u);
	{
		static std::atomic<uint32_t> calls {0}, with_sites {0};
		const uint32_t n = calls.fetch_add(1) + 1, m = with_sites.fetch_add(align_sites != 0 ? 1u : 0u) + (align_sites != 0 ? 1u : 0u);
		if (n <= 4 || (n & (n - 1)) == 0 || (align_sites != 0 && m <= 16))
			std::fprintf(stderr, "native shader: prepare #%u type %u %p +0x%x: scan %s%s, %zu findings, %u alignable atomics (%u shaders so far)\n", n,
			             static_cast<unsigned>(shader->type), const_cast<const void*>(shader->code), static_cast<unsigned>(original_bytes),
			             scan.decode_error ? "decode error" : "ok", scan.truncated ? " truncated" : "", scan.findings.size(), align_sites, m);
	}
    // Explicitly opt-in A/B experiment. The PS5's adjustment flag is not
    // implemented by gfx1013's public ISA. Ordinary sampling preserves the
    // operands and instruction length but is not a proven equivalent.
    const char* sample_control = std::getenv("KYTY_NATIVE_GPU_SAMPLE_ADJUST_EXPERIMENT");
    const bool sample_on = sample_control && sample_control[0]=='1';
    std::vector<uint32_t> sample_sites;
    if(sample_on) {
        for(uint32_t dw=0;dw<original.size();++dw) {
            if(!scan.IsStart(dw)) continue;
            const uint32_t w=original[dw];
            if((w>>26)!=0x3cu) continue;
            const uint32_t op=((w>>18)&0x7fu)|((w&1u)<<7u);
            // Every PS5 sample/gather opcode with the adjustment flag, not only 0xa0/0xa5: the gfx10 opcode with bit 7
            // set, the low seven bits name the ordinary form (0xa8 image_sample_c_a -> 0x28). GT7 hung on the others.
            if(IsSampleAdjustOpcode(op)) sample_sites.push_back(dw);
        }
    }
    if (!needs_patch && sample_sites.empty() && align_sites == 0) return true;

	auto refuse = [&](const char* why) {
		std::fprintf(stderr, "native shader: instruction patch refused for %p: %s\n",
		             const_cast<const void*>(shader->code), why);
		// KYTY_NATIVE_GPU_DUMP_REFUSED=DIR (diagnostic): the refused shader's code as DIR/<address>-<type>.bin.
		if (static const char* dir = std::getenv("KYTY_NATIVE_GPU_DUMP_REFUSED"); dir != nullptr && dir[0] != '\0') {
			char path[512];
			std::snprintf(path, sizeof(path), "%s/%llx-%u.bin", dir,
			              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(shader->code)), static_cast<unsigned>(shader->type));
			if (std::FILE* f = std::fopen(path, "wb"); f != nullptr) {
				std::fwrite(original.data(), 4, original.size(), f);
				std::fclose(f);
			}
		}
		return !other_patch;
	};
	if (scan.decode_error || scan.truncated || scan.Count(ScanKind::PcRelOutside) ||
	    scan.Count(ScanKind::IndirectBranch) || scan.Count(ScanKind::BranchOutOfRange) ||
	    scan.Count(ScanKind::OverlapDecode))
		return refuse("incomplete or non-local control flow");

	uint32_t   rsrc_offset = 0, wave = 64;
	const auto type = static_cast<Prospero::ShaderBinaryType>(shader->type);
	switch (type) {
		case Prospero::ShaderBinaryType::kCs:
			if (!shader->specials) return refuse("missing compute dispatch metadata");
			rsrc_offset = Pm4::COMPUTE_PGM_RSRC1;
			wave        = Pm4::ComputeWaveSize(shader->specials->dispatch_modifier);
			break;
		case Prospero::ShaderBinaryType::kPs: {
			rsrc_offset = Pm4::SPI_SHADER_PGM_RSRC1_PS;
			bool found  = false;
			for (uint32_t i = 0; shader->cx_registers && i < shader->num_cx_registers; ++i)
				if (shader->cx_registers[i].offset == Pm4::SPI_PS_IN_CONTROL) {
					wave  = (shader->cx_registers[i].value & 0x8000u) ? 32 : 64;
					found = true;
				}
			if (!found) return refuse("missing pixel wave-size metadata");
			break;
		}
		case Prospero::ShaderBinaryType::kGs:
		case Prospero::ShaderBinaryType::kHs:
			if (!shader->specials) return refuse("missing graphics wave-size metadata");
			rsrc_offset = type == Prospero::ShaderBinaryType::kGs ? Pm4::SPI_SHADER_PGM_RSRC1_GS
			                                                      : Pm4::SPI_SHADER_PGM_RSRC1_HS;
			wave        = (shader->specials->vgt_shader_stages_en.value &
			               (1u << (type == Prospero::ShaderBinaryType::kGs ? 22 : 21)))
			                  ? 32
			                  : 64;
			break;
		default: return refuse("split/fetch shader requires a whole-program patch");
	}
	ShaderRegister* resource = nullptr;
	for (uint32_t i = 0; shader->sh_registers && i < shader->num_sh_registers; ++i)
		if (shader->sh_registers[i].offset == rsrc_offset) resource = &shader->sh_registers[i];
	if (!resource) return refuse("missing VGPR resource register");
	// Appending private scratch VGPRs must not reuse shared VGPR indices.
	const uint32_t shared_offset =
	    type == Prospero::ShaderBinaryType::kCs ? Pm4::COMPUTE_PGM_RSRC3 : rsrc_offset + 1;
	const uint32_t shared_shift = type == Prospero::ShaderBinaryType::kCs ? 0 : 28;
	for (uint32_t i = 0; i < shader->num_sh_registers; ++i)
		if (needs_scratch && shader->sh_registers[i].offset == shared_offset &&
		    ((shader->sh_registers[i].value >> shared_shift) & 15u) != 0)
			return refuse("shared VGPR allocation requires whole-program register planning");
	const auto plan = PlanNativeVgprs(resource->value, wave, 0);
	if (!plan) return refuse("no free VGPRs");

	using Key = std::pair<uint64_t, uint32_t>;
	struct Allocation {
		uint64_t address;
		uint32_t size;
		uint32_t sites;
		uint32_t scratch;
	};
	// Never evict code while a submitted IB can still refer to it. Kernel/OS
	// process teardown owns these mappings; no static destructor unmaps them.
	static std::mutex                mutex;
	static std::multimap<Key, Allocation> cache;
	static uint64_t                  retained = 0;
	constexpr uint64_t               limit    = 128 * 1024 * 1024;
	std::lock_guard                  lock(mutex);
	{
		ShaderPatchResult patched;
        if(kinds != 0) {
            patched=PatchNativeInstructions(original,plan->original_count,kinds);
        } else {
            patched.code=original;
        }
        if(!patched.unsupported_sites && !patched.decode_error) {
            for(uint32_t dw:sample_sites) {
                // Integer/float lowerings keep original offsets. Verify the
                // actual opcode at each site before changing its high bit.
                if(patched.code[dw]!=original[dw]) continue;
                patched.code[dw]&=~1u;
                ++patched.patched_sites;
            }
            if(log_success && !sample_sites.empty())
                std::fprintf(stderr,"NATIVE_SAMPLE_EXPERIMENT code=%p candidates=%zu\n",
                  const_cast<const void*>(shader->code),sample_sites.size());
        }
		if (patched.unsupported_sites || patched.decode_error)
			return refuse("unsupported operand form, control flow or register allocation");
		if (!patched.patched_sites ||
		    !PlanNativeVgprs(resource->value, wave, patched.scratch_vgprs))
			return refuse("no replacement or insufficient private VGPRs");
		const uint64_t payload = uint64_t(patched.code.size()) * 4;
        uint64_t hash = 14695981039346656037ull;
        for(uint32_t w:patched.code) { hash ^= w; hash *= 1099511628211ull; }
        Key key{hash,patched.scratch_vgprs};
        const auto [first,last]=cache.equal_range(key);
        for(auto it=first;it!=last;++it) {
            const auto& entry=it->second;
            if(entry.size==payload && std::memcmp(reinterpret_cast<const void*>(entry.address),patched.code.data(),payload)==0) {
                NoteOriginal(entry.address, reinterpret_cast<uint64_t>(shader->code), original);
                shader->code=reinterpret_cast<const void*>(entry.address);
                if(patched_size) *patched_size=entry.size;
                resource->value=PlanNativeVgprs(resource->value,wave,entry.scratch)->resource1;
                return true;
            }
        }
        const uint64_t bytes=(payload+4095)&~uint64_t(4095);
		if (bytes > limit - retained)
			return refuse("shader cache budget exhausted");
		// The new VirtualMemory API only maps fixed addresses. Reserve a low, GPU-addressable
		// host VA without replacing another mapping; keep allocations until process teardown.
		// The 64 KiB stepping also prevents a failed attempt from reusing an old shader address.
		static std::atomic<uint64_t> next_shader_va {0x000000FF00000000ULL};
		constexpr uint64_t kVaFloor = 0x000000FC00000000ULL;
		const uint64_t step = (bytes + 65535) & ~uint64_t(65535);
		uint64_t address = 0;
		bool     in_arena = false;
		if (ShaderArena& arena = Arena(); arena.base != 0 && bytes <= arena.size - arena.used) {
			address    = arena.base + arena.used;
			arena.used += bytes;
			in_arena   = true;
			// Usage at each doubling from 1 MiB, so a session's log gives the arena size a title needs.
			if (const uint64_t before = arena.used - bytes; (arena.used >> 20u) != 0 && std::bit_width(arena.used >> 20u) != std::bit_width(before >> 20u)) {
				std::fprintf(stderr, "native shader: arena %llu of %llu MiB used, %zu patched shaders\n", static_cast<unsigned long long>(arena.used >> 20u),
				             static_cast<unsigned long long>(arena.size >> 20u), cache.size() + 1);
			}
			std::memcpy(reinterpret_cast<void*>(address), patched.code.data(), patched.code.size() * 4);
			std::atomic_thread_fence(std::memory_order_seq_cst);
		}
		if (!in_arena && Arena().base != 0) {
			static std::atomic<uint32_t> overflow {0};
			if (const uint32_t n = overflow.fetch_add(1) + 1; (n & (n - 1)) == 0) {
				std::fprintf(stderr, "native shader: ARENA FULL (%llu MiB): %u patched shader(s) get a mapping of their own, which a KFD queue's dispatch may not see yet; raise KYTY_NATIVE_GPU_SHADER_ARENA_MIB\n",
				             static_cast<unsigned long long>(Arena().size >> 20u), n);
			}
		}
		for (int attempt = 0; !in_arena && attempt < 256; ++attempt) {
			const uint64_t top = next_shader_va.fetch_sub(step, std::memory_order_relaxed);
			if (top < step || top - step < kVaFloor) break;
			const uint64_t candidate = top - step;
			if (Common::VirtualMemory::AllocFixed(candidate, bytes, Common::VirtualMemory::Mode::ReadWrite)) {
				address = candidate;
				break;
			}
		}
		if (!address) return refuse("host allocation failed");
		if (!in_arena) std::memcpy(reinterpret_cast<void*>(address), patched.code.data(), patched.code.size() * 4);
		if (!in_arena && (!Common::VirtualMemory::Protect(address, bytes, Common::VirtualMemory::Mode::Read) ||
		    !gem->BindExternal(address, bytes, false))) {
			gem->UnbindExternal(address, bytes);
			Common::VirtualMemory::Free(address, bytes);
			return refuse("GPU shader mapping failed");
		}
		const bool inlined = patched.inlined;
		auto it=cache.emplace(key,Allocation{address,static_cast<uint32_t>(payload),patched.patched_sites,patched.scratch_vgprs});
        retained += bytes;
        if(log_success && cache.size()%1000==0) std::fprintf(stderr,"NATIVE_SHADER_CACHE entries=%zu retained_MiB=%.2f\n",cache.size(),double(retained)/1048576.0);
		if (align_sites != 0) {
			static std::atomic<uint32_t> logged {0};
			if (logged.fetch_add(1) < 64)
				std::fprintf(stderr, "native shader: %u buffer atomic(s) get an aligned offset %s, type %u, wave%u, %p -> %p\n", align_sites,
				             inlined ? "in place" : "through stubs", static_cast<unsigned>(shader->type), wave,
				             const_cast<const void*>(shader->code), reinterpret_cast<void*>(address));
		}
		if (log_success) std::fprintf(stderr,
		             "native shader: lowered %u instruction site(s), wave%u, VGPRs %u -> "
		             "%u, %p -> %p\n",
		             patched.patched_sites, wave, plan->original_count,
		             plan->original_count + patched.scratch_vgprs,
		             const_cast<const void*>(shader->code), reinterpret_cast<void*>(address));
    NoteOriginal(it->second.address, reinterpret_cast<uint64_t>(shader->code), original);
    shader->code=reinterpret_cast<const void*>(it->second.address);
    if(patched_size) *patched_size=it->second.size;
    resource->value=PlanNativeVgprs(resource->value,wave,it->second.scratch)->resource1;
    }
#endif
	return true;
}
} // namespace Libs::Graphics::NativeGpu
